#pragma once
// Private to the SceneRenderer*.cpp files: what they all include, the small helpers they share and the
// renderer's background loader. The class is one (me/render/SceneRenderer.h); its code is split by subject:
//   SceneRenderer.cpp           a frame (render, renderView), shutdown
//   SceneRendererInit.cpp       init: layouts, built-in pipelines and resources
//   SceneRendererPipelines.cpp  pipelines and their variants (materials, shadows, depth prepass)
//   SceneRendererAssets.cpp     buffers, meshes, textures, shaders and materials, loading in the background
//   SceneRendererTargets.cpp    render targets, shadow maps, per-frame resource sets, quality limits
//   SceneRendererDraw.cpp       drawing ranges of items, motion vectors, GPU skinning, extensions, the grid
//   SceneRendererShadows.cpp    planning and recording the shadow pass
//   ProbeSides.cpp              the sides of reflection probes: their items and shadow maps
//   GpuDriven.cpp               lights -> clusters and culling on the GPU, indirect draws
#include "me/render/FrameGeneration.h"
#include "me/render/GpuLight.h"
#include "me/render/SceneRenderer.h"
#include "me/render/TextureUpload.h"
#include "me/render/Upscaler.h"

#include "ClusteredForward.h"
#include "PostProcess.h"
#include "Clouds.h"
#include "ProbeLights.h"
#include "Fog.h"
#include "LensLight.h"
#include "ScreenEffects.h"
#include "ScreenSpaceGI.h"
#include "Sky.h"
#include "Decals.h"
#include "ReflectionProbes.h"
#include "Shadows.h"
#include "UiTexturePass.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_set>
#include <cstdio>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/rendering/RenderingAssets.h"
#include "MeshArena.h"
#include "TextureStreamer.h"
#include "TextureTable.h"
#include "me/core/Hash.h"
#include "me/core/JobSystem.h"
#include "me/core/Log.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"
#include "me/core/VirtualFiles.h"

