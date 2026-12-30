// Renderer benchmark: fixed scenes and a fixed camera at 1920x1080, measured over many frames.
//
//   render_bench [--scene simple|many|outdoor|vfx|meshes|materials|city|characters|road|plants|relief|all] [--frames N] [--warmup N] [--vfx <dir of .vfxc>]
//                [--out <folder>] [--validation] [--runs N] [--shaders <dir>] [--compare <folder>]
//                [--only <text>] (of the scenes, those whose name has it)
//                [--mesh-arena <MB>] (0: every mesh in buffers of its own) [--material-batching off] (a draw per material)
//                [--render-path forward|deferred] [--gpu-culling auto|off|on] [--occlusion-culling auto|off|on] [--depth-prepass auto|off|on] [--caster-occlusion off|sun] [--light-assignment auto|off|on] [--no-prepass]
//                [--lean off] (the full shaders also in scenes without light probes, decals, ...: docs/design/lean-pipelines.md)
//                [--size <width>x<height>] [--zones] (the CPU time of every zone of the renderer)
//                [--idle] (the GPU is done before each frame starts: steady CPU times where the "GPU" is this processor too)
//                [--probes ondemand|live] (eight reflection probes around the camera; live: one side drawn per frame)
//                [--surface-cache [1..4]] [--own-tree] (surface cache GI at this quality; --own-tree: with the engine's trees also on a card with ray tracing units)
//                [--live [1..3]] [--live-sun] (light found with rays at this quality, and the sun's shadows too; ray tracing units needed)
//                [--copies dense|thin|off] [--small-leaves] (scene plants: simplified copies as imported, without leaves that grow, or none)
//                [--debug-markers] [--frame-capture] (the editor's device settings: cost of labels and copyable textures)
//
// --compare: after measuring, compares each scene's last frame with <folder>/<scene>.ppm (reference
// images of an earlier build, backend or tier) with a tolerance; exit code 1 when one differs.
//
// --shaders: compiled shaders of another build (an A/B comparison with a kept copy of an older
// build: copy bin\ and shaders\ of it, run both alternately in one session).
//
// For every scene it prints (and appends to <out>/bench.md) the CPU time of recording a frame
// (SceneRenderer::render: building the render graph + recording every pass, median and mean over the
// measured frames) and the GPU time of each render graph pass (timestamps, mean), with the GPU and
// driver. The last frame of every scene is written to <out>/<scene>.ppm: the reference images of the
// image comparison tests (--compare).
//
// Frames are real frames (frames in flight, vsync off), so the CPU time is what a game pays per
// frame; nothing waits for the GPU between frames except the frame ring itself.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "DeferredLighting.h"
#include "TerrainRenderer.h"
#include "TerrainRendering.h"
#include "VfxRendering.h"
#include "WaterRenderer.h"
#include "WaterRendering.h"
#include "me/assets/Mesh.h"
#include "me/assets/MeshLods.h"
#include "me/core/Log.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"
#include "me/profiler/Recorder.h"
#include "me/render/AppWindow.h"
#ifdef ME_WEBGPU_BACKEND
#include "me/render/WebGpuBackend.h"
#endif
#include "me/render/SceneRenderer.h"
#ifdef ME_LIVE_LIGHT
#include "LiveLightRendering.h"
#endif
#include "me/terrain/TerrainStore.h"
#include "me/rendering/VfxEffect.h"
#include "CodeGen.h"
#include "Graph.h"
#include "SurfaceGraphs.h"

using namespace me;
using namespace me::render;
namespace fs = std::filesystem;

namespace {
bool g_perfStats = false, g_profile = false, g_sample = false, g_zones = false, g_idle = false;
}  // namespace

namespace {

uint32_t W = 1920, H = 1080;  // (--size: when only the CPU time counts)
int g_vulkanErrors = 0;

void sink(LogLevel level, std::string_view message) {
    if (level == LogLevel::Error && message.find("[vulkan]") != std::string_view::npos) ++g_vulkanErrors;
    if (level >= LogLevel::Warn) std::fprintf(stderr, "%.*s\n", static_cast<int>(message.size()), message.data());
}

#include "BenchScenes.inl"

#define CHECK(condition) \
    do { \
        if (!(condition)) std::printf("failed: %s\n", #condition); \
    } while (false)
#include "compile_graph.inl"
#undef CHECK
#include "relief_scene.inl"

// Reliefs from height maps (docs/design/parallax-relief.md) over the whole screen: a street of cobbles, brick walls and round pillars, and
// a brick wall seen from near at a flat angle. Each with Standard Lit, with the relief alone and with its silhouettes, at the steps of
// the quality levels. Only by name (--scene relief).
void reliefScenes(SceneRenderer& renderer, const rhi::Caps& caps, std::vector<Scene>& scenes) {
    using namespace me::shadergraph;
    AssetLoader loader = renderer.assetLoader();
    loader.texture = [](uint64_t id, TextureData& out) { return relief::texture(id, out, 2048); };
    renderer.setAssetLoader(loader);
    std::string error;
    const auto shaderOf = [&](const nlohmann::json& text, const char* name) {
        Graph g;
        const ShaderHandle shader = fromJson(text, g, &error) ? renderer.createShader(compileGraph(caps, g, name), &error) : 0;
        if (!shader) std::printf("%s: no shader (%s)\n", name, error.c_str());
        return shader;
    };
    const ShaderHandle plain = shaderOf(me::editor::surfaceGraph(SurfaceType::Standard), "bench_lit"), shader = shaderOf(me::editor::reliefGraph(), "bench_relief");
    if (!plain || !shader) return;
    const MeshHandle wall = renderer.addMesh(relief::surface(false, 0, 8, 8)), pillar = renderer.addMesh(relief::surface(true, 0, 96, 8));
    MeshData flat = relief::surface(false, 0, 8, 8);
    relief::layDown(flat);
    const MeshHandle ground = renderer.addMesh(flat);
    enum Look { Lit, Relief, Outlines };
    const auto material = [&](uint64_t map, Look look) {
        MaterialFile file;
        const bool stones = map == relief::kStones;
        file.textures = {{"_BaseMap", stones ? relief::kStonesColor : relief::kBricksColor}, {"_NormalMap", stones ? relief::kStonesNormal : relief::kBricksNormal}};
        file.values = {{"_Smoothness", {0.25f, 0, 0, 0}}};
        if (look != Lit) {
            file.textures["_HeightMap"] = map;
            file.values["_ReliefDepth"] = {relief::kDepth, 0, 0, 0};
            file.values["_Silhouettes"] = {look == Outlines ? 1.0f : 0.0f, 0, 0, 0};
        }
        return renderer.createMaterial(look == Lit ? plain : shader, file);
    };
    MaterialHandle materials[3][3];
    for (const Look look : {Lit, Relief, Outlines}) {
        // (no cut edges: the tiles go on in the next one)
        materials[look][0] = materials[look][2] = material(relief::kStones, look);
        materials[look][1] = material(relief::kBricks, look);
    }
    struct Variant {
        const char* name;
        Look look;
        uint32_t steps;
        bool shadows;
    };
    for (const bool wallOnly : {false, true})
        for (const Variant& v : {Variant{"lit", Lit, 32, true}, {"relief8_noshadow", Relief, 8, false}, {"relief16", Relief, 16, true}, {"relief32_noshadow", Relief, 32, false},
                                 {"relief32", Relief, 32, true}, {"outlines32", Outlines, 32, true}, {"relief64", Relief, 64, true}, {"outlines64", Outlines, 64, true}}) {
            Scene s;
            s.name = std::string(wallOnly ? "near_" : "street_") + v.name;
            s.quality.reliefSteps = v.steps;
            s.quality.reliefShadows = v.shadows;
            uint32_t entity = 1;
            const auto put = [&](MeshHandle mesh, int what, Vec3 at, float yaw = 0.0f) {
                DrawItem item = box(at, {1, 1, 1}, 1, 1, 1);
                item.entity = entity++;
                item.mesh = mesh;
                item.material = materials[v.look][what];
                item.instance.yaw = yaw;
                s.items.push_back(item);
            };
            for (int z = 0; z < 16; ++z) {
                const float at = 4.0f - 2.0f * static_cast<float>(z);
                for (int x = -2; x <= 2; ++x) put(ground, 2, {static_cast<float>(x) * 2.0f, 0, at});
                for (int y = 0; y < 3; ++y) {
                    put(wall, 1, {-4.0f, 1.0f + 2.0f * static_cast<float>(y), at}, relief::kTurn * 0.25f);
                    put(wall, 1, {4.0f, 1.0f + 2.0f * static_cast<float>(y), at}, -relief::kTurn * 0.25f);
                    if (z % 2) put(pillar, 0, {-2.4f, 1.0f + 2.0f * static_cast<float>(y), at}), put(pillar, 0, {2.4f, 1.0f + 2.0f * static_cast<float>(y), at});
                }
            }
            if (wallOnly) camera(s.view, {-3.4f, 1.5f, 3.0f}, {-4.05f, 1.4f, 0.0f});
            else camera(s.view, {0.3f, 1.7f, 4.0f}, {-0.2f, 1.3f, -6.0f});
            gameLook(s.view.environment);
            s.view.lighting.sunDirection = normalize(Vec3{0.45f, 0.8f, 0.35f});
            scenes.push_back(std::move(s));
        }
}

// 4000 objects with 500 materials of one lit shader graph, each with a color and a texture of its own: what material
// batching (docs/design/draw-call-batching.md) is for. Compare with --material-batching off. Only by name (--scene materials).
Scene materialsScene(SceneRenderer& renderer, const rhi::Caps& caps) {
    using namespace me::shadergraph;
    Scene s;
    s.name = "materials";
    camera(s.view, {0, 30, 75}, {0, 0, 0});
    s.items.push_back(box({0, -0.1f, 0}, {200, 0.1f, 200}, 0.7f, 0.7f, 0.7f));
    Graph g = makeDefaultGraph(MaterialModel::Lit);
    auto property = [&](const char* reference, ShaderPropertyType type) {
        Property p;
        p.id = g.newPropertyId();
        p.name = p.reference = reference;
        p.type = type;
        p.value = {1, 1, 1, 1};
        g.properties.push_back(p);
        const NodeId n = g.add("property", 0, 0);
        g.find(n)->texts["Property"] = p.id;
        return n;
    };
    const NodeId sample = g.add("texture.sample", 0, 0), multiply = g.add("math.multiply", 0, 0);
    g.connect(property("_Texture", ShaderPropertyType::Texture2D), 0, sample, 0);
    g.connect(sample, 0, multiply, 0);
    g.connect(property("_Color", ShaderPropertyType::Color), 0, multiply, 1);
    g.connect(multiply, 0, g.master(false), 0);
    std::string error;
    const ShaderHandle shader = renderer.createShader(compileGraph(caps, g, "bench_materials"), &error);
    if (!shader) {
        std::printf("materials: no shader (%s)\n", error.c_str());
        return s;
    }
    AssetLoader loader = renderer.assetLoader();
    loader.texture = [](uint64_t id, TextureData& out) {
        out.width = out.height = 64;
        out.mips.assign(1, std::vector<uint8_t>(64 * 64 * 4, 255));
        for (uint32_t i = 0; i < 64 * 64; ++i) {
            const bool on = (i % 64 / (4 + id % 13) + i / 64 / (4 + id % 7)) % 2 == 0;
            for (uint32_t c = 0; c < 3; ++c) out.mips[0][i * 4 + c] = static_cast<uint8_t>(on ? 90 + (id * (37 + c * 24)) % 160 : 50);
        }
        generateMips(out);
        return true;
    };
    renderer.setAssetLoader(loader);
    Rng rng;
    std::vector<MaterialHandle> materials;
    for (int i = 0; i < 500; ++i) {
        MaterialFile file;
        file.values["_Color"] = {rng.range(0.4f, 1), rng.range(0.4f, 1), rng.range(0.4f, 1), 1};
        file.textures["_Texture"] = 0x62656e63680000ull + static_cast<uint64_t>(i);
        materials.push_back(renderer.createMaterial(shader, file));
    }
    const MeshHandle sphere = renderer.addMesh(makeSphereMesh(0.5f, 24, 16));
    for (int i = 0; i < 4000; ++i) {
        const float size = rng.range(0.6f, 1.6f);
        DrawItem it = box({rng.range(-60, 60), i % 2 ? size * 0.5f : 0.0f, rng.range(-60, 60)}, {size, size, size}, 1, 1, 1);
        if (i % 2) it.mesh = sphere;
        it.material = materials[static_cast<size_t>(i) % materials.size()];
        it.entity = static_cast<uint32_t>(i + 1);
        s.items.push_back(it);
    }
    s.shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    return s;
}

// The crowd with a thousand characters instead of 200 (--scene characters): one dispatch poses them, one call draws them
// where the GPU culls. Compare with --gpu-culling off.
Scene charactersScene(SceneRenderer& renderer) {
    Scene s = crowdScene(renderer, 1000);
    s.name = "characters";
    return s;
}

// 4000 objects, every one a mesh of its own (small ones: what counts is the number of draws): what the mesh arena
// (docs/design/mesh-arena.md) is for. Compare with --mesh-arena 0. Only by name (--scene meshes).
Scene meshesScene(SceneRenderer& renderer) {
    Scene s;
    s.name = "meshes";
    camera(s.view, {0, 30, 75}, {0, 0, 0});
    Rng rng;
    s.items.push_back(box({0, -0.1f, 0}, {200, 0.1f, 200}, 0.7f, 0.7f, 0.7f));
    for (int i = 0; i < 4000; ++i) {
        const float size = rng.range(0.6f, 1.6f);
        DrawItem it = box({rng.range(-60, 60), size * 0.5f, rng.range(-60, 60)}, {size, size, size}, rng.next(), rng.next(), rng.next(),
                          renderer.addMesh(makeSphereMesh(rng.range(0.4f, 0.6f), 5 + i % 8, 3 + i % 5)));
        it.entity = static_cast<uint32_t>(i + 1);
        s.items.push_back(it);
    }
    s.shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    return s;
}

// A city block by block, the camera in a street at eye height: houses hide most of it, and every house is full of
// furniture (a mesh of its own per kind) that no one sees from outside; 40 street lamps and lit rooms with shadows, some
// with people walking under them. What occlusion culling and the shadows of local lights on the GPU
// (docs/design/gpu-driven.md) are for. Only by name (--scene city). Compare with --occlusion-culling off, --gpu-culling off.
Scene cityScene(SceneRenderer& renderer) {
    Scene s;
    s.name = "city";
    camera(s.view, {2, 1.7f, 4}, {3, 2.2f, -60}, 800.0f);
    gameLook(s.view.environment);
    s.view.environment.ambientOcclusion.intensity = 1.0f;
    s.view.lighting.sunIntensity = 8000.0f;  // evening
    Rng rng;
    std::vector<MeshHandle> kinds;
    for (int i = 0; i < 64; ++i) kinds.push_back(renderer.addMesh(makeSphereMesh(0.5f, 16 + i % 24, 8 + i % 12)));
    s.items.push_back(box({0, -0.1f, 0}, {400, 0.1f, 400}, 0.4f, 0.4f, 0.42f));
    uint32_t entity = 1;
    auto put = [&](DrawItem it) {
        it.entity = entity++;
        s.items.push_back(it);
    };
    constexpr float kLumens = 4.0f * 3.14159265f * 100000.0f;
    int lamps = 0;
    for (int bz = 0; bz < 12; ++bz)
        for (int bx = 0; bx < 12; ++bx) {
            const float cx = (static_cast<float>(bx) - 6.0f) * 22.0f + 13.0f, cz = 10.0f - static_cast<float>(bz) * 22.0f;
            const float height = rng.range(7, 22), r = rng.range(0.4f, 0.9f), g = rng.range(0.4f, 0.8f), b = rng.range(0.4f, 0.7f);
            for (int side = 0; side < 4; ++side) {  // four walls and a roof
                const bool alongX = side < 2;
                const float o = side % 2 == 0 ? 7.0f : -7.0f;
                put(box({cx + (alongX ? 0.0f : o), 0, cz + (alongX ? o : 0.0f)}, {alongX ? 14.3f : 0.3f, height, alongX ? 0.3f : 14.3f}, r, g, b));
            }
            put(box({cx, height, cz}, {14.6f, 0.3f, 14.6f}, 0.3f, 0.3f, 0.32f));
            for (int i = 0; i < 160; ++i) {
                const float size = rng.range(0.3f, 1.2f);
                DrawItem it = box({cx + rng.range(-6, 6), rng.range(0.5f, height - 1), cz + rng.range(-6, 6)}, {size, size, size}, rng.next(), rng.next(), rng.next());
                it.mesh = kinds[static_cast<size_t>(rng.next() * 63.0f)];
                put(it);
            }
            for (int i = 0; i < 6; ++i)  // posts, bins and benches along the street
                put(box({cx - 9.0f, 0, cz - 9.0f + 3.0f * static_cast<float>(i)}, {0.3f, rng.range(0.6f, 1.4f), 0.3f}, 0.2f, 0.3f, 0.25f));
            if (bx >= 3 && bx <= 7 && bz < 8 && lamps < 40) {
                SceneLight l;
                l.id = static_cast<uint64_t>(++lamps);
                l.type = LightType::Point;
                l.position = {cx - 8.5f, 4.5f, cz};
                l.intensity = 0.05f * kLumens;
                l.range = 12.0f;
                l.castShadows = true;
                s.view.lighting.lights.push_back(l);
            }
        }
    const size_t walkers = s.items.size();
    for (int i = 0; i < 24; ++i) put(box({0, 0, 0}, {0.5f, 1.8f, 0.5f}, 0.8f, 0.4f, 0.3f));
    s.animate = [walkers](Scene& scene, float t) {
        for (int i = 0; i < 24; ++i) {
            DrawItem& it = scene.items[walkers + static_cast<size_t>(i)];
            it.instance.position[0] = 2.5f + 1.5f * std::sin(static_cast<float>(i) * 2.1f);
            it.instance.position[2] = 6.0f - std::fmod(static_cast<float>(i) * 7.0f + t * 1.4f, 160.0f);
        }
    };
    return s;
}

// A floor of 8 x 8 furnished rooms under a roof, seen along a row of open doors: a lamp in every room that reaches into the
// rooms around it, and somebody walking in every room, so the tiles of all lamps with shadows are drawn in every frame. What
// occlusion culling does for the shadows of local lights (docs/design/gpu-driven.md). Only by name (--scene rooms). Compare
// with --caster-occlusion sun.
Scene roomsScene(SceneRenderer& renderer) {
    Scene s;
    s.name = "rooms";
    camera(s.view, {4, 1.7f, 7}, {4.3f, 1.4f, -40}, 300.0f);
    gameLook(s.view.environment);
    s.view.environment.ambientOcclusion.intensity = 1.0f;
    s.view.lighting.sunIntensity = 8000.0f;
    Rng rng;
    std::vector<MeshHandle> kinds;
    for (int i = 0; i < 64; ++i) kinds.push_back(renderer.addMesh(makeSphereMesh(0.5f, 24 + i % 24, 14 + i % 12)));
    uint32_t entity = 1;
    auto put = [&](DrawItem it) {
        it.entity = entity++;
        s.items.push_back(it);
    };
    constexpr float kRoom = 8.0f, kHeight = 3.0f;
    constexpr int kRooms = 8;
    put(box({0, -0.1f, 0}, {200, 0.1f, 200}, 0.4f, 0.4f, 0.42f));
    put(box({0, kHeight, -28}, {68, 0.3f, 68}, 0.3f, 0.3f, 0.32f));
    constexpr float kLumens = 4.0f * 3.14159265f * 100000.0f;
    std::vector<Vec3> middles;
    for (int rz = 0; rz < kRooms; ++rz)
        for (int rx = 0; rx < kRooms; ++rx) {
            const float cx = (static_cast<float>(rx) - 3.5f) * kRoom, cz = -static_cast<float>(rz) * kRoom;
            middles.push_back({cx, 0, cz});
            const float r = rng.range(0.6f, 0.9f), g = rng.range(0.6f, 0.8f), b = rng.range(0.5f, 0.8f);
            for (int side = -1; side <= 1; side += 2) {  // a wall with a door in the middle towards -x and towards -z
                put(box({cx - kRoom * 0.5f, 0, cz + static_cast<float>(side) * 2.3f}, {0.2f, kHeight, 3.4f}, r, g, b));
                put(box({cx + static_cast<float>(side) * 2.3f, 0, cz - kRoom * 0.5f}, {3.4f, kHeight, 0.2f}, r, g, b));
            }
            for (int i = 0; i < 200; ++i) {
                const float size = rng.range(0.15f, 0.7f);
                float x = rng.range(0.9f, 3.6f), z = rng.range(-3.6f, 3.6f);  // (not in the way of the doors)
                if (rng.next() < 0.5f) x = -x;
                DrawItem it = box({cx + x, rng.range(0.0f, 2.0f), cz + z}, {size, size, size}, rng.next(), rng.next(), rng.next());
                it.mesh = kinds[static_cast<size_t>(rng.next() * 63.0f)];
                put(it);
            }
            SceneLight l;
            l.id = static_cast<uint64_t>(rz * kRooms + rx + 1);
            l.type = LightType::Point;
            l.position = {cx, 2.7f, cz};
            l.intensity = 0.03f * kLumens;
            l.range = 12.0f;
            l.castShadows = true;
            s.view.lighting.lights.push_back(l);
        }
    const size_t walkers = s.items.size();
    for (size_t i = 0; i < middles.size(); ++i) put(box({0, 0, 0}, {0.5f, 1.8f, 0.5f}, 0.8f, 0.4f, 0.3f));
    s.animate = [walkers, middles](Scene& scene, float t) {
        for (size_t i = 0; i < middles.size(); ++i) {
            DrawItem& it = scene.items[walkers + i];
            const float a = t * 0.9f + static_cast<float>(i);
            it.instance.position[0] = middles[i].x + 0.8f * std::cos(a);
            it.instance.position[2] = middles[i].z + 2.0f * std::sin(a);
        }
    };
    return s;
}

// A ball with simplified copies: every 2nd and 4th ring and segment of its own vertices.
MeshData ballWithLods(float radius, int segments, int rings) {
    MeshData m = makeSphereMesh(radius, segments, rings);
    const uint32_t row = static_cast<uint32_t>(segments) + 1;
    for (const int step : {2, 4}) {
        MeshLod lod;
        for (int r = 0; r < rings; r += step)
            for (int s = 0; s < segments; s += step) {
                const uint32_t a = static_cast<uint32_t>(r) * row + static_cast<uint32_t>(s), b = a + static_cast<uint32_t>(step);
                const uint32_t c = a + static_cast<uint32_t>(step) * row, d = c + static_cast<uint32_t>(step);
                for (const uint32_t i : {a, c, b, b, c, d}) lod.indices.push_back(i);
            }
        lod.parts.push_back({0, static_cast<uint32_t>(lod.indices.size()), 0});
        lod.error = radius * (1.0f - std::cos(3.14159265f * static_cast<float>(step) / static_cast<float>(rings)));
        m.lods.push_back(std::move(lod));
    }
    return m;
}

// A drive along a road: 4500 objects that stand still (meshes with simplified copies, 8 materials), six cars that move,
// a camera that never stops and a mirror every other frame. What a frame costs for objects that do nothing
// (docs/design/still-objects.md). Only by name (--scene road), best with --zones.
Scene roadScene(SceneRenderer& renderer) {
    Scene s;
    s.name = "road";
    gameLook(s.view.environment);
    s.view.environment.ambientOcclusion.intensity = 1.0f;
    s.quality.antiAliasing = AntiAliasing::TAA;
    Rng rng;
    std::vector<MeshHandle> meshes;
    for (int i = 0; i < 60; ++i) meshes.push_back(renderer.addMesh(ballWithLods(0.5f, 16 + 8 * (i % 4), 8 + 4 * (i % 5))));
    std::vector<MaterialHandle> materials;
    for (int i = 0; i < 8; ++i) materials.push_back(renderer.createMaterial(0, MaterialFile{}));
    s.items.push_back(box({0, -0.1f, -400}, {600, 0.1f, 1200}, 0.4f, 0.45f, 0.35f));
    s.items.back().entity = 1;
    for (uint32_t i = 0; i < 4500; ++i) {
        const float side = i % 2 ? 1.0f : -1.0f, size = rng.range(0.6f, 5.0f);
        DrawItem it = box({side * rng.range(5, 120), size * 0.4f, rng.range(-900, 60)}, {size, size * rng.range(0.6f, 1.6f), size}, rng.next(), rng.next(), rng.next(),
                          meshes[static_cast<size_t>(rng.next() * 59.0f)]);
        it.instance.yaw = rng.range(0, 6.28f);
        it.material = materials[static_cast<size_t>(rng.next() * 7.99f)];
        it.entity = i + 2;
        s.items.push_back(it);
    }
    const size_t cars = s.items.size();
    for (uint32_t i = 0; i < 6; ++i) {
        s.items.push_back(box({0, 0, 0}, {1.8f, 1.4f, 4.2f}, 0.8f, 0.2f, 0.2f));
        s.items.back().entity = static_cast<uint32_t>(cars) + i + 1;
    }
    for (int i = 0; i < 6; ++i) {  // street lamps
        SceneLight l;
        l.id = static_cast<uint64_t>(i + 1);
        l.type = LightType::Point;
        l.position = {i % 2 ? 5.0f : -5.0f, 6.0f, -20.0f * static_cast<float>(i)};
        l.intensity = 0.05f * 4.0f * 3.14159265f * 100000.0f;
        l.range = 14.0f;
        l.castShadows = true;
        s.view.lighting.lights.push_back(l);
    }
    s.hasMirror = true;
    s.animate = [cars](Scene& scene, float t) {
        const float z = 30.0f - 20.0f * t;
        camera(scene.view, {1.8f, 1.6f, z}, {1.8f, 1.4f, z - 20.0f}, 1200.0f);
        for (uint32_t i = 0; i < 6; ++i) {
            SceneInstance& in = scene.items[cars + i].instance;
            in.position[0] = i % 2 ? -1.8f : 1.8f;
            in.position[2] = z - 12.0f * static_cast<float>(i + 1) - 3.0f * std::sin(t + static_cast<float>(i));
        }
        const bool cut = scene.mirror.cut;
        scene.mirror = scene.view;
        scene.mirror.cut = cut;
        camera(scene.mirror, {1.8f, 1.6f, z}, {1.8f, 1.5f, z + 20.0f}, 1200.0f);
    };
    return s;
}

// A crown of a tree: bent leaves of 8 triangles in a ball 2 m wide, each turned another way.
MeshData crown(uint32_t leaves, float length, Rng& rng) {
    MeshData m;
    while (leaves > 0) {
        const Vec3 at{rng.range(-1, 1), rng.range(-1, 1), rng.range(-1, 1)};
        const Vec3 along = normalize(Vec3{rng.range(-1, 1), rng.range(-1, 1), rng.range(-1, 1)});
        if (lengthSq(at) > 1.0f) continue;
        --leaves;
        const Vec3 side = normalize(cross(along, std::abs(along.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0})), up = cross(side, along);
        const auto base = static_cast<uint32_t>(m.vertices.size());
        for (int i = 0; i < 10; ++i) {
            const float t = static_cast<float>(i / 2) / 4.0f - 0.5f, u = static_cast<float>(i % 2) - 0.5f;
            const Vec3 p = at + along * (t * length) + side * (u * length * 0.5f) + up * (length * 0.25f * t * t);
            m.vertices.push_back({{p.x, p.y, p.z}, {up.x, up.y, up.z}, 0xFFFFFFFFu, {u + 0.5f, t + 0.5f}});
        }
        for (uint32_t row = 0; row < 4; ++row)
            for (const uint32_t i : {0u, 1u, 2u, 2u, 1u, 3u}) m.indices.push_back(base + row * 2 + i);
    }
    computeBounds(m);
    return m;
}

// 1500 trees of 16 000 triangles each up to 200 m away, with the simplified copies the importer makes ("dense"), copies whose
// leaves only go ("thin") or none ("off"): what copies of plants are for (docs/design/mesh-lod.md).
// `smallLeaves`: 64 000 triangles, leaves half as long; copies whose leaves only go let the crowns far away vanish. Only by name (--scene plants).
Scene plantsScene(SceneRenderer& renderer, const std::string& copies, bool smallLeaves) {
    Scene s;
    s.name = "plants";
    gameLook(s.view.environment);
    s.quality.antiAliasing = AntiAliasing::TAA;
    camera(s.view, {0, 3, 0}, {0, 3, -20}, 400.0f);
    Rng rng;
    std::vector<MeshHandle> crowns;
    for (int i = 0; i < 4; ++i) {
        MeshData m = smallLeaves ? crown(8000, 0.06f, rng) : crown(2000, 0.12f, rng);
        MeshLodSettings settings;
        settings.thinLeaves = settings.checkPictures = copies != "thin";
        if (copies != "off") buildMeshLods(m, settings);
        crowns.push_back(renderer.addMesh(m));
    }
    s.items.push_back(box({0, -0.1f, -100}, {400, 0.1f, 400}, 0.35f, 0.4f, 0.25f));
    for (int i = 0; i < 1500; ++i) {
        const float x = rng.range(-120, 120), z = rng.range(-200, -6), size = rng.range(1.8f, 3.0f);
        s.items.push_back(box({x, size * 0.6f, z}, {0.3f, size * 1.2f, 0.3f}, 0.3f, 0.2f, 0.12f));
        DrawItem it = box({x, size * 1.7f, z}, {size, size, size}, 0.2f, rng.range(0.35f, 0.5f), 0.12f, crowns[static_cast<size_t>(i % 4)]);
        it.instance.yaw = rng.range(0, 6.28f);
        s.items.push_back(it);
    }
    for (size_t i = 0; i < s.items.size(); ++i) s.items[i].entity = static_cast<uint32_t>(i + 1);
    s.shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    return s;
}

struct Result {
    std::string scene;
    std::vector<double> cpuMs;
    std::map<std::string, std::vector<float>> gpu;  // pass -> per measured frame
    std::vector<double> gpuFrame;                   // all passes of a frame
    std::vector<std::string> order;
    uint32_t drawCalls = 0, instances = 0, passes = 0, occluded = 0, occludedCasters = 0;
    uint64_t triangles = 0;
    // shadows, mean per measured frame: cascades and local light tiles drawn, tiles kept from earlier frames
    double cascades = 0, cascadesCached = 0, tilesDrawn = 0, tilesCached = 0, shadowDrawCalls = 0, shadowTriangles = 0;
};

// The 10th percentile: what a frame costs when nothing else (other programs, a lower GPU clock)
// gets in the way; steadier between runs than the median on a desktop.
double p10(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 10];
}
double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}
double mean(const std::vector<double>& v) {
    double s = 0;
    for (double x : v) s += x;
    return v.empty() ? 0 : s / static_cast<double>(v.size());
}