namespace me::render {
namespace scene_detail {

// Push constants of the editor grid (the only pipeline that does not use the frame data).
struct PushData {
    float c0[4], c1[4], c2[4], c3[4];  // view-projection matrix, column by column
    float cameraPos[4];                // xyz = camera position, w = grid extent
};
static_assert(sizeof(PushData) == 80);

// set 0, binding 0. Must match MEFrame in shaders/lib/me_core.slang (everything is float4, so
// the layout is the same under every buffer layout rule).
struct FrameData {
    float view[16], proj[16], viewProj[16], invView[16], invProj[16], invViewProj[16];  // column-major
    float cameraPos[4];     // xyz, w = 1 orthographic / 0 perspective
    float cameraDir[4];     // xyz = forward, w = vertical field of view (radians)
    float cameraParams[4];  // near, far, 1 / far, aspect
    float screen[4];        // width, height, 1 / width, 1 / height (pixels)
    float time[4];          // time, sin(time), cos(time), delta time
    float sunDir[4];        // xyz = towards the light, w = intensity
    float sunColor[4];      // linear rgb, w = channel in the shadow masks of lightmaps (1-4, 0: none)
    float ambientSky[4];    // linear rgb * intensity
    float ambientEquator[4];
    float ambientGround[4];
    float clusterGrid[4];   // clusters x, y, z, global (directional) lights
    float clusterDepth[4];  // slice = log(depth) * x + y; z = lights in total
    // shadows (me_shadows.slang)
    float shadowCaster[4];  // shadow pass: x = 0 camera / 1 cascade / 2 local light, y = depth bias (texels), w = texel size
    float shadowMain[4];    // x = cascades, y = strength, z = filter (0 PCF, 1 PCSS; + the frame, 0..63, when frames are averaged), w = PCF kernel
    float shadowFade[4];    // x = shadow distance, y = 1 / fade length, z = tan(sun angle / 2), w = cascade resolution
    float shadowAtlas[4];   // x = normal bias (texels), y = atlas size, z = 1 / atlas size, w = local PCF kernel
    float cascadeSplits[4];
    float cascadeTexel[4];
    float cascadeDepth[4];
    float cascades[16][4];  // 4 matrices, column by column
    float exposure[4];      // x = pre-exposure (lights are multiplied by it), y = 1 / x, z = its EV100
    // temporal anti-aliasing / motion vectors (view, proj and their products above are jittered)
    float prevViewProj[16];
    float viewProjNoJitter[16];
    float jitter[4];        // xy = this frame's clip-space jitter, zw = last frame's
    float sky[4];           // x = ambient + reflections from the sky, y = reflection multiplier, z = mips (roughness 0..1), w = ambient multiplier
    float atmosphere[4];    // x = aerial perspective slices (0 = off), y = km, z = in-scattering multiplier, w = distance scale
    float fog[16];          // fog0..fog3 (me_fog.slang; Fog::frameData)
    float clouds[8];        // cloudShadow, cloudShadow2 (me_lighting.slang; Clouds::frameData)
    float ao[4];            // x = 1 ambient occlusion (binding 16), y = how much it darkens direct light
    float ssr[4];           // x = 1 screen-space reflections (bindings 17, 24), y = min smoothness, z = color history exposure ratio, w = its last mip
    float extensionLights[4]; // x = 1 lights of renderer extensions binned (bindings 18, 19), y = lights per cluster; z = 1 opaque surfaces write their smoothness into the color's alpha
    float origin[4];        // xyz = the render origin: world = render space + origin (camera-relative rendering)
    float screenShadows[4]; // x = 1 contact shadows of the main light (binding 20)
    float reserved0[4];     // always 0 (where shaders compiled with the removed probe GI read their "GI on" flag)
    float ssgi[4];          // x = 1 screen-space global illumination (bindings 21-23), 2 also its grid for transparent surfaces (38), y = intensity, zw = its resolution
    float wind[4];          // xy = where the wind blows to (x, z), z = m/s, w = gusts 0..1 (me_wind.slang)
    float wind2[4];         // x = 2 pi / size of the gusts, y = their phase
    float probes[16];       // light probes (bindings 26-28; ProbeLights::frameData)
    float reflectionProbes[4]; // x = 1 there are some (binding 29), y = cube values -> pre-exposed luminance, z = their last mip; w = 1 there are decals (binding 30)
    float sunPattern[3][4]; // the main light's pattern: right (w = its layer + 1, 0: none), up (w = 1 / its size), position
    float lightPatterns[4]; // x = pixels along a side of the maps they are in (binding 30), y = their last mip
    float lightMemory[40];  // screen-space GI's memory of light (binding 39; ScreenSpaceGI::memoryData)
    float relief[4];        // reliefs from height maps (me_relief.slang): x = steps at most, y = 1 silhouettes, z = 1 their own shadows
};
static_assert(sizeof(FrameData) == 1696);

// One local light shadow view (MEShadowView in me_shadows.slang; std430, 96 bytes).
struct ShadowViewGpu {
    float viewProj[16];
    float rect[4];    // atlas uv: xy = corner, zw = size
    float params[4];  // x = world size of a texel 1 m from the light
};
static_assert(sizeof(ShadowViewGpu) == 96);

constexpr uint32_t kSetsPerPool = 16;
constexpr uint32_t kFrameBindings = 38;
constexpr uint32_t kTimestampsPerFrame = 3;  // start, shadows done, end

// 64-bit FNV-1a: what a cached shadow tile shows.
struct Hasher {
    uint64_t h = 1469598103934665603ull;
    void bytes(const void* data, size_t n) {
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < n; ++i) {
            h ^= p[i];
            h *= 1099511628211ull;
        }
    }
    template <class T>
    void value(const T& v) {
        bytes(&v, sizeof(T));
    }
};

inline std::vector<uint32_t> readSpirv(const std::string& path, std::string* error) {
    auto file = vfs::open(path);  // loose, or in a game build's shader package
    if (!file) {
        if (error) *error = "shader not found: " + path;
        return {};
    }
    const size_t size = static_cast<size_t>(file->size());
    if (size == 0) {
        if (error) *error = "empty shader file: " + path;
        return {};
    }
    // SPIR-V words, or WGSL text padded with zeros to whole words (rhi::ShaderCode)
    std::vector<uint32_t> words((size + 3) / 4, 0u);
    file->read(0, words.data(), size);
    return words;
}

inline rhi::ShaderModule createModule(rhi::Device& device, const std::vector<uint32_t>& code, const std::string& name) {
    if (code.empty()) return {};
    return device.createShader({code, {}}, name.c_str());
}

// SPIR-V with a yes/no specialization constant set (by its constant_id). Code without it, and code that is not SPIR-V, stays as
// it is: a material compiled before the constant existed works without.
std::vector<uint32_t> withConstant(std::vector<uint32_t> code, uint32_t id, bool value);
constexpr uint32_t kDepthOnlyConstant = 64;  // meDepthOnly in me_graph_main.slang
constexpr uint32_t kSilhouettesConstant = 70;  // meUsesSilhouettes in me_relief.slang

inline size_t alignUp(size_t v, size_t a) { return (v + a - 1) / a * a; }

// A material's depth test on the camera's depth, which is reversed: "less" (nearer) is a greater value.
inline rhi::CompareOp compareOp(DepthTest t) {
    switch (t) {
        case DepthTest::Less: return rhi::CompareOp::Greater;
        case DepthTest::Equal: return rhi::CompareOp::Equal;
        case DepthTest::GreaterEqual: return rhi::CompareOp::LessOrEqual;
        case DepthTest::Greater: return rhi::CompareOp::Less;
        case DepthTest::NotEqual: return rhi::CompareOp::NotEqual;
        case DepthTest::Always: return rhi::CompareOp::Always;
        case DepthTest::Never: return rhi::CompareOp::Never;
        default: return rhi::CompareOp::GreaterOrEqual;
    }
}

inline void copyMatrix(const Mat4& m, float out[16]) { std::memcpy(out, &m.m[0][0], sizeof(float) * 16); }

// The render origin moves in steps of this size (m) on the XZ plane (see SceneRenderer::render()).
constexpr float kRenderOriginStep = 1000.0f;
inline Vec3 renderOriginOf(const WorldPosition& camera) {
    return {std::round(camera.x / kRenderOriginStep) * kRenderOriginStep, 0.0f, std::round(camera.z / kRenderOriginStep) * kRenderOriginStep};
}

// The camera's part of the frame data: matrices, place, picture and time. `view` in render space.
inline void writeCamera(FrameData& fd, const SceneView& view, const Mat4& projection, uint32_t width, uint32_t height) {
    const Mat4 viewProj = projection * view.view, invView = inverse(view.view);
    copyMatrix(view.view, fd.view);
    copyMatrix(projection, fd.proj);
    copyMatrix(viewProj, fd.viewProj);
    copyMatrix(invView, fd.invView);
    copyMatrix(inverse(projection), fd.invProj);
    copyMatrix(inverse(viewProj), fd.invViewProj);
    fd.cameraPos[0] = view.cameraPosition.x;
    fd.cameraPos[1] = view.cameraPosition.y;
    fd.cameraPos[2] = view.cameraPosition.z;
    fd.cameraPos[3] = view.orthographic ? 1.0f : 0.0f;
    const Vec3 forward = normalize(Vec3{-invView.m[2][0], -invView.m[2][1], -invView.m[2][2]});
    fd.cameraDir[0] = forward.x;
    fd.cameraDir[1] = forward.y;
    fd.cameraDir[2] = forward.z;
    fd.cameraDir[3] = view.fovY;
    fd.cameraParams[0] = view.nearPlane;
    fd.cameraParams[1] = view.farPlane;
    fd.cameraParams[2] = view.farPlane > 0 ? 1.0f / view.farPlane : 0.0f;
    fd.cameraParams[3] = static_cast<float>(width) / static_cast<float>(std::max(height, 1u));
    fd.screen[0] = static_cast<float>(width);
    fd.screen[1] = static_cast<float>(height);
    fd.screen[2] = 1.0f / static_cast<float>(std::max(width, 1u));
    fd.screen[3] = 1.0f / static_cast<float>(std::max(height, 1u));
    fd.time[0] = view.time;
    fd.time[1] = std::sin(view.time);
    fd.time[2] = std::cos(view.time);
    fd.time[3] = view.deltaTime;
    fd.origin[0] = view.renderOrigin.x;
    fd.origin[1] = view.renderOrigin.y;
    fd.origin[2] = view.renderOrigin.z;
}

// Physical light units -> the value shaders multiply by (diffuse = albedo x N.L x value, no 1/pi),
// pre-exposed: lux / pi; a point or spot light of P lumens has P / 4pi candela; a one-sided area
// light (Lambertian) P / pi.
constexpr float kPi = 3.14159265358979f;

// Halton sequence (jitter of temporal anti-aliasing): low-discrepancy points in [0, 1).
inline float halton(uint32_t index, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    while (index > 0) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(index % base);
        index /= base;
    }
    return r;
}

// A projection moved by (x, y) in clip space (NDC units), for perspective and orthographic alike.
inline Mat4 jittered(Mat4 p, float x, float y) {
    for (int c = 0; c < 4; ++c) {
        p.m[c][0] += x * p.m[c][3];
        p.m[c][1] += y * p.m[c][3];
    }
    return p;
}

}  // namespace scene_detail
using namespace scene_detail;

// What the sides of reflection probes have for themselves (ProbeSides.cpp): shadow maps, small like their pictures, and lists.
struct SceneRenderer::ProbeSides {
    ShadowMaps maps;
    std::unique_ptr<ShadowPlanner> planner = std::make_unique<ShadowPlanner>();
    ShadowSettings settings;
    Vec3 sun;
    bool failed = false;       // no memory for them: the sides use the views' maps
    uint64_t used = 0;         // rhi::Device::frameNumber() of the last side
    // sorted_ and drawn_ of the sides: shrinking and filling the view's big lists again would cost more than drawing
    std::vector<DrawItem> sorted;
    std::vector<DrawnItem> drawn;
    std::vector<uint32_t> places;  // of the items of the side being drawn, among the view's
    std::vector<DrawItem> items;   // and copies of them
};

// One worker thread reads mesh and texture files (the slow part: disk, decompression); the main
// thread uploads what it finished at the start of render(). A ticket per asset: invalidating an
// asset while it is read drops the result.
struct GpuResources::AsyncLoads {
    struct Job {
        bool texture = false;
        uint64_t id = 0;
        uint64_t ticket = 0;
        MeshLoader mesh;
        std::function<bool(uint64_t, TextureData&)> tex;
    };
    struct Done {
        bool texture = false;
        uint64_t id = 0;
        uint64_t ticket = 0;
        bool ok = false;
        MeshData mesh;
        TextureData tex;
    };
    // What the reading job and the main thread share. The job is a Background job of the process's job system
    // (me/core/JobSystem.h): one at a time for a renderer, in the order asked (the loaders are the project's:
    // they are not asked to run side by side), on a worker that has nothing else to do.
    struct State {
        std::mutex mutex;
        std::condition_variable idle;
        std::deque<Job> jobs;
        std::deque<Done> done;
        bool reading = false;  // a job is running (or queued)
        bool stop = false;
    };
    std::shared_ptr<State> state = std::make_shared<State>();
    std::mutex& mutex = state->mutex;
    std::deque<Done>& done = state->done;
    // main thread only: what is on its way
    std::unordered_map<uint64_t, uint64_t> meshTickets, textureTickets;
    uint64_t nextTicket = 1;