void writePpm(rhi::Device& device, SceneRenderer& scene, const fs::path& path) {
    const std::vector<uint8_t> px = rhi::readTexture(device, scene.colorImage(), W, H);
    if (px.empty()) return;
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << W << " " << H << "\n255\n";
    for (size_t i = 0; i < px.size(); i += 4) out.write(reinterpret_cast<const char*>(px.data() + i), 3);
}

bool readPpm(const fs::path& path, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgb) {
    std::ifstream in(path, std::ios::binary);
    std::string magic;
    int maxValue = 0;
    if (!(in >> magic >> w >> h >> maxValue) || magic != "P6" || maxValue != 255) return false;
    in.get();
    rgb.resize(size_t{w} * h * 3);
    return static_cast<bool>(in.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size())));
}

// Image comparison with a tolerance: the same scene through another backend, tier or build.
// mean: mean absolute difference per channel (0..255); bad: share of pixels with a channel off by
// more than `threshold`.
struct ImageDiff {
    bool ok = false;
    double mean = 0, bad = 0;
};
ImageDiff compareImages(const fs::path& a, const fs::path& b, int threshold = 24) {
    ImageDiff d;
    uint32_t wa = 0, ha = 0, wb = 0, hb = 0;
    std::vector<uint8_t> pa, pb;
    if (!readPpm(a, wa, ha, pa) || !readPpm(b, wb, hb, pb) || wa != wb || ha != hb) return d;
    uint64_t sum = 0, badPixels = 0;
    for (size_t i = 0; i < pa.size(); i += 3) {
        int worst = 0;
        for (size_t c = 0; c < 3; ++c) {
            const int diff = std::abs(int(pa[i + c]) - int(pb[i + c]));
            sum += static_cast<uint64_t>(diff);
            worst = std::max(worst, diff);
        }
        if (worst > threshold) ++badPixels;
    }
    d.ok = true;
    d.mean = static_cast<double>(sum) / static_cast<double>(pa.size());
    d.bad = static_cast<double>(badPixels) / static_cast<double>(pa.size() / 3);
    return d;
}

// --zones: the CPU time of every zone of the renderer in a frame (all its calls together), over the measured frames.
void printZones(const std::string& scene) {
    const profiler::Capture c = profiler::Recorder::instance().snapshot(false);
    std::map<std::string, std::vector<double>> times;
    size_t frames = 0;
    for (const profiler::Frame& frame : c.frames) {
        std::map<uint32_t, double> sums;
        for (uint32_t z = frame.firstZone; z < frame.firstZone + frame.zoneCount; ++z) sums[c.zones[z].name] += static_cast<double>(c.zones[z].duration()) / 1e6;
        ++frames;
        for (const auto& [name, ms] : sums)
            if (c.names[name].rfind("Render: ", 0) == 0) times[c.names[name]].push_back(ms);
    }
    std::printf("%s: zones, ms per frame (mean / median / 10th percentile), %zu frames\n", scene.c_str(), frames);
    for (auto& [name, v] : times) std::printf("    %-32s %7.4f %7.4f %7.4f\n", name.c_str(), mean(v), median(v), p10(v));
}

Result run(AppWindow& app, SceneRenderer& renderer, Scene& s, int warmup, int frames, const fs::path& outDir) {
    Result r;
    r.scene = s.name;
    renderer.setQuality(s.quality);
    renderer.setShadowSettings(s.shadows);
    s.view.cut = true;
    // a fixed clock: animated things (water, clouds, effects) look the same on every run
    const float dt = 1.0f / 60.0f;
    auto step = [&s](float t) {
        if (s.animate) s.animate(s, t);
        if (s.sunCycle > 0.0f) s.view.lighting.sunDirection = movingSun(t, s.sunCycle);
    };
    const SceneRenderer::TargetHandle mirror = s.hasMirror ? renderer.createTarget() : 0;
    if (mirror) {
        renderer.setTarget(mirror);
        renderer.ensureTarget(W / 4, H / 4);
        renderer.setTarget(0);
        s.mirror.cut = true;
    }
    auto drawMirror = [&](rhi::CommandList& cmd, uint32_t frameIndex, int f) {
        if (!mirror || f % 2 != 0) return;
        renderer.setTarget(mirror);
        renderer.render(cmd, frameIndex, s.mirror, s.items);
        renderer.setTarget(0);
        s.mirror.cut = false;
    };
    for (int f = 0; f < warmup + frames; ++f) {
        if (g_profile && f == warmup) profiler::Recorder::instance().clear();
        s.view.time = static_cast<float>(f) * dt;
        s.view.deltaTime = dt;
        step(s.view.time);
        if (g_idle) app.device().waitIdle();
        app.pollEvents({});
        app.beginUi();
        double cpu = 0;
        double statsMs = 0;
        if (g_perfStats || g_profile) {  // the game client's main loop: the statistics' frame, then the profiler's
            const auto t0 = std::chrono::steady_clock::now();
            perf::frame();
            statsMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            ME_PROFILE_FRAME("Bench");
        }
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) {
            const auto t0 = std::chrono::steady_clock::now();
            drawMirror(cmd, frameIndex, f);
            renderer.render(cmd, frameIndex, s.view, s.items);
            if (g_perfStats || g_profile) renderer.reportPerformance();
            cpu = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() + statsMs;
        });
        s.view.cut = false;
        if (f == 0 && s.view.environment.liveLight.enabled + s.view.environment.surfaceCache.enabled > 0) app.device().waitPipelines();  // (its pipelines are compiled in the background)
        if (f < warmup) continue;
        // what the frame cost the CPU to record: building + recording the list, and its translation
        // into native commands by the backend (at submit)
        r.cpuMs.push_back(cpu + app.device().lastTranslateMs());
        // passes of the same name in one frame (bloom levels, shadow tiles) are added up
        std::map<std::string, float> frame;
        for (const RGPassInfo& p : renderer.graph().passInfo()) {
            if (p.culled || p.gpuMs < 0) continue;
            if (!frame.count(p.name) && !r.gpu.count(p.name)) r.order.push_back(p.name);
            frame[p.name] += p.gpuMs;
        }
        double total = 0;
        for (const auto& [name, ms] : frame) {
            r.gpu[name].push_back(ms);
            total += ms;
        }
        if (!frame.empty()) r.gpuFrame.push_back(total);
        const RenderStats& st = renderer.stats();
        r.cascades += st.shadowCascades;
        r.cascadesCached += st.shadowCascadesCached;
        r.tilesDrawn += st.shadowViews;
        r.tilesCached += st.shadowViewsCached;
        r.shadowDrawCalls += st.shadowDrawCalls;
        r.shadowTriangles += static_cast<double>(st.shadowTriangles);
    }
    {
        const double n = std::max(frames, 1);
        r.cascades /= n;
        r.cascadesCached /= n;
        r.tilesDrawn /= n;
        r.tilesCached /= n;
        r.shadowDrawCalls /= n;
        r.shadowTriangles /= n;
    }
    if (g_zones) printZones(s.name);
    const RenderStats& st = renderer.stats();
    r.drawCalls = st.drawCalls;
    r.instances = st.instances;
    r.occluded = st.occluded;
    r.occludedCasters = st.occludedCasters;
    r.triangles = st.triangles;
    r.passes = renderer.graph().stats().passes - renderer.graph().stats().culled;
    if (!outDir.empty()) {
        // The image: the same 90 frames from the same moment whatever was measured before (frame
        // counts, runs), effects started again, temporal history cut.
        for (SceneEffect& fx : s.view.lighting.effects) ++fx.restart;
        s.view.cut = true;
        for (int f = 0; f < 90; ++f) {
            s.view.time = 10.0f + static_cast<float>(f) * dt;
            s.view.deltaTime = dt;
            step(s.view.time);
            app.pollEvents({});
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) {
                drawMirror(cmd, frameIndex, f);
                renderer.render(cmd, frameIndex, s.view, s.items);
            });
            s.view.cut = false;
        }
        writePpm(app.device(), renderer, outDir / (s.name + ".ppm"));
    }
    if (mirror) renderer.destroyTarget(mirror);
    return r;
}