    AsyncLoads() = default;
    ~AsyncLoads() {
        std::unique_lock lock(state->mutex);
        state->stop = true;
        state->jobs.clear();
        state->idle.wait(lock, [this] { return !state->reading; });  // (after the file it is reading)
    }
    static void read(const std::shared_ptr<State>& s) {
        std::unique_lock lock(s->mutex);
        for (;;) {
            if (s->stop || s->jobs.empty()) {
                s->reading = false;
                s->idle.notify_all();
                return;
            }
            Job job = std::move(s->jobs.front());
            s->jobs.pop_front();
            lock.unlock();
            Done d;
            d.texture = job.texture;
            d.id = job.id;
            d.ticket = job.ticket;
            try {
                ME_PROFILE_SCOPE_VALUE("Assets: read file", job.id);  // the value: the asset id
                d.ok = job.texture ? (job.tex && job.tex(job.id, d.tex) && !d.tex.mips.empty())
                                   : (job.mesh && job.mesh(job.id, d.mesh) && !d.mesh.indices.empty());
            } catch (...) {
                d.ok = false;
            }
            job = Job{};  // the loaders' captures go before the main thread is told
            lock.lock();
            s->done.push_back(std::move(d));
        }
    }
    void request(bool texture, uint64_t id, MeshLoader mesh, std::function<bool(uint64_t, TextureData&)> tex) {
        auto& tickets = texture ? textureTickets : meshTickets;
        if (tickets.contains(id)) return;
        const uint64_t ticket = nextTicket++;
        tickets[id] = ticket;
        bool start = false;
        {
            std::lock_guard lock(state->mutex);
            state->jobs.push_back({texture, id, ticket, std::move(mesh), std::move(tex)});
            start = !state->reading;
            state->reading = true;
        }
        if (start) JobSystem::instance().run([s = state] { read(s); }, JobSystem::Priority::Background);
    }
    // Waits for the file being read, forgets everything queued or finished.
    void drain() {
        std::unique_lock lock(state->mutex);
        state->jobs.clear();
        state->idle.wait(lock, [this] { return !state->reading; });
        state->done.clear();
        meshTickets.clear();
        textureTickets.clear();
    }
};

// Meshes and textures of the project that the AssetManager is reading for this renderer (AssetLoader::project):
// the main thread uploads them at the start of render() once they are there.
struct GpuResources::ManagedLoads {
    std::unordered_map<uint64_t, AssetRef<MeshData>> meshes;
    std::unordered_map<uint64_t, AssetRef<TextureData>> textures;
    std::unordered_map<uint64_t, AssetRef<TextureFile>> files;  // streamed textures: their small levels
    std::unordered_set<uint64_t> wholeTextures;                 // that cannot be streamed (layers, cube maps): not asked again
    // meshes made by code that this renderer has or is reading: which content
    std::unordered_map<uint64_t, uint64_t> runtime;
    uint64_t runtimeGeneration = 0;
    std::vector<std::pair<MeshHandle, std::chrono::steady_clock::time_point>> gone;  // freed a moment later
};

}  // namespace me::render