std::string gpuDescription(rhi::Device& device) {
    const rhi::Caps& c = device.caps();
    return c.adapterName + ", " + c.driver + ", " + c.apiVersion + " (" + rhi::backendName(c.backend) + " " + rhi::tierName(c.tier) + ")";
}

}  // namespace

int main(int argc, char** argv) {
    std::string which = "all", only, copies = "dense", vfxDir, shaderDir = ME_SHADER_DIR;
    bool smallLeaves = false;
    int frames = 300, warmup = 120, runs = 1;
    int cascadeOverride = 0;     // --cascades N: every scene with N sun cascades (cost per cascade)
    // shadows (docs/design/shadows-gi.md): --no-fit (cascades over the whole shadow distance), --staggered
    // (far cascades in turn), --contact (contact shadows), --sun-step <degrees>
    bool casterOcclusion = true, tileOcclusion = true;  // (sun: not in the tiles of lamps)
    bool noFit = false, staggered = false, contact = false;
    int depthOfField = 0;  // --dof 1|2: depth of field in every scene, Gaussian or Bokeh (docs/design/depth-of-field.md), with the focus at 6 m
    // --crowd-static: the characters of "crowd" cast no shadows (atlas tiles stay cached); --no-shadow-cache:
    // every atlas tile every frame (with both: what the static casters of the tiles cost)
    bool crowdStatic = false, noShadowCache = false;
    bool everyFrame = false;  // --every-frame: every cascade every frame (the default is staggered)
    // --clip-leaves: the forest's leaf cards with an alpha-clipped material
    bool clipLeaves = false;
    // --render-path deferred: package me.render.deferred; --no-prepass: the effects that need the depth prepass off
    // (AO, SSR, contact shadows): what overdraw costs without it
    RenderPath renderPath = RenderPath::ClusteredForward;
    GpuWork gpuCulling = GpuWork::Auto, occlusionCulling = GpuWork::Auto, depthPrepass = GpuWork::Auto, lightAssignment = GpuWork::Auto;
    bool noPrepass = false;
    bool lean = true;
    int msaa = 0;
    int ssgi = -1;  // --ssgi [1..4]: screen-space global illumination on in every scene at this quality (docs/design/ssgi.md)
    int live = 0;   // --live [1..3]: light found with rays (docs/design/live-light.md) in every scene at this quality; --live-sun: the sun's shadows too
    bool liveSun = false;
    int surfaceCache = 0;  // --surface-cache [1..4] (docs/design/surface-cache-gi.md); --own-tree: without the card's ray tracing units
    bool ownTree = false;
    float sunStep = 0.0f;
    float sunCycle = 0.0f;       // --moving-sun [s]: also every scene with a moving sun (<name>_sun)
    bool materialBatching = true;  // --material-batching off: a draw per material
    int meshArena = static_cast<int>(SceneRenderer::kMeshArenaMegabytes);  // --mesh-arena <MB>: 0 gives every mesh its own buffers
    int probes = -1;  // --probes: ReflectionProbeMode of the probes in every scene
    bool validation = false, noImages = false;
    fs::path outDir, compareDir;
    ContextSettings graphics;  // --tier=compat: the Compat tier (its limits) on this card
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--scene") == 0 && i + 1 < argc) which = argv[++i];
        else if (std::strcmp(argv[i], "--only") == 0 && i + 1 < argc) only = argv[++i];
        else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = std::max(1, std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) warmup = std::max(0, std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--runs") == 0 && i + 1 < argc) runs = std::max(1, std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--vfx") == 0 && i + 1 < argc) vfxDir = argv[++i];
        else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) outDir = argv[++i];
        else if (std::strcmp(argv[i], "--validation") == 0) validation = true;
        else if (std::strcmp(argv[i], "--debug-markers") == 0) graphics.debugMarkers = true;  // labels reach the driver (cost per pass)
        else if (std::strcmp(argv[i], "--frame-capture") == 0) graphics.frameCapture = true;   // every texture TransferSrc (editor device)
        else if (std::strcmp(argv[i], "--no-images") == 0) noImages = true;
        else if (std::strcmp(argv[i], "--material-batching") == 0 && i + 1 < argc) materialBatching = std::strcmp(argv[++i], "off") != 0;
        else if (std::strcmp(argv[i], "--mesh-arena") == 0 && i + 1 < argc) meshArena = std::max(0, std::atoi(argv[++i]));
        // the profiler's costs (docs/design/profiler-benchmark.md): the always-on statistics as the game client
        // has them, a profiler recording (zones, counters, GPU track), C++ sampling during the recording
        else if (std::strcmp(argv[i], "--perf") == 0) g_perfStats = true;
        else if (std::strcmp(argv[i], "--profile") == 0) g_profile = true;
        else if (std::strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            if (std::sscanf(argv[++i], "%ux%u", &W, &H) != 2 || W < 16 || H < 16) return std::printf("--size <width>x<height>\n"), 2;
        }
        else if (std::strcmp(argv[i], "--idle") == 0) g_idle = true;
        else if (std::strcmp(argv[i], "--zones") == 0) g_profile = g_zones = true;
        else if (std::strcmp(argv[i], "--sample") == 0) g_profile = g_sample = true;
        else if (std::strcmp(argv[i], "--compare") == 0 && i + 1 < argc) compareDir = argv[++i];
        else if (std::strcmp(argv[i], "--shaders") == 0 && i + 1 < argc) shaderDir = argv[++i];
        else if (std::strcmp(argv[i], "--cascades") == 0 && i + 1 < argc) cascadeOverride = std::clamp(std::atoi(argv[++i]), 1, 4);
        else if (std::strcmp(argv[i], "--no-fit") == 0) noFit = true;
        else if (std::strcmp(argv[i], "--no-prepass") == 0) noPrepass = true;
        else if (std::strcmp(argv[i], "--lean") == 0 && i + 1 < argc) lean = std::strcmp(argv[++i], "off") != 0;
        else if (std::strcmp(argv[i], "--msaa") == 0 && i + 1 < argc) msaa = std::atoi(argv[++i]);  // 2, 4, 8 samples instead of the scene's anti-aliasing
        else if (std::strcmp(argv[i], "--render-path") == 0 && i + 1 < argc) renderPath = std::strcmp(argv[++i], "deferred") == 0 ? RenderPath::Deferred : RenderPath::ClusteredForward;
        else if (std::strcmp(argv[i], "--gpu-culling") == 0 && i + 1 < argc && gpuWorkFromName(argv[i + 1], gpuCulling)) ++i;
        else if (std::strcmp(argv[i], "--occlusion-culling") == 0 && i + 1 < argc && gpuWorkFromName(argv[i + 1], occlusionCulling)) ++i;
        else if (std::strcmp(argv[i], "--depth-prepass") == 0 && i + 1 < argc && gpuWorkFromName(argv[i + 1], depthPrepass)) ++i;
        else if (std::strcmp(argv[i], "--caster-occlusion") == 0 && i + 1 < argc) casterOcclusion = std::strcmp(argv[++i], "off") != 0, tileOcclusion = casterOcclusion && std::strcmp(argv[i], "sun") != 0;
        else if (std::strcmp(argv[i], "--light-assignment") == 0 && i + 1 < argc && gpuWorkFromName(argv[i + 1], lightAssignment)) ++i;
        else if (std::strcmp(argv[i], "--crowd-static") == 0) crowdStatic = true;
        else if (std::strcmp(argv[i], "--no-shadow-cache") == 0) noShadowCache = true;
        else if (std::strcmp(argv[i], "--staggered") == 0) staggered = true;
        else if (std::strcmp(argv[i], "--every-frame") == 0) everyFrame = true;
        else if (std::strcmp(argv[i], "--clip-leaves") == 0) clipLeaves = true;
        else if (std::strcmp(argv[i], "--ssgi") == 0) {
            ssgi = 3;
            if (i + 1 < argc && argv[i + 1][0] != '-') ssgi = std::clamp(std::atoi(argv[++i]), 0, 4);
        }
        else if (std::strcmp(argv[i], "--live") == 0) {
            live = 2;
            if (i + 1 < argc && argv[i + 1][0] != '-') live = std::clamp(std::atoi(argv[++i]), 0, 3);
        }
        else if (std::strcmp(argv[i], "--live-sun") == 0) liveSun = true;
        else if (std::strcmp(argv[i], "--surface-cache") == 0) {
            surfaceCache = 3;
            if (i + 1 < argc && argv[i + 1][0] != '-') surfaceCache = std::clamp(std::atoi(argv[++i]), 0, 4);
        }
        else if (std::strcmp(argv[i], "--own-tree") == 0) ownTree = true;
        else if (std::strcmp(argv[i], "--contact") == 0) contact = true;
        else if (std::strcmp(argv[i], "--dof") == 0 && i + 1 < argc) depthOfField = std::clamp(std::atoi(argv[++i]), 0, 2);
        else if (std::strcmp(argv[i], "--copies") == 0 && i + 1 < argc) copies = argv[++i];
        else if (std::strcmp(argv[i], "--small-leaves") == 0) smallLeaves = true;
        else if (std::strcmp(argv[i], "--probes") == 0 && i + 1 < argc)
            probes = static_cast<int>(std::strcmp(argv[++i], "live") == 0 ? ReflectionProbeMode::Live : ReflectionProbeMode::OnDemand);
        else if (std::strcmp(argv[i], "--sun-step") == 0 && i + 1 < argc) sunStep = static_cast<float>(std::atof(argv[++i]));
        else if (std::strcmp(argv[i], "--moving-sun") == 0) {
            sunCycle = 60.0f;
            if (i + 1 < argc && argv[i + 1][0] != '-') sunCycle = std::max(1.0f, static_cast<float>(std::atof(argv[++i])));
        }
        else if (std::string flagError; parseGraphicsFlag(argv[i], graphics, &flagError)) {
            if (!flagError.empty()) std::printf("%s\n", flagError.c_str());
        } else {
            std::printf("usage: render_bench [--scene simple|many|outdoor|vfx|interior|forest|crowd|layers|meshes|city|rooms|road|plants|relief|base|new|all] [--frames N] [--warmup N] [--runs N] [--vfx <dir>] [--out <dir>] [--validation] [--render-path forward|deferred] [--gpu-culling auto|off|on] [--light-assignment auto|off|on] [--no-prepass] [--lean off] [--ssgi [0..4]] [--surface-cache [1..4]] [--own-tree] [--live [1..3]] [--live-sun] [--cascades N] [--copies dense|thin|off] [--small-leaves] [--moving-sun [seconds]] [--tier=auto|full|compat] [--rhi=vulkan|webgpu|webgpu-d3d11|...]\n");
            return 2;
        }
    }
    if (outDir.empty()) outDir = fs::absolute(fs::path(argv[0])).parent_path() / "render_bench_out";
    std::error_code ec;
    fs::create_directories(outDir, ec);
    setLogSink(sink);

    registerTerrainRendering();
    registerWaterRendering();
    registerVfxRendering();
    deferred::registerDeferredLighting();
#ifdef ME_LIVE_LIGHT
    if (ownTree) {  // (read when the first view asks for the light)
#ifdef _WIN32
        _putenv_s("ME_LIVE_LIGHT_TREE", "1");
#else
        setenv("ME_LIVE_LIGHT_TREE", "1", 1);
#endif
    }
    if (live > 0 || surfaceCache > 0) registerLiveLight();
#endif
#ifdef ME_WEBGPU_BACKEND
    registerWebGpuBackend();
#endif

    AppWindowSettings ws;
    ws.title = "render_bench";
    ws.width = 320;
    ws.height = 200;
    ws.context = graphics;
    ws.context.validation = validation;
    ws.context.vsync = false;
    ws.shaderDirectory = shaderDir;
    AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("no GPU: %s\n", error.c_str());
        return 1;
    }
    profiling::setThreadName("Main");
    if (live > 0 && !app.device().caps().rayQuery) std::printf("--live: %s\n", app.device().caps().rayQueryReason.c_str());
    if (g_profile) {  // recording the whole run (the newest frames are kept, as in the editor)
        profiler::Recorder::instance().setSampling(g_sample);
        profiler::Recorder::instance().start("Bench", 600);
        std::printf("profiler recording%s\n", g_sample ? " with C++ sampling" : "");
    }
    SceneRenderer renderer;
    if (!renderer.init(app.device(), ws.shaderDirectory, &error)) {
        std::printf("renderer: %s\n", error.c_str());
        return 1;
    }
    renderer.leanPipelines().setMode(lean ? LeanPipelines::Mode::Always : LeanPipelines::Mode::Off);
    renderer.setMeshArena(static_cast<uint32_t>(meshArena));
    renderer.setMaterialBatching(materialBatching);
    std::vector<fs::path> effects;
    if (!vfxDir.empty())
        for (const auto& e : fs::directory_iterator(vfxDir, ec))
            if (e.path().extension() == ".vfxc") effects.push_back(e.path());
    std::sort(effects.begin(), effects.end());
    AssetLoader loader;
    loader.effect = [&effects](uint64_t id, vfx::CompiledEffect& out) {
        return id >= 1 && id <= effects.size() && vfx::readCompiledEffect(effects[static_cast<size_t>(id - 1)], out);
    };
    renderer.setAssetLoader(loader);
    renderer.ensureTarget(W, H);
    renderer.setRenderPath(renderPath);
    renderer.setGpuCulling(gpuCulling);
    renderer.setOcclusionCulling(occlusionCulling);
    renderer.setDepthPrepass(depthPrepass);
    renderer.setCasterOcclusionCulling(casterOcclusion);
    renderer.setTileOcclusionCulling(tileOcclusion);
    renderer.setLightAssignment(lightAssignment);
    ShadowSettings shadows;
    renderer.setShadowSettings(shadows);

    // "base": the four scenes of the renderer's own measurements (rhi-benchmark.md); "new": the scenes
    // added for shadows and global illumination (shadows-gi-benchmark.md); "all": both
    std::vector<Scene> scenes;
    auto want = [&](const char* name, bool isNew) { return which == "all" || which == name || which == (isNew ? "new" : "base"); };
    if (want("simple", false)) scenes.push_back(simpleScene());
    if (want("many", false)) scenes.push_back(manyScene(renderer));
    if (want("outdoor", false)) scenes.push_back(outdoorScene());
    if (want("vfx", false) && !effects.empty()) scenes.push_back(vfxScene(effects.size()));
    if (want("interior", true)) scenes.push_back(interiorScene());
    MaterialHandle clipMaterial = 0;
    if (clipLeaves) {
        auto words = [&](const char* entry) {
            std::ifstream f(fs::path(shaderDir) / (std::string("defaultclip.") + entry + rhi::shaderFileSuffix(app.device().caps())), std::ios::binary);
            const std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            std::vector<uint32_t> w((bytes.size() + 3) / 4, 0u);
            if (!bytes.empty()) std::memcpy(w.data(), bytes.data(), bytes.size());
            return w;
        };
        CompiledShader clip;
        clip.name = "Default (alpha clip)";
        clip.state.alphaClip = true;
        clip.state.cull = CullMode::Off;
        clip.vertexSpirv = words("vsMain");
        clip.fragmentSpirv = words("psMain");
        clip.shadowSpirv = words("psShadow");
        if (const ShaderHandle sh = renderer.createShader(clip, &error)) clipMaterial = renderer.createMaterial(sh, MaterialFile{});
        if (!clipMaterial) std::printf("--clip-leaves: no alpha-clip material (%s)\n", error.c_str());
    }
    if (want("forest", true)) scenes.push_back(forestScene(renderer, clipMaterial));
    if (want("crowd", true)) scenes.push_back(crowdScene(renderer));
    if (which == "meshes") scenes.push_back(meshesScene(renderer));
    if (which == "materials") scenes.push_back(materialsScene(renderer, app.device().caps()));
    if (which == "relief") reliefScenes(renderer, app.device().caps(), scenes);
    if (which == "characters") scenes.push_back(charactersScene(renderer));
    if (which == "city") scenes.push_back(cityScene(renderer));
    if (which == "rooms") scenes.push_back(roomsScene(renderer));
    if (which == "road") scenes.push_back(roadScene(renderer));
    if (which == "plants") scenes.push_back(plantsScene(renderer, copies, smallLeaves));
    if (which == "layers") scenes.push_back(layersScene());  // (by name only: the reference figures of "all" stay comparable)
    if (cascadeOverride > 0)
        for (Scene& s : scenes) s.shadows.cascadeCount = static_cast<uint32_t>(cascadeOverride);
    for (Scene& s : scenes) {
        if (noFit) s.shadows.fitToDepth = false;
        if (staggered) s.shadows.cascadeUpdate = CascadeUpdate::Staggered;
        if (everyFrame) s.shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
        if (contact) s.shadows.contact.enabled = true;
        if (depthOfField > 0) {
            s.view.environment.depthOfField.mode = depthOfField;
            s.view.environment.depthOfField.focusDistance = 6.0f;
            s.view.environment.depthOfField.aperture = 2.8f;
        }
        for (int i = 0; probes >= 0 && i < 8; ++i) {
            SceneReflectionProbe p;
            p.id = 9000 + static_cast<uint64_t>(i);
            p.position = s.view.cameraPosition + Vec3{(i & 1) ? 10.0f : -10.0f, (i & 2) ? 5.0f : -5.0f, (i & 4) ? 10.0f : -10.0f};
            p.size = {20, 10, 20};
            p.captureOffset = Vec3(s.view.cameraPosition - p.position) * 0.9f;
            p.blendDistance = 2.0f;
            p.mode = static_cast<ReflectionProbeMode>(probes);
            s.view.lighting.reflectionProbes.push_back(p);
        }
        if (msaa > 1) s.quality.antiAliasing = msaa >= 8 ? AntiAliasing::MSAA8 : msaa >= 4 ? AntiAliasing::MSAA4 : AntiAliasing::MSAA2;
        if (noPrepass) {
            s.view.environment.ambientOcclusion.intensity = 0.0f;
            s.view.environment.ssr.enabled = 0;
            s.shadows.contact.enabled = false;
        }
        s.shadows.sunDirectionStep = sunStep;
        if (noShadowCache) s.shadows.cacheLocalShadows = false;
        if (ssgi >= 0) {
            s.view.environment.ssgi.enabled = ssgi > 0 ? 1 : 0;
            s.quality.ssgiQuality = static_cast<uint32_t>(ssgi);
        }
        if (surfaceCache > 0) {
            s.view.environment.surfaceCache.enabled = 1;
            s.quality.surfaceCacheQuality = static_cast<uint32_t>(surfaceCache);
        }
        if (live > 0) {
            s.view.environment.liveLight.enabled = 1;
            s.view.environment.liveLight.sunShadows = liveSun ? 1 : 0;
            s.quality.liveLightQuality = static_cast<uint32_t>(live);
        }
        if (crowdStatic && s.name == "crowd")
            for (DrawItem& it : s.items)
                if (it.boneCount) it.castShadows = false;
    }
    if (sunCycle > 0.0f) {
        const size_t count = scenes.size();
        for (size_t i = 0; i < count; ++i) {
            if (scenes[i].name == "vfx") continue;  // the effects' own scene: the sun barely matters
            Scene moving = scenes[i];
            moving.name += "_sun";
            moving.sunCycle = sunCycle;
            scenes.push_back(std::move(moving));
        }
    }
    if (!only.empty()) std::erase_if(scenes, [&](const Scene& s) { return s.name.find(only) == std::string::npos; });
    if (scenes.empty()) {
        std::printf("no scene to measure (vfx needs --vfx <dir of .vfxc files>)\n");
        return 2;
    }

    const std::string gpu = gpuDescription(app.device());
    std::printf("GPU: %s\n%dx%d, %d warm-up + %d measured frames, %d run(s)\n", gpu.c_str(), W, H, warmup, frames, runs);
    std::ofstream md(outDir / "bench.md", std::ios::app);
    md << "\n## " << gpu << " — " << W << "x" << H << ", " << frames << " frames\n";
    // Runs interleave the scenes. The GPU's clocks change with its load (a light scene can run at
    // half the clock of the one before), so a scene's figure is the best run (the least disturbed
    // one) and the spread over the runs is printed next to it.
    struct Summary {
        std::vector<double> cpu, gpu, cpuP10, gpuP10;
        std::string bestPasses;
        double bestGpu = 1e30;
        uint32_t passes = 0, drawCalls = 0, instances = 0;
        uint64_t triangles = 0;
        double cascades = 0, cascadesCached = 0, tilesDrawn = 0, tilesCached = 0, shadowDrawCalls = 0, shadowTriangles = 0;
    };
    std::vector<Summary> summary(scenes.size());
    for (int run_ = 0; run_ < runs; ++run_)
        for (size_t si = 0; si < scenes.size(); ++si) {
            Scene& s = scenes[si];
            const Result r = ::run(app, renderer, s, warmup, frames, noImages ? fs::path() : outDir);
            std::string passes;
            for (const std::string& name : r.order) {
                const auto& v = r.gpu.at(name);
                char line[256];
                std::snprintf(line, sizeof line, "    %-28s %7.3f ms\n", name.c_str(), median(std::vector<double>(v.begin(), v.end())));
                passes += line;
            }
            const double cpu = median(r.cpuMs), gpuMs = median(r.gpuFrame);
            std::printf("%-8s run %d: CPU %.3f ms (mean %.3f), GPU %.3f ms\n", s.name.c_str(), run_ + 1, cpu, mean(r.cpuMs), gpuMs);
            Summary& sum = summary[si];
            sum.cpu.push_back(cpu);
            sum.gpu.push_back(gpuMs);
            sum.cpuP10.push_back(p10(r.cpuMs));
            sum.gpuP10.push_back(p10(r.gpuFrame));
            if (gpuMs < sum.bestGpu) {
                sum.bestGpu = gpuMs;
                sum.bestPasses = passes;
            }
            sum.passes = r.passes;
            sum.drawCalls = r.drawCalls;
            sum.instances = r.instances;
            sum.triangles = r.triangles;
            sum.cascades = r.cascades;
            sum.cascadesCached = r.cascadesCached;
            sum.tilesDrawn = r.tilesDrawn;
            sum.tilesCached = r.tilesCached;
            sum.shadowDrawCalls = r.shadowDrawCalls;
            sum.shadowTriangles = r.shadowTriangles;
            if (r.occluded > 0) std::printf("%-8s        %u of %u instances hidden behind others\n", s.name.c_str(), r.occluded, r.instances);
            if (r.occludedCasters > 0) std::printf("%-8s        %u shadow casters hidden from the sun and the lamps (all shadow maps of a frame)\n", s.name.c_str(), r.occludedCasters);
        }
    md << "\n| scene | CPU record (ms) | GPU frame (ms) | CPU runs | GPU runs | passes | draw calls | instances | triangles | CPU p10 (ms) | GPU p10 (ms) |\n"
          "|---|---|---|---|---|---|---|---|---|---|---|\n";
    for (size_t si = 0; si < scenes.size(); ++si) {
        const Summary& sum = summary[si];
        auto list = [](const std::vector<double>& v) {
            std::string out;
            for (double x : v) {
                char b[32];
                std::snprintf(b, sizeof b, "%s%.3f", out.empty() ? "" : " / ", x);
                out += b;
            }
            return out;
        };
        const double cpu = *std::min_element(sum.cpu.begin(), sum.cpu.end());
        const double gpuMs = *std::min_element(sum.gpu.begin(), sum.gpu.end());
        char row[1024];
        std::snprintf(row, sizeof row, "| %s | %.3f | %.3f | %s | %s | %u | %u | %u | %llu | %.3f | %.3f |\n", scenes[si].name.c_str(), cpu, gpuMs, list(sum.cpu).c_str(),
                      list(sum.gpu).c_str(), sum.passes, sum.drawCalls, sum.instances, static_cast<unsigned long long>(sum.triangles),
                      *std::min_element(sum.cpuP10.begin(), sum.cpuP10.end()), *std::min_element(sum.gpuP10.begin(), sum.gpuP10.end()));
        md << row;
        std::printf("%s", row);
    }
    // shadows (last run, mean per frame): what the cascades and the local light atlas cost to keep up
    const char* shadowHeader =
        "\n| scene | cascades drawn | cascades kept | atlas tiles drawn | atlas tiles cached | shadow draw calls | shadow triangles |\n"
        "|---|---|---|---|---|---|---|\n";
    md << shadowHeader;
    std::printf("%s", shadowHeader);
    for (size_t si = 0; si < scenes.size(); ++si) {
        const Summary& sum = summary[si];
        char row[512];
        // "(shadows)" after the name: scripts\render-bench-ab.ps1 reads only the timing rows
        std::snprintf(row, sizeof row, "| %s (shadows) | %.1f | %.1f | %.1f | %.1f | %.0f | %.0f |\n", scenes[si].name.c_str(), sum.cascades,
                      sum.cascadesCached, sum.tilesDrawn, sum.tilesCached, sum.shadowDrawCalls, sum.shadowTriangles);
        md << row;
        std::printf("%s", row);
    }
    for (size_t si = 0; si < scenes.size(); ++si)
        md << "\n<details><summary>" << scenes[si].name << ": GPU per pass (median, best run)</summary>\n\n```\n" << summary[si].bestPasses
           << "```\n</details>\n";
    int differing = 0;
    if (!compareDir.empty()) {
        md << "\nImage comparison with " << compareDir.string() << ":\n\n";
        for (const Scene& s : scenes) {
            const ImageDiff d = compareImages(outDir / (s.name + ".ppm"), compareDir / (s.name + ".ppm"));
            // temporal effects and GPU-ordered particles differ a little between runs; a broken pass does not
            const bool same = d.ok && d.mean <= 1.5 && d.bad <= 0.01;
            if (!same) ++differing;
            char line[256];
            std::snprintf(line, sizeof line, "  %-8s %s (mean difference %.3f, pixels off by more than 24: %.3f%%)\n", s.name.c_str(),
                          !d.ok ? "NO REFERENCE" : same ? "same" : "DIFFERENT", d.mean, d.bad * 100.0);
            std::printf("%s", line);
            md << line;
        }
    }
    app.device().waitIdle();
    renderer.shutdown();
    app.shutdown();
    std::printf("vulkan validation errors: %d%s\n", g_vulkanErrors, validation ? "" : " (validation off)");
    return g_vulkanErrors == 0 && differing == 0 ? 0 : 1;
}
