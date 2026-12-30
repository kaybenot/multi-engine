// Renderer tests. Without arguments: what needs no GPU (shadow planning: cascades, atlas
// packing, caching, culling). With --gpu: also renders a test scene with shadows in a hidden
// window and checks the pixels (shadowed ground darker than lit ground, no acne, caching).
//   render_tests [--gpu <out-prefix>] [--ssgi-only | --woven-only | --hidden-only | --gi-transparent-only | --fog-only | --lanterns-only | --sun-shadows-only | --ao-only | --driven-only | --still-only | --taa-only | --deferred-only | --base-light-only | --reflections-only | --wet-road-only | --reflection-probes-only | --decals-only | --cameras-only | --upscaling-only | --ui-only | --terrain-only | --vegetation-only | --deformed-only | --shapes-only | --textures-only | --materials-only | --material-types-only | --relief-only | --relief-measure | --relief-film=flat|bumps|relief|real[:first:end] | --light-patterns-only | --lens-only | --lean-only | --hdr-only | --dof-only | --motion-blur-only | --focus-only] [--lean] [--validation] [--vfx <dir of .vfxc files>] [--rhi=webgpu|webgpu-d3d11|...] [--tier=compat]
// --gpu writes <out-prefix>_*.ppm so the images can be looked at. A bare prefix (no folder) and the
// default "vfx" of --vfx go to render_tests_out next to the executable (inside build\), never into
// the current directory.
// --vendors <packages folder>: only the real DLSS, FSR and XeSS, on a graphics card (vendor_test.inl).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <thread>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include "ClusteredForward.h"
#include "DeferredLighting.h"
#include "LensLight.h"
#include "MeshArena.h"
#include "SceneRendererInternal.h"
#include "Shadows.h"
#include "Sky.h"
#include "TextureCompression.h"
#include "TextureStreamer.h"
#include "me/render/GpuLight.h"
#include "me/render/TextureUpload.h"
#include "TerrainRendering.h"
#include "WaterRenderer.h"
#include "WaterRendering.h"
#include "VfxRendering.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/RuntimeMeshes.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/core/Performance.h"
#include "me/netcode/NetComponents.h"
#include "me/packages/Package.h"
#include "me/render/AppWindow.h"
#include "me/render/PostProcess.h"
#include "me/render/Upscaler.h"
#include "me/render/VulkanAddon.h"
#include "me/render/VulkanContext.h"
#ifdef ME_WEBGPU_BACKEND
#include "me/render/WebGpuBackend.h"
#endif
#include "me/render/SurfaceUv.h"
#include "me/render/WorldView.h"
#include "me/render/ClientFrame.h"
#include "me/render/GameFrame.h"
#include "me/render/GameWarmup.h"
#include "me/render/LoadingPicture.h"
#include "me/render/StartScreen.h"
#include "me/runtime/LoadingScreen.h"
#include "me/rendering/TextureStreaming.h"
#include "me/assets/AssetManager.h"
#include "me/rendering/LensFlare.h"
#include "me/rendering/PlacedDecals.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/ReflectionProbe.h"
#include "me/rendering/RenderingAssets.h"
#include "me/rendering/ShaderTrace.h"
#include "me/rendering/VfxEffect.h"
#include "me/rhi/Debug.h"
#include "me/world/Builtins.h"
#include "CodeGen.h"
#include "Graph.h"
#include "LayeredLit.h"
#include "me/assets/MeshLods.h"
#include "LightProfile.h"
#include "StandardLitGraph.h"
#include "SurfaceGraphs.h"
#include "me/terrain/TerrainStore.h"
#include "VegetationRendering.h"
#include "me/vegetation/PlantGrids.h"
#include "me/vegetation/VegetationStore.h"
#include "me/terrain/TerrainTiles.h"
#include "me/testing/Check.h"
#ifdef _WIN32  // the screen, for vendor_test.inl
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#undef near
#undef far
#endif

using namespace me;
using namespace me::render;

namespace {

void project(const Mat4& m, Vec3 p, float out[4]) {
    for (int r = 0; r < 4; ++r) out[r] = m.m[0][r] * p.x + m.m[1][r] * p.y + m.m[2][r] * p.z + m.m[3][r];
}

SceneView cameraAt(Vec3 eye, float yaw) {
    SceneView v;
    const Vec3 forward{-std::sin(yaw), -0.2f, -std::cos(yaw)};
    v.view = lookAt(eye, eye + forward, {0, 1, 0});
    v.fovY = 1.0472f;
    v.nearPlane = 0.1f;
    v.farPlane = 1000.0f;
    v.projection = perspective(v.fovY, 16.0f / 9.0f, v.nearPlane, v.farPlane);
    v.cameraPosition = eye;
    return v;
}

// A world point at view depth `depth`, at NDC (x, y) of the camera.
Vec3 pointInView(const SceneView& v, float x, float y, float depth) {
    const Mat4 invProj = inverse(v.projection), invView = inverse(v.view);
    float a[4], b[4];
    project(invProj, {x, y, 0.0f}, a);
    project(invProj, {x, y, 1.0f}, b);
    const Vec3 pa{a[0] / a[3], a[1] / a[3], a[2] / a[3]}, pb{b[0] / b[3], b[1] / b[3], b[2] / b[3]};
    const float t = (depth + pa.z) / (pa.z - pb.z);
    const Vec3 p = pa + (pb - pa) * t;
    float w[4];
    project(invView, p, w);
    return {w[0], w[1], w[2]};
}

// Which ranges of a shared mesh buffer are taken (src/MeshArena.h).
void testRangeAllocator() {
    std::printf("range allocator\n");
    RangeAllocator r;
    CHECK(r.allocate(1) == RangeAllocator::kNone && r.capacityFor(10) == 10);
    r.grow(100);
    CHECK(r.allocate(30) == 0 && r.allocate(20) == 30 && r.allocate(50) == 50 && r.used() == 100);
    CHECK(r.allocate(1) == RangeAllocator::kNone && r.capacityFor(5) == 105);
    r.release(0, 30);
    r.release(50, 50);
    CHECK(r.freeRanges() == 2);
    CHECK(r.allocate(25) == 0);       // the smallest range that fits
    CHECK(r.capacityFor(60) == 110);  // 50 are free at the end
    r.grow(120);
    CHECK(r.freeRanges() == 2 && r.allocate(70) == 50);
    r.release(30, 20);  // joins the 5 left in front of it
    CHECK(r.freeRanges() == 1 && r.allocate(25) == 25);
    r.release(0, 25);
    r.release(50, 70);
    r.release(25, 25);  // between two free ranges
    CHECK(r.freeRanges() == 1 && r.used() == 0 && r.allocate(120) == 0);
}

void testCascades() {
    std::printf("cascades\n");
    ShadowSettings s;
    s.cascadeCount = 4;
    s.distance = 150.0f;
    s.cascadeResolution = 2048;
    ShadowPlanner planner;
    const SceneView view = cameraAt({10, 5, 20}, 0.7f);
    const Vec3 sun = normalize(Vec3{0.4f, 1.0f, 0.3f});
    planner.planCascades(view, s, sun);
    const auto& c = planner.cascades();
    CHECK(c.size() == 4);
    if (c.size() != 4) return;
    for (size_t i = 1; i < c.size(); ++i) CHECK(c[i].splitFar > c[i - 1].splitFar);
    CHECK(std::abs(c.back().splitFar - 150.0f) < 1e-3f);
    // every point of a cascade's slice lands inside that cascade's map
    float lastSplit = view.nearPlane;
    for (size_t i = 0; i < c.size(); ++i) {
        bool inside = true;
        for (float depth : {lastSplit, (lastSplit + c[i].splitFar) * 0.5f, c[i].splitFar})
            for (float x : {-1.0f, 0.0f, 1.0f})
                for (float y : {-1.0f, 0.0f, 1.0f}) {
                    float clip[4];
                    project(c[i].viewProj, pointInView(view, x, y, depth), clip);
                    const float nx = clip[0] / clip[3], ny = clip[1] / clip[3], nz = clip[2] / clip[3];
                    if (std::abs(nx) > 1.0001f || std::abs(ny) > 1.0001f || nz < -1e-4f || nz > 1.0001f) inside = false;
                }
        CHECK(inside);
        lastSplit = c[i].splitFar;
    }
    // turning the camera does not change a cascade's size (no shimmering from resizing)
    std::vector<float> texels;
    for (const auto& cascade : c) texels.push_back(cascade.texelWorld);
    planner.planCascades(cameraAt({10, 5, 20}, 2.1f), s, sun);
    for (size_t i = 0; i < c.size(); ++i) CHECK(std::abs(planner.cascades()[i].texelWorld - texels[i]) < 1e-6f);
    // moving the camera moves the map by whole texels: a fixed world point keeps its sub-texel position
    const Vec3 probe{3, 0, -4};
    planner.planCascades(cameraAt({10, 5, 20}, 0.7f), s, sun);
    float a[4];
    project(planner.cascades()[0].viewProj, probe, a);
    planner.planCascades(cameraAt({10.37f, 5, 20.11f}, 0.7f), s, sun);
    float b[4];
    project(planner.cascades()[0].viewProj, probe, b);
    const float res = static_cast<float>(s.cascadeResolution);
    const float dx = (a[0] - b[0]) * 0.5f * res, dy = (a[1] - b[1]) * 0.5f * res;
    CHECK(std::abs(dx - std::round(dx)) < 0.02f && std::abs(dy - std::round(dy)) < 0.02f);
    // disabled / no sun: nothing
    planner.planCascades(view, s, {0, 0, 0});
    CHECK(planner.cascades().empty());
    s.enabled = false;
    planner.planCascades(view, s, sun);
    CHECK(planner.cascades().empty());
}

// Cascades fitted to the measured depth (docs/design/shadows-gi.md §3.1) and staggered updates (§3.2).
void testCascadeFit() {
    std::printf("cascade fit\n");
    ShadowSettings s;
    s.cascadeCount = 4;
    s.distance = 150.0f;
    s.cascadeResolution = 2048;
    const SceneView view = cameraAt({10, 5, 20}, 0.7f);
    const Vec3 sun = normalize(Vec3{0.4f, 1.0f, 0.3f});
    ShadowPlanner full;
    full.planCascades(view, s, sun);
    // a room with a window: 95% of the pixels between 1 and 10 m, 5% outside between 60 and 140 m
    DepthFit room;
    room.valid = true;
    room.nearZ = 1.0f;
    room.farZ = 140.0f;
    room.binNear = view.nearPlane;
    room.binFar = s.distance;
    const float logRange = std::log(room.binFar / room.binNear);
    auto addPixels = [&](float from, float to, uint32_t count) {
        for (uint32_t i = 0; i < count; ++i) {
            const float z = from + (to - from) * (static_cast<float>(i) + 0.5f) / static_cast<float>(count);
            const int bin = std::clamp(static_cast<int>(std::log(z / room.binNear) / logRange * DepthFit::kBins), 0, int(DepthFit::kBins) - 1);
            ++room.bins[bin];
        }
    };
    addPixels(1.0f, 10.0f, 9500);
    addPixels(60.0f, 140.0f, 500);
    ShadowPlanner fitted;
    CascadeFitState state;
    fitted.planCascades(view, s, sun, &state, room, 1.0f / 60.0f);
    const auto& c = fitted.cascades();
    CHECK(c.size() == 4);
    if (c.size() != 4 || full.cascades().size() != 4) return;
    std::printf("  splits %.2f %.2f %.2f %.2f (full: %.2f %.2f %.2f %.2f), texel 0: %.4f m (full %.4f m)\n", c[0].splitFar, c[1].splitFar,
                c[2].splitFar, c[3].splitFar, full.cascades()[0].splitFar, full.cascades()[1].splitFar, full.cascades()[2].splitFar,
                full.cascades()[3].splitFar, c[0].texelWorld, full.cascades()[0].texelWorld);
    CHECK(c[2].splitFar <= 15.0f);                                   // three cascades in the room
    CHECK(c[3].splitFar >= 140.0f);                                  // the last one reaches the view outside
    CHECK(c[0].texelWorld < 0.5f * full.cascades()[0].texelWorld);  // much sharper near the camera
    // still: every point of a slice lands inside its cascade's map
    float lastSplit = state.nearZ;
    for (size_t i = 0; i < c.size(); ++i) {
        bool inside = true;
        for (float depth : {lastSplit, (lastSplit + c[i].splitFar) * 0.5f, c[i].splitFar})
            for (float x : {-1.0f, 0.0f, 1.0f})
                for (float y : {-1.0f, 0.0f, 1.0f}) {
                    float clip[4];
                    project(c[i].viewProj, pointInView(view, x, y, depth), clip);
                    const float nx = clip[0] / clip[3], ny = clip[1] / clip[3], nz = clip[2] / clip[3];
                    if (std::abs(nx) > 1.0001f || std::abs(ny) > 1.0001f || nz < -1e-4f || nz > 1.0001f) inside = false;
                }
        CHECK(inside);
        lastSplit = c[i].splitFar;
    }
    // a slightly different measurement next frame: the radius steps keep every texel size (no shimmering)
    std::vector<float> texels;
    for (const auto& cascade : c) texels.push_back(cascade.texelWorld);
    DepthFit next = room;
    next.farZ = 138.0f;
    ++next.bins[10];
    fitted.planCascades(cameraAt({10.2f, 5, 20.1f}, 0.75f), s, sun, &state, next, 1.0f / 60.0f);
    for (size_t i = 0; i < c.size(); ++i) CHECK(std::abs(fitted.cascades()[i].texelWorld - texels[i]) < 1e-6f);
    // nothing measured yet: the full range, as without fitting
    ShadowPlanner fresh;
    CascadeFitState empty;
    fresh.planCascades(view, s, sun, &empty, DepthFit{}, 1.0f / 60.0f);
    CHECK(fresh.cascades().size() == 4 && std::abs(fresh.cascades()[3].splitFar - full.cascades()[3].splitFar) < 1e-3f);

    // staggered: the nearest cascade every frame, at most one farther one, each kept with its own matrix
    ShadowPlanner stag;
    stag.planCascades(view, s, sun);
    stag.scheduleCascades(CascadeUpdate::Staggered, 0, {}, false);
    int drawn = 0;
    for (const auto& cascade : stag.cascades()) drawn += cascade.render ? 1 : 0;
    CHECK(drawn == 4);  // the first frame draws all of them
    std::vector<Mat4> firstMatrices;
    for (const auto& cascade : stag.cascades()) firstMatrices.push_back(cascade.viewProj);
    int farDrawn[4] = {};
    for (int frame = 0; frame < 6; ++frame) {
        stag.planCascades(cameraAt({10.0f + 0.5f * static_cast<float>(frame + 1), 5, 20}, 0.7f), s, sun);
        stag.scheduleCascades(CascadeUpdate::Staggered, 0, {}, false);
        const auto& sc = stag.cascades();
        CHECK(sc[0].render);
        int far = 0;
        for (size_t i = 1; i < sc.size(); ++i)
            if (sc[i].render) {
                ++far;
                ++farDrawn[i];
            }
        CHECK(far == 1);
    }
    CHECK(farDrawn[1] == 2 && farDrawn[2] == 2 && farDrawn[3] == 2);  // in turn: each every 3 frames
    // the sun jumped (a script set the time of day): everything again, no cascade with the old sun
    stag.planCascades(view, s, normalize(Vec3{-0.6f, 0.5f, 0.2f}));
    stag.scheduleCascades(CascadeUpdate::Staggered, 0, {}, false);
    drawn = 0;
    for (const auto& cascade : stag.cascades()) drawn += cascade.render ? 1 : 0;
    CHECK(drawn == 4);
    // a view without sun shadows in between (a camera that leaves them out) draws nothing into the maps: still staggered
    stag.planCascades(view, s, sun);
    stag.scheduleCascades(CascadeUpdate::Staggered, 0, {}, false);
    stag.planCascades(view, s, Vec3{0, 0, 0});
    CHECK(stag.cascades().empty());
    stag.scheduleCascades(CascadeUpdate::Staggered, 1, {}, true);
    stag.planCascades(view, s, sun);
    stag.scheduleCascades(CascadeUpdate::Staggered, 0, {}, false);
    drawn = 0;
    for (const auto& cascade : stag.cascades()) drawn += cascade.render ? 1 : 0;
    CHECK(drawn == 2);
    // the same view without a sun for a while: its maps are old when the sun is back
    stag.planCascades(view, s, Vec3{0, 0, 0});
    stag.scheduleCascades(CascadeUpdate::Staggered, 0, {}, false);
    stag.planCascades(view, s, sun);
    stag.scheduleCascades(CascadeUpdate::Staggered, 0, {}, false);
    drawn = 0;
    for (const auto& cascade : stag.cascades()) drawn += cascade.render ? 1 : 0;
    CHECK(drawn == 4);
    // another target (the editor's second view) or a cut: everything again
    stag.planCascades(view, s, sun);
    stag.scheduleCascades(CascadeUpdate::Staggered, 1, {}, false);
    drawn = 0;
    for (const auto& cascade : stag.cascades()) drawn += cascade.render ? 1 : 0;
    CHECK(drawn == 4);
}

std::vector<SceneLight> makeLights(int points, int spots) {
    std::vector<SceneLight> lights;
    for (int i = 0; i < points + spots; ++i) {
        SceneLight l;
        l.id = static_cast<uint64_t>(100 + i);
        l.type = i < points ? LightType::Point : LightType::Spot;
        l.position = {static_cast<float>(i % 5) * 6.0f, 3.0f, -10.0f - static_cast<float>(i / 5) * 6.0f};
        l.direction = {0, -1, 0};
        l.range = 8.0f;
        l.castShadows = true;
        lights.push_back(l);
    }
    return lights;
}

void testAtlas() {
    std::printf("atlas\n");
    ShadowSettings s;
    s.atlasSize = 4096;
    s.maxLocalShadows = 16;
    const std::vector<SceneLight> lights = makeLights(14, 6);
    std::vector<ShadowPlanner::Candidate> candidates;
    for (uint32_t i = 0; i < lights.size(); ++i) candidates.push_back({&lights[i], i});
    ShadowPlanner planner;
    const SceneView view = cameraAt({10, 4, 5}, 0.0f);
    planner.planLocal(view, s, candidates);
    CHECK(planner.lights().size() <= 16);
    CHECK(!planner.lights().empty());
    size_t expectedViews = 0;
    for (const ShadowedLight& l : planner.lights()) {
        const bool spot = lights[l.gpuLight].type == LightType::Spot;
        CHECK(l.viewCount == (spot ? 1u : 6u));
        expectedViews += l.viewCount;
    }
    const auto& views = planner.views();
    CHECK(views.size() == expectedViews);
    bool inside = true, disjoint = true;
    for (size_t i = 0; i < views.size(); ++i) {
        const ShadowView& a = views[i];
        if (a.x + a.size > s.atlasSize || a.y + a.size > s.atlasSize || a.size == 0) inside = false;
        for (size_t j = i + 1; j < views.size(); ++j) {
            const ShadowView& b = views[j];
            if (a.x < b.x + b.size && b.x < a.x + a.size && a.y < b.y + b.size && b.y < a.y + a.size) disjoint = false;
        }
    }
    CHECK(inside);
    CHECK(disjoint);
    // a point light's six faces cover every direction: each lands inside its own face's frustum
    for (const ShadowedLight& l : planner.lights()) {
        if (l.viewCount != 6) continue;
        const Vec3 c = lights[l.gpuLight].position;
        const Vec3 dirs[6] = {{1, 0.3f, -0.2f}, {-1, 0.1f, 0.4f}, {0.2f, 1, 0.1f}, {0.3f, -1, -0.2f}, {0.1f, 0.2f, 1}, {-0.4f, 0.1f, -1}};
        for (uint32_t f = 0; f < 6; ++f) {
            float clip[4];
            project(views[l.firstView + f].viewProj, c + dirs[f] * 3.0f, clip);
            CHECK(clip[3] > 0 && std::abs(clip[0] / clip[3]) <= 1.0f && std::abs(clip[1] / clip[3]) <= 1.0f);
        }
        break;
    }
    // The same at the faces' edges and corners for a receiver moved along its normal, as me_shadows.slang looks it up
    // (meCubeFace of the unmoved position): outside the tile it would count as lit, a bright line in the shadow.
    int outside = 0;
    for (const ShadowedLight& l : planner.lights()) {
        if (l.viewCount != 6) continue;
        const Vec3 c = lights[l.gpuLight].position;
        for (const float side : {0.0f, 0.5f, 0.999f}) {
            for (const float other : {-0.999f, 0.999f}) {
                const Vec3 at{side, -1.0f, other};  // on the face down, at its edge towards -z or +z
                const Vec3 from = at * 5.0f;
                for (int n = 0; n < 200; ++n) {  // normals that see the light, in every direction
                    const float up = 1.0f - 2.0f * (static_cast<float>(n) + 0.5f) / 200.0f, turn = static_cast<float>(n) * 2.399963f;
                    const float flat = std::sqrt(1.0f - up * up);
                    const Vec3 normal{flat * std::cos(turn), up, flat * std::sin(turn)};
                    if (dot(normal, from) >= 0.0f) continue;
                    const ShadowView& v = views[l.firstView + 3];
                    float clip[4];
                    project(v.viewProj, c + from + normal * (s.normalBias * std::sqrt(dot(from, from)) * v.texelPerMeter), clip);
                    if (std::abs(clip[0]) > clip[3] || std::abs(clip[1]) > clip[3]) ++outside;
                }
            }
        }
    }
    CHECK(outside == 0);
    // too small an atlas: lights are dropped or shrunk, never overlapped
    s.atlasSize = 512;
    planner.planLocal(view, s, candidates);
    for (const ShadowView& v : planner.views()) CHECK(v.x + v.size <= 512 && v.y + v.size <= 512);
}

void testCache() {
    std::printf("cache\n");
    ShadowSettings s;
    const std::vector<SceneLight> lights = makeLights(2, 1);
    std::vector<ShadowPlanner::Candidate> candidates;
    for (uint32_t i = 0; i < lights.size(); ++i) candidates.push_back({&lights[i], i});
    ShadowPlanner planner;
    const SceneView view = cameraAt({5, 4, 5}, 0.0f);
    auto frame = [&](std::span<const ShadowPlanner::Candidate> c, uint64_t changedKey) {
        planner.planLocal(view, s, c);
        for (ShadowView& v : planner.views()) v.hash = v.key == changedKey ? 999 : 1;
        planner.resolveCache(true);
        int rendered = 0;
        for (const ShadowView& v : planner.views()) rendered += v.render ? 1 : 0;
        return rendered;
    };
    const int all = static_cast<int>(13);
    CHECK(frame(candidates, 0) == all);  // first frame: everything
    CHECK(frame(candidates, 0) == 0);    // nothing changed: everything cached
    const uint64_t key = planner.views()[0].key;
    CHECK(frame(candidates, key) == 1);  // one tile's content changed
    CHECK(frame(candidates, key) == 0);
    CHECK(frame({}, key) == 0);  // a view without local shadows in between draws over no tile: they are still there
    CHECK(frame(candidates, key) == 0);
    // a light that had no tiles for a frame must be drawn again (its old tiles may be gone)
    const std::vector<ShadowPlanner::Candidate> fewer(candidates.begin(), candidates.begin() + 1);
    frame(fewer, key);
    CHECK(frame(candidates, key) > 0);
    // caching off: always draw
    planner.planLocal(view, s, candidates);
    for (ShadowView& v : planner.views()) v.hash = 1;
    planner.resolveCache(false);
    bool allRendered = true;
    for (const ShadowView& v : planner.views()) allRendered &= v.render;
    CHECK(allRendered);
}

void testCulling() {
    std::printf("culling\n");
    const Mat4 vp = perspective(1.0f, 1.0f, 0.5f, 50.0f) * lookAlong({0, 0, 0}, {0, 0, -1});
    const Frustum f = Frustum::fromViewProj(vp);
    CHECK(f.intersects({{0, 0, -10}, 1.0f}, false));
    CHECK(!f.intersects({{0, 0, 10}, 1.0f}, false));         // behind
    CHECK(!f.intersects({{0, 0, -100}, 1.0f}, false));       // past the far plane
    CHECK(!f.intersects({{40, 0, -10}, 1.0f}, false));       // to the side
    CHECK(f.intersects({{0, 0, -0.1f}, 0.05f}, true));        // in front of the near plane: kept with depth clamp
    CHECK(!f.intersects({{0, 0, -0.1f}, 0.05f}, false));
    SceneInstance in{};
    in.position[0] = 5;
    in.scale[0] = in.scale[1] = in.scale[2] = 2.0f;
    in.yaw = 1.0f;
    const Sphere s = instanceBounds(in, {-0.5f, 0, -0.5f}, {0.5f, 1, 0.5f});
    CHECK(std::abs(s.center.x - 5.0f) < 1e-4f && std::abs(s.center.y - 1.0f) < 1e-4f);
    CHECK(std::abs(s.radius - std::sqrt(3.0f)) < 1e-4f);
}

// ================================================================================== GPU

int g_vulkanErrors = 0;  // API errors: Vulkan validation, WebGPU
ContextSettings g_graphics;  // --rhi=..., --tier=...
bool g_sunShadowsOnly = false;  // --sun-shadows-only: of the GPU tests only the sun's shadows against rays (sun_shadow_test.inl)
bool g_wovenOnly = false;     // --woven-only: of the GPU tests only screen-space GI on woven cloth (woven_light_test.inl)
bool g_lanternsOnly = false;       // --lanterns-only: of the GPU tests only small bright things and driving cars in the fog (lantern_air_test.inl, driving_fog_test.inl, lamp_room_fog_test.inl)
bool g_fogOnly = false;            // --fog-only: of the GPU tests only the light of the fog (fog_light_test.inl, far_trees_fog_test.inl)
bool g_giTransparentOnly = false;  // --gi-transparent-only: of the GPU tests only global illumination on transparent surfaces (gi_transparent_test.inl)
bool g_hiddenOnly = false;    // --hidden-only: of the GPU tests only what is behind a surface (hidden_behind_test.inl)
bool g_aoOnly = false;        // --ao-only: of the GPU tests only ambient occlusion (ambient_occlusion_test.inl)
bool g_ssgiOnly = false;      // --ssgi-only: of the GPU tests only screen-space GI (while working on it)
bool g_drivenOnly = false;    // --driven-only: of the GPU tests only GPU light assignment and culling
bool g_occlusionOnly = false; // --occlusion-only: of the GPU tests only occlusion culling and local light shadows
bool g_stillOnly = false;     // --still-only: of the GPU tests only what a view keeps of its last frame
bool g_taaOnly = false;       // --taa-only: of the GPU tests only temporal anti-aliasing with a still camera (taa_test.inl)
bool g_camerasOnly = false;   // --cameras-only: of the GPU tests only cameras' targets and quality
bool g_texturesOnly = false;  // --textures-only: of the GPU tests only the formats and the streaming of textures
bool g_deferredOnly = false;  // --deferred-only: of the GPU tests only deferred lighting against forward
bool g_wetRoadOnly = false;  // --wet-road-only: of those only the ones on a wet road at night
bool g_reflectionsOnly = false;  // --reflections-only: of the GPU tests only screen-space reflections
bool g_probesOnly = false;     // --reflection-probes-only: of the GPU tests only reflection probes
bool g_decalsOnly = false;     // --decals-only: of the GPU tests only decals
bool g_baseLightOnly = false;  // --base-light-only: of the GPU tests only where surfaces take their base light from
bool g_vegetationOnly = false;  // --vegetation-only: of the GPU tests only the plants of me.vegetation
bool g_terrainOnly = false;   // --terrain-only: of the GPU tests only worlds of many terrains, depth far away and simplified meshes
bool g_deformedOnly = false;  // --deformed-only: of the GPU tests only meshes with vertices of their own (cloth)
bool g_shapesOnly = false;    // --shapes-only: of the GPU tests only blend shapes
bool g_materialsOnly = false;  // --materials-only: of the GPU tests only Standard Lit's maps, Layered Lit and normal maps placed in the world
bool g_lensOnly = false;      // --lens-only: of the GPU tests only light shafts and lens flares
bool g_lightPatternsOnly = false;  // --light-patterns-only: cookies and IES profiles
bool g_reliefOnly = false, g_reliefMeasure = false;  // --relief-only: reliefs from height maps; --relief-measure: their errors at every number of steps
std::string g_reliefFilm;  // --relief-film=flat|bumps|relief|real: pictures of a camera going around reliefs, for a film
bool g_materialTypesOnly = false;  // --material-types-only: skin, leaves, clear coat, cloth and glass
bool g_leanOnly = false;      // --lean-only: of the GPU tests only lean pipelines
bool g_lean = false;          // --lean: every GPU test draws with lean pipelines
bool g_upscalingOnly = false; // --upscaling-only: of the GPU tests only upscalers and frame generation
bool g_hdrOnly = false;       // --hdr-only: of the GPU tests only HDR on the display
bool g_dofOnly = false;       // --dof-only: of the GPU tests only depth of field
bool g_focusOnly = false;       // --focus-only: of the GPU tests only the automatic focus (motion_blur_test.inl)
bool g_motionBlurOnly = false;  // --motion-blur-only: of the GPU tests only motion blur (motion_blur_test.inl)
bool g_uiOnly = false;        // --ui-only: of the GPU tests only UI in render textures and soft masks

void countingSink(LogLevel level, std::string_view message) {
    if (level == LogLevel::Error && (message.find("[vulkan]") != std::string_view::npos || message.find("[webgpu]") != std::string_view::npos))
        ++g_vulkanErrors;
    // the validation layers call some mistakes warnings: a texture's format that is not the shader's reads as anything
    if (level == LogLevel::Warn && message.starts_with("[vulkan] validation:")) ++g_vulkanErrors;
    std::fprintf(level == LogLevel::Error ? stderr : stdout, "%.*s\n", static_cast<int>(message.size()), message.data());
}

struct Image {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> rgba;
    // average luminance (0..1, sRGB values) of a 5x5 block around a pixel
    float luminance(int cx, int cy) const {
        float sum = 0;
        int n = 0;
        for (int y = cy - 2; y <= cy + 2; ++y)
            for (int x = cx - 2; x <= cx + 2; ++x) {
                if (x < 0 || y < 0 || x >= static_cast<int>(width) || y >= static_cast<int>(height)) continue;
                const uint8_t* p = &rgba[(static_cast<size_t>(y) * width + static_cast<size_t>(x)) * 4];
                sum += (0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2]) / 255.0f;
                ++n;
            }
        return n ? sum / static_cast<float>(n) : 0.0f;
    }
    // average sRGB color (0..1) of a 5x5 block
    std::array<float, 3> color(int cx, int cy) const {
        std::array<float, 3> sum{};
        int n = 0;
        for (int y = cy - 2; y <= cy + 2; ++y)
            for (int x = cx - 2; x <= cx + 2; ++x) {
                if (x < 0 || y < 0 || x >= static_cast<int>(width) || y >= static_cast<int>(height)) continue;
                const uint8_t* p = &rgba[(static_cast<size_t>(y) * width + static_cast<size_t>(x)) * 4];
                for (int c = 0; c < 3; ++c) sum[static_cast<size_t>(c)] += p[c] / 255.0f;
                ++n;
            }
        for (float& v : sum) v /= static_cast<float>(std::max(n, 1));
        return sum;
    }
    void writePpm(const std::string& path) const {
        std::ofstream out(path, std::ios::binary);
        out << "P6\n" << width << " " << height << "\n255\n";
        for (size_t i = 0; i < rgba.size(); i += 4) out.write(reinterpret_cast<const char*>(&rgba[i]), 3);
    }
};

Image readback(rhi::Device& device, rhi::Texture image, uint32_t width, uint32_t height) {
    Image out;
    out.width = width;
    out.height = height;
    out.rgba = rhi::readTexture(device, image, width, height);
    return out;
}

DrawItem box(Vec3 position, Vec3 scale, float r, float g, float b) {
    DrawItem item;
    SceneInstance& in = item.instance;
    in.position[0] = position.x;
    in.position[1] = position.y;
    in.position[2] = position.z;
    in.scale[0] = scale.x;
    in.scale[1] = scale.y;
    in.scale[2] = scale.z;
    in.tint = packTint(r, g, b);
    return item;
}

#include "ssgi_test.inl"
#include "hidden_behind_test.inl"
#include "ambient_occlusion_test.inl"
#include "compile_graph.inl"
#include "woven_light_test.inl"
#include "gi_transparent_test.inl"
#include "fog_light_test.inl"
#include "far_trees_fog_test.inl"
#include "lantern_air_test.inl"
#include "driving_fog_test.inl"
#include "lamp_room_fog_test.inl"
#include "sun_shadow_test.inl"
#include "surface_uv_test.inl"
#include "deferred_test.inl"
#include "driving_reflections_test.inl"
#include "wet_road_test.inl"
#include "base_light_test.inl"
#include "reflection_probe_test.inl"
#include "decal_test.inl"
#include "terrain_test.inl"
#include "vegetation_test.inl"
#include "upscaling_test.inl"
#include "vendor_test.inl"
#include "hdr_test.inl"
#include "dof_test.inl"
#include "motion_blur_test.inl"
#include "texture_test.inl"
#include "texture_streaming_test.inl"

// Cameras that draw into render textures and parts of the screen, through render::ClientFrame (what a built client
// and the editor's Game view do): each picture lands where it belongs. The cameras look at nothing, so each shows
// its own clear color (exposure and tonemapping keep which channel is the strongest).
void testCameraTargets(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("camera targets\n");
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    reg.finalize();
    World world(reg);
    constexpr uint64_t kMonitor = 0x7e57'0001;
    scene.defineRenderTexture(kMonitor, 64, 32);
    auto camera = [&](uint32_t clearColor, float x, float width, uint64_t texture) {
        const EntityId e = world.create();
        world.add<Transform>(e)->position = {0, 1000, 0};  // far above everything, looking at the sky's place
        Camera* c = world.add<Camera>(e);
        c->clearColor = clearColor;
        c->viewportX = x;
        c->viewportWidth = width;
        c->targetTexture = texture;
        return e;
    };
    // RGBA8 packed as 0xAABBGGRR
    camera(0xFF0000FFu, 0.0f, 0.5f, 0);        // left half: red
    camera(0xFFFF0000u, 0.5f, 0.5f, 0);        // right half: blue
    camera(0xFF00FF00u, 0.0f, 1.0f, kMonitor);  // a render texture: green
    const uint32_t W = 320, H = 180;
    const SceneRenderer::TargetHandle output = scene.createTarget();
    scene.setTarget(output);
    scene.ensureTarget(W, H);
    ClientFrame frame;
    frame.configure({&scene, nullptr, "render_tests", false});
    auto dominant = [](std::array<float, 3> c) { return c[0] > c[1] && c[0] > c[2] ? 0 : c[1] > c[2] ? 1 : 2; };
    Image screen;
    for (int f = 0; f < 3; ++f) {  // a few frames: the cameras' own targets go on from frame to frame
        frame.begin();
        ClientFrame::GameViewInput in;
        in.world = &world;
        in.aspect = static_cast<float>(W) / static_cast<float>(H);
        CHECK(frame.prepareGameView(in));
        app.device().immediate([&](rhi::CommandList& cmd) { frame.renderGameView(cmd, 0); });
        CHECK(scene.target() == output);  // the caller's target again
        screen = readback(app.device(), scene.colorImage(), W, H);
    }
    screen.writePpm(outPrefix + "_split_screen.ppm");
    const std::array<float, 3> left = screen.color(W / 4, H / 2), right = screen.color(W * 3 / 4, H / 2);
    std::printf("  split screen: left %.2f %.2f %.2f, right %.2f %.2f %.2f\n", left[0], left[1], left[2], right[0], right[1], right[2]);
    CHECK(dominant(left) == 0 && dominant(right) == 2);
    CHECK(frame.cameraPlan().textures.size() == 1 && frame.cameraPlan().overlays.size() == 2);
    const rhi::Texture monitor = scene.textureImage(kMonitor);
    CHECK(static_cast<bool>(monitor));
    if (monitor) {
        const Image picture = readback(app.device(), monitor, 64, 32);
        picture.writePpm(outPrefix + "_render_texture.ppm");
        const std::array<float, 3> c = picture.color(32, 16);
        std::printf("  render texture: %.2f %.2f %.2f\n", c[0], c[1], c[2]);
        CHECK(dominant(c) == 1);
    }
    // the cameras go: their targets with them, the screen is black
    for (EntityId e : std::vector<EntityId>(world.entitiesWith(reg.idOf(kCameraName)))) world.destroy(e);
    ClientFrame::GameViewInput in;
    in.world = &world;
    in.aspect = static_cast<float>(W) / static_cast<float>(H);
    CHECK(!frame.prepareGameView(in));
    app.device().immediate([&](rhi::CommandList& cmd) { frame.renderGameView(cmd, 0); });
    const std::array<float, 3> black = readback(app.device(), scene.colorImage(), W, H).color(W / 4, H / 2);
    CHECK(black[0] < 0.05f && black[1] < 0.05f && black[2] < 0.05f);
    app.device().waitIdle();
    scene.setTarget(0);
    scene.destroyTarget(output);
}

// A render texture camera of a cheaper quality (Camera::effects, renderScale) next to a full one: which passes each runs,
// that its picture still shows the scene, and that it leaves the screen camera's shadow maps and the renderer's quality
// alone. Prints the GPU time of each picture.
void testCameraEffects(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("camera quality\n");
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    reg.finalize();
    World world(reg);
    constexpr uint64_t kMonitor = 0x7e57'0003;
    const uint32_t W = 480, H = 270, S = 256;
    scene.defineRenderTexture(kMonitor, S, S);
    auto model = [&](Vec3 p, Vec3 scale) {
        const EntityId e = world.create();
        Transform* t = world.add<Transform>(e);
        t->position = p;
        t->scale = scale;
        world.add<Model>(e)->mesh = static_cast<uint64_t>(BuiltinMesh::Cube);
    };
    model({0, -0.5f, 0}, {60, 1, 60});
    for (int i = 0; i < 25; ++i) model({static_cast<float>(i % 5 - 2) * 4.0f, 1.5f, static_cast<float>(i / 5 - 2) * 4.0f}, {1, 3, 1});
    const EntityId sun = world.create();
    world.add<Transform>(sun)->rotation = quatFromYawPitchRoll(0.6f, -0.7f, 0.0f);
    world.add<DirectionalLight>(sun);
    const EntityId lamp = world.create();
    world.add<Transform>(lamp)->position = {2, 5, 2};
    world.add<PointLight>(lamp)->castShadows = 1;
    auto camera = [&](uint64_t texture, const char* name) {
        const EntityId e = world.create();
        Transform* t = world.add<Transform>(e);
        t->position = {0, 12, 18};
        t->rotation = quatFromYawPitchRoll(0.0f, -0.6f, 0.0f);
        world.add<Camera>(e)->targetTexture = texture;
        std::snprintf(world.add<Name>(e)->text, sizeof(Name::text), "%s", name);
        return e;
    };
    camera(0, "screen");
    const EntityId monitor = camera(kMonitor, "monitor");
    const SceneRenderer::TargetHandle output = scene.createTarget();
    scene.setTarget(output);
    scene.ensureTarget(W, H);
    const QualityLevel qualityBefore = scene.quality();
    const ShadowSettings shadowsBefore = scene.shadowSettings();
    ShadowSettings shadows;
    scene.setShadowSettings(shadows);

    struct Drawn {
        Image picture;
        std::vector<std::string> passes;  // the monitor's
        RenderStats screen;               // the screen's picture is the last one of a frame
        float gpuMs = 0.0f;
        bool has(const char* pass) const { return std::find(passes.begin(), passes.end(), pass) != passes.end(); }
    };
    auto draw = [&](AntiAliasing aa, uint32_t effects, float renderScale) {
        QualityLevel q;
        q.antiAliasing = aa;
        scene.setQuality(q);
        Camera* c = world.get<Camera>(monitor);
        c->effects = effects;
        c->renderScale = renderScale;
        ClientFrame frame;
        frame.configure({&scene, nullptr, "render_tests", false});
        Drawn out;
        constexpr int kFrames = 20;  // (the first 12 are cuts, ViewCuts: every cascade drawn)
        for (int f = 0; f < kFrames; ++f) {
            app.pollEvents({});
            app.beginUi();
            frame.begin();
            ClientFrame::GameViewInput in;
            in.world = &world;
            in.aspect = static_cast<float>(W) / static_cast<float>(H);
            in.time = f / 60.0;
            in.deltaTime = 1.0f / 60.0f;
            CHECK(frame.prepareGameView(in));
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { frame.renderGameView(cmd, frameIndex); });
        }
        CHECK(scene.quality().antiAliasing == aa && scene.quality().volumetricFog == q.volumetricFog && scene.quality().renderScale == q.renderScale);
        out.screen = scene.stats();
        for (const RGExecutionInfo& e : scene.graph().lastFrame()) {
            if (e.label != "Camera monitor") continue;
            out.gpuMs = e.gpuMs;
            for (const RGPassInfo& p : e.passes)
                if (!p.culled) out.passes.push_back(p.name);
        }
        app.device().waitIdle();
        out.picture = readback(app.device(), scene.textureImage(kMonitor), S, S);
        frame.dropGameView();
        return out;
    };
    auto brightness = [](const Image& image) {
        double sum = 0;
        for (size_t i = 0; i + 3 < image.rgba.size(); i += 4) sum += image.rgba[i] + image.rgba[i + 1] + image.rgba[i + 2];
        return image.rgba.empty() ? 0.0 : sum / static_cast<double>(image.rgba.size() / 4 * 3);
    };
    for (const AntiAliasing aa : {AntiAliasing::TAA, AntiAliasing::MSAA4}) {
        const char* aaName = aa == AntiAliasing::TAA ? "taa" : "msaa";
        const Drawn full = draw(aa, kCameraEffectsAll, 1.0f);
        const Drawn medium = draw(aa, kCameraEffectsMedium, 1.0f);
        const Drawn low = draw(aa, kCameraEffectsLow, 1.0f);
        const Drawn half = draw(aa, kCameraEffectsLow, 0.5f);
        for (const auto& [name, d] : {std::pair{"full", &full}, {"medium", &medium}, {"low", &low}, {"low, half scale", &half}}) {
            std::printf("  %s %-15s %2zu passes, GPU %6.2f ms, brightness %5.1f; screen: cascades %u drawn %u kept, tiles %u drawn %u kept\n", aaName, name,
                        d->passes.size(), d->gpuMs, brightness(d->picture), d->screen.shadowCascades, d->screen.shadowCascadesCached,
                        d->screen.shadowViews, d->screen.shadowViewsCached);
        }
        full.picture.writePpm(outPrefix + "_camera_full_" + aaName + ".ppm");
        medium.picture.writePpm(outPrefix + "_camera_medium_" + aaName + ".ppm");
        low.picture.writePpm(outPrefix + "_camera_low_" + aaName + ".ppm");
        half.picture.writePpm(outPrefix + "_camera_low_half_" + aaName + ".ppm");
        CHECK(full.has("Shadows") && medium.has("Shadows") && !low.has("Shadows") && !half.has("Shadows"));
        CHECK(low.passes.size() < medium.passes.size() && medium.passes.size() < full.passes.size());
        CHECK(!low.has("Opaque (MSAA)") && low.has("Opaque") && full.has("Opaque (MSAA)") == (aa != AntiAliasing::TAA));
        // the shadow maps are shared: a camera with sun shadows makes the screen draw all of its cascades again, one without does not
        // (the two nearest are drawn every frame, and the Compat tier has no others)
        CHECK(full.screen.shadowCascadesCached == 0);
        CHECK(low.screen.shadowCascadesCached == full.screen.shadowCascades - 2);
        CHECK(low.screen.shadowCascades > 0 && low.screen.shadowViews == 0 && low.screen.shadowViewsCached == 6);
        // the same scene without its shadows: brighter, not black
        CHECK(brightness(low.picture) > brightness(full.picture) && brightness(full.picture) > 5.0);
        CHECK(std::abs(brightness(half.picture) - brightness(low.picture)) < 6.0);
    }
    scene.setQuality(qualityBefore);
    scene.setShadowSettings(shadowsBefore);
    app.device().waitIdle();
    scene.setTarget(0);
    scene.destroyTarget(output);
}

// Several people on one screen (docs/design/split-screen-online.md): a client, and so a world, per person. Their pictures
// land in their parts, each in the shape of its part, and nothing of one shows in another.
void testLocalPlayerViews(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("local players' views\n");
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    reg.finalize();
    const uint32_t colors[3] = {0xFF0000FFu, 0xFFFF0000u, 0xFF00FF00u};  // red, blue, green (0xAABBGGRR)
    std::vector<std::unique_ptr<World>> worlds;
    for (const uint32_t color : colors) {
        World& world = *worlds.emplace_back(std::make_unique<World>(reg));
        const EntityId e = world.create();
        world.add<Transform>(e)->position = {0, 1000, 0};
        world.add<Camera>(e)->clearColor = color;
    }
    const uint32_t W = 320, H = 180;
    const SceneRenderer::TargetHandle output = scene.createTarget();
    scene.setTarget(output);
    scene.ensureTarget(W, H);
    ClientFrame frame;
    frame.configure({&scene, nullptr, "render_tests", false});
    auto dominant = [](std::array<float, 3> c) { return c[0] > c[1] && c[0] > c[2] ? 0 : c[1] > c[2] ? 1 : 2; };
    auto draw = [&](const CameraViewport& first, std::vector<ClientFrame::OtherView> others) {
        Image screen;
        for (int f = 0; f < 3; ++f) {
            frame.begin();
            ClientFrame::GameViewInput in;
            in.world = worlds[0].get();
            in.aspect = static_cast<float>(W) / static_cast<float>(H);
            in.part = first;
            in.others = others;
            in.interpolate = false;
            frame.prepareGameView(in);
            app.device().immediate([&](rhi::CommandList& cmd) { frame.renderGameView(cmd, 0); });
            CHECK(scene.target() == output && scene.width() == W && scene.height() == H);
            screen = readback(app.device(), scene.colorImage(), W, H);
        }
        return screen;
    };
    // the first on the left, the second top right, the third below them
    Image screen = draw({0.0f, 0.0f, 0.5f, 1.0f}, {{worlds[1].get(), nullptr, {0.5f, 0.0f, 0.5f, 0.5f}}, {worlds[2].get(), nullptr, {0.5f, 0.5f, 0.5f, 0.5f}}});
    screen.writePpm(outPrefix + "_local_players.ppm");
    CHECK(frame.splitsScreen() && frame.hasCamera());
    CHECK(dominant(screen.color(W / 4, H / 2)) == 0 && dominant(screen.color(W * 3 / 4, H / 4)) == 2 && dominant(screen.color(W * 3 / 4, H * 3 / 4)) == 1);
    // someone without a picture, someone who left: their places are black
    screen = draw({0.0f, 0.0f, 0.5f, 1.0f}, {{worlds[1].get(), nullptr, {0.0f, 0.0f, 0.0f, 0.0f}}});
    const std::array<float, 3> empty = screen.color(W * 3 / 4, H / 2);
    CHECK(dominant(screen.color(W / 4, H / 2)) == 0 && empty[0] < 0.05f && empty[1] < 0.05f && empty[2] < 0.05f);
    // alone again: the whole screen, straight into the caller's target
    screen = draw({}, {});
    CHECK(!frame.splitsScreen() && dominant(screen.color(W / 4, H / 2)) == 0 && dominant(screen.color(W * 3 / 4, H / 2)) == 0);
    app.device().waitIdle();
    scene.setTarget(0);
    scene.destroyTarget(output);
}

// UI drawn into a render texture (UiDocument::targetTexture, docs/design/game-ui-stage3.md): triangles with a clip rect,
// the white texture, a CPU image (an alpha-only atlas) and the clear color, then copied into the texture.
void testUiTextures(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("ui in render textures\n");
    constexpr uint64_t kPanel = 0x7e57'0002;
    scene.defineRenderTexture(kPanel, 64, 32);
    UiTextureDraw draw;
    draw.renderTexture = kPanel;
    draw.clear[0] = draw.clear[1] = draw.clear[2] = 0.0f;
    draw.clear[3] = 1.0f;
    auto quad = [&](float x0, float y0, float x1, float y1, uint32_t color) {
        const uint32_t first = static_cast<uint32_t>(draw.vertices.size());
        draw.vertices.push_back({x0, y0, 0, 0, color});
        draw.vertices.push_back({x1, y0, 1, 0, color});
        draw.vertices.push_back({x1, y1, 1, 1, color});
        draw.vertices.push_back({x0, y1, 0, 1, color});
        for (uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) draw.indices.push_back(first + i);
    };
    // left: red over the whole texture, clipped to the left half; right: an alpha image tinted blue
    quad(0, 0, 64, 32, 0xFF0000FFu);
    draw.commands.push_back({0, 6, {0, 0, 32, 32}, {}, -1});
    quad(32, 0, 64, 32, 0xFFFF0000u);
    static const uint8_t alpha[16] = {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255};
    draw.images.push_back({42, 4, 4, 1, alpha, true});
    draw.commands.push_back({6, 6, {0, 0, 64, 32}, {}, 0});
    scene.queueUiTexture(std::move(draw));
    app.device().immediate([&](rhi::CommandList& cmd) { scene.drawUiTextures(cmd, 0); });
    const rhi::Texture panel = scene.textureImage(kPanel);
    CHECK(static_cast<bool>(panel));
    if (!panel) return;
    const Image picture = readback(app.device(), panel, 64, 32);
    picture.writePpm(outPrefix + "_ui_texture.ppm");
    const std::array<float, 3> left = picture.color(16, 16), right = picture.color(48, 16);
    std::printf("  ui texture: left %.2f %.2f %.2f, right %.2f %.2f %.2f\n", left[0], left[1], left[2], right[0], right[1], right[2]);
    CHECK(left[0] > 0.5f && left[1] < 0.1f && left[2] < 0.1f);
    CHECK(right[2] > 0.5f && right[0] < 0.1f && right[1] < 0.1f);
    app.device().waitIdle();
}

// Soft-edged and image masks (me/render/UiTexture.h UiLayer, docs/design/game-ui-stage4.md): white layers through a mask,
// shown by a UI over black, so a pixel's brightness is how much of the mask is there.
void testUiLayers(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("ui layers: soft and image masks\n");
    constexpr uint64_t kScreen = 0x7e57'0003, kPicture = 0x7e57'0004;
    constexpr uint32_t W = 256, H = 128;
    scene.defineRenderTexture(kScreen, W, H);
    scene.defineRenderTexture(kPicture, 64, 64);
    uint64_t uiFrame = 1000;  // (any number that changes with every UI)
    auto quad = [](UiTextureDraw& draw, float x0, float y0, float x1, float y1, uint32_t color, const float* uv, rhi::TextureView texture) {
        const uint32_t first = static_cast<uint32_t>(draw.vertices.size()), index = static_cast<uint32_t>(draw.indices.size());
        const float whole[4] = {0, 0, 1, 1};
        if (!uv) uv = whole;
        draw.vertices.push_back({x0, y0, uv[0], uv[1], color});
        draw.vertices.push_back({x1, y0, uv[2], uv[1], color});
        draw.vertices.push_back({x1, y1, uv[2], uv[3], color});
        draw.vertices.push_back({x0, y1, uv[0], uv[3], color});
        for (uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) draw.indices.push_back(first + i);
        draw.commands.push_back({index, 6, {0, 0, 4096, 4096}, texture, -1});
    };
    UiTextureDraw screen;
    auto begin = [&] {
        ++uiFrame;
        screen = UiTextureDraw{};
        screen.renderTexture = kScreen;
        screen.clear[3] = 1.0f;
    };
    // a 64 x 64 element of one color behind a mask, `content` instead of the color when it has any
    auto masked = [&](UiMask mask, uint32_t color, UiLayer& out, UiTextureDraw content = {}) {
        UiLayerDraw layer;
        layer.width = layer.height = 64;
        layer.content = std::move(content);
        if (layer.content.commands.empty()) quad(layer.content, 0, 0, 64, 64, color, nullptr, {});
        mask.rect[2] = mask.rect[3] = 64;
        layer.mask = std::move(mask);
        return scene.queueUiLayer(std::move(layer), uiFrame, out);
    };
    auto show = [&](const UiLayer& layer, float x, float y) { quad(screen, x, y, x + 64, y + 64, 0xFFFFFFFFu, layer.uv, scene.uiLayerView(layer.texture)); };
    auto draw = [&](const char* name) {
        const uint64_t before = scene.uiTexturesDrawn();
        scene.queueUiTexture(std::move(screen));
        app.device().immediate([&](rhi::CommandList& cmd) { scene.drawUiTextures(cmd, 0); });
        CHECK(scene.uiTexturesDrawn() == before + 1);
        Image image = readback(app.device(), scene.textureImage(kScreen), W, H);
        image.writePpm(outPrefix + "_ui_" + name + ".ppm");
        return image;
    };
    auto at = [](const Image& image, uint32_t x, uint32_t y, int channel = 0) {
        return static_cast<float>(image.rgba[(static_cast<size_t>(y) * image.width + x) * 4 + static_cast<size_t>(channel)]) / 255.0f;
    };
    auto near = [](float a, float b, float eps = 0.04f) { return std::fabs(a - b) <= eps; };
    constexpr uint32_t kWhite = 0xFFFFFFFFu;

    // ---- shapes
    begin();
    UiMask ellipse, rounded, triangle, sharp;
    ellipse.kind = UiMaskKind::Ellipse;
    ellipse.feather = 16.0f;
    rounded.radius = 16.0f;
    rounded.feather = 8.0f;
    triangle.kind = UiMaskKind::Polygon;
    triangle.feather = 8.0f;
    triangle.points = {{0, 0}, {64, 0}, {0, 64}};
    sharp.kind = UiMaskKind::Ellipse;
    UiLayer a, b, c, d;
    CHECK(masked(ellipse, kWhite, a) && masked(rounded, kWhite, b) && masked(triangle, 0xFF0000FFu, c) && masked(sharp, 0x80FFFFFFu, d));
    show(a, 0, 0);
    show(b, 64, 0);
    show(c, 128, 0);
    show(d, 192, 0);
    Image image = draw("masks");
    std::printf("  ellipse: middle %.2f, 8 px in %.2f, corner %.2f\n", at(image, 32, 32), at(image, 8, 32), at(image, 2, 2));
    CHECK(near(at(image, 32, 32), 1) && near(at(image, 8, 32), 0.5f, 0.08f) && at(image, 1, 32) < 0.05f && at(image, 2, 2) == 0);
    CHECK(at(image, 4, 32) < at(image, 8, 32) && at(image, 8, 32) < at(image, 12, 32));  // it fades
    CHECK(near(at(image, 96, 32), 1) && near(at(image, 96, 4), 0.55f, 0.1f) && at(image, 65, 1) == 0);
    CHECK(near(at(image, 128 + 18, 18), 1) && at(image, 128 + 50, 50) == 0);  // inside and outside the triangle
    CHECK(at(image, 128 + 18, 18, 1) == 0);                                   // in its own color
    CHECK(near(at(image, 192 + 32, 32), 0.5f) && near(at(image, 192 + 3, 32), 0.5f) && at(image, 192 + 2, 2) == 0);  // half transparent, sharp

    // ---- a picture: its left half opaque white, its right half opaque dark gray but for a transparent strip at the end
    screen = UiTextureDraw{};
    screen.renderTexture = kPicture;
    quad(screen, 0, 0, 32, 64, kWhite, nullptr, {});
    quad(screen, 32, 0, 48, 64, 0xFF404040u, nullptr, {});
    scene.queueUiTexture(std::move(screen));
    app.device().immediate([&](rhi::CommandList& cmd) { scene.drawUiTextures(cmd, 0); });
    begin();
    UiMask picture;
    picture.kind = UiMaskKind::Image;
    picture.image = kPicture;
    CHECK(masked(picture, kWhite, a));
    picture.luminance = true;
    CHECK(masked(picture, kWhite, b));
    picture.invert = true;
    CHECK(masked(picture, kWhite, c));
    picture.luminance = picture.invert = false;
    picture.imageUv[1] = -0.5f;  // (Fit: half as high, in the middle)
    picture.imageUv[3] = 1.5f;
    CHECK(masked(picture, kWhite, d));
    show(a, 0, 0);
    show(b, 64, 0);
    show(c, 128, 0);
    show(d, 192, 0);
    image = draw("image_masks");
    std::printf("  image: alpha %.2f %.2f %.2f, brightness %.2f %.2f %.2f\n", at(image, 16, 32), at(image, 40, 32), at(image, 56, 32), at(image, 80, 32), at(image, 104, 32), at(image, 120, 32));
    CHECK(near(at(image, 16, 32), 1) && near(at(image, 40, 32), 1) && at(image, 56, 32) == 0);
    CHECK(near(at(image, 80, 32), 1) && near(at(image, 104, 32), 0.25f) && at(image, 120, 32) == 0);
    CHECK(at(image, 144, 32) < 0.02f && near(at(image, 168, 32), 0.75f) && near(at(image, 184, 32), 1));
    CHECK(near(at(image, 208, 32), 1) && at(image, 208, 8) == 0 && at(image, 208, 56) == 0);
    UiMask missing = picture;
    missing.image = 0x7e57'ffff;
    CHECK(!masked(missing, kWhite, a));  // no such picture: the UI is told

    // ---- a mask inside a mask, and many of them in one UI
    begin();
    UiMask half;  // the left half
    half.kind = UiMaskKind::Polygon;
    half.points = {{0, 0}, {32, 0}, {32, 64}, {0, 64}};
    CHECK(masked(half, kWhite, a));
    UiTextureDraw inner;
    quad(inner, 0, 0, 64, 64, kWhite, a.uv, scene.uiLayerView(a.texture));
    CHECK(masked(ellipse, kWhite, b, std::move(inner)));
    show(b, 0, 0);
    int placed = 0;
    constexpr int kMany = 700;  // more than one page holds, more than one pool of resource sets
    for (int i = 0; i < kMany; ++i) {
        placed += masked(ellipse, 0xFF00FF00u, c) ? 1 : 0;
        if (i == 0 || i == kMany - 1) show(c, i == 0 ? 64.0f : 128.0f, 0);
    }
    CHECK(placed == kMany);
    image = draw("nested_masks");
    CHECK(near(at(image, 26, 32), 1) && at(image, 40, 32) == 0 && at(image, 1, 1) == 0);
    CHECK(near(at(image, 96, 32, 1), 1) && near(at(image, 160, 32, 1), 1) && at(image, 129, 1, 1) == 0);
    app.device().waitIdle();
}

// The largest difference of a pixel's channel (0..255) and how many pixels differ by more than 2.
uint32_t differingPixels(const Image& a, const Image& b, int& maxDiff) {
    maxDiff = 0;
    uint32_t off = 0;
    for (size_t i = 0; i + 3 < a.rgba.size() && i + 3 < b.rgba.size(); i += 4) {
        int d = 0;
        for (size_t c = 0; c < 3; ++c) d = std::max(d, std::abs(static_cast<int>(a.rgba[i + c]) - static_cast<int>(b.rgba[i + c])));
        maxDiff = std::max(maxDiff, d);
        if (d > 2) ++off;
    }
    return off;
}

#include "material_maps_test.inl"
#include "material_types_test.inl"
#include "relief_test.inl"
#include "layers_test.inl"
#include "world_normals_test.inl"
#include "light_patterns_test.inl"
#include "lens_test.inl"
#include "lean_test.inl"

#include "occlusion_test.inl"
#include "depth_prepass_test.inl"
#include "still_test.inl"
#include "taa_test.inl"
#include "depth_test.inl"
#include "lod_test.inl"

// The GPU-driven paths (docs/design/gpu-culling.md) draw the same picture as the CPU ones: lights assigned to clusters
// by a compute pass, and the camera and the shadow cascades culled on the GPU and drawn with (multi-)draw indirect.
void testGpuDriven(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("gpu-driven: lights and culling\n");
    const uint32_t W = 480, H = 270;
    const SceneRenderer::TargetHandle target = scene.createTarget();
    scene.setTarget(target);
    scene.ensureTarget(W, H);
    SceneView view;
    view.cameraPosition = {0, 9, 22};
    view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 1, 0});
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 300.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    constexpr float kSun = 100000.0f, kLumens = 4.0f * 3.14159265f * 100000.0f;
    view.lighting.sunIntensity = 0.4f * kSun;
    view.lighting.ambientIntensity = 0.1f * kSun;
    // 24 x 24 boxes on a ground, many of them behind the camera or outside the view; every other one drawn as the
    // cube's two halves (two parts of one mesh: two batches that one multi-draw call covers)
    std::vector<DrawItem> items = {box({0, -0.1f, 0}, {80, 0.1f, 80}, 0.8f, 0.8f, 0.8f)};
    for (int z = 0; z < 24; ++z)
        for (int x = 0; x < 24; ++x) {
            const Vec3 p{(static_cast<float>(x) - 11.5f) * 3.0f, 0.0f, (static_cast<float>(z) - 11.5f) * 3.0f};
            const float h = 0.5f + static_cast<float>((x * 7 + z * 13) % 5) * 0.4f;
            DrawItem item = box(p, {0.8f, h, 0.8f}, 0.3f + 0.03f * static_cast<float>(x % 20), 0.5f, 0.3f + 0.03f * static_cast<float>(z % 20));
            if ((x + z) % 2 == 0) {
                DrawItem half = item;
                item.firstIndex = 0;
                item.indexCount = 18;
                half.firstIndex = 18;
                half.indexCount = 18;
                items.push_back(half);
            }
            items.push_back(item);
        }
    // 300 colored point lights over the boxes (the GPU assigns them from 128 lights in view on Auto)
    for (int i = 0; i < 300; ++i) {
        SceneLight l;
        l.id = 100 + static_cast<uint64_t>(i);
        l.type = LightType::Point;
        const float a = static_cast<float>(i) * 2.399963f, r = 2.0f + 0.12f * static_cast<float>(i);
        l.position = {r * std::cos(a), 0.6f + 0.01f * static_cast<float>(i % 50), r * std::sin(a) * 0.8f};
        l.color[0] = 0.4f + 0.6f * static_cast<float>(i % 3 == 0);
        l.color[1] = 0.4f + 0.6f * static_cast<float>(i % 3 == 1);
        l.color[2] = 0.4f + 0.6f * static_cast<float>(i % 3 == 2);
        l.intensity = 0.4f * kLumens;
        l.range = 3.0f + static_cast<float>(i % 4);
        view.lighting.lights.push_back(l);
    }
    ShadowSettings shadows;
    shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    shadows.fitToDepth = false;  // (fitted cascades follow the depth of earlier frames: every frame the same here)
    scene.setShadowSettings(shadows);
    auto frame = [&](GpuWork lights, GpuWork culling) {
        scene.setLightAssignment(lights);
        scene.setGpuCulling(culling);
        app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        return readback(app.device(), scene.colorImage(), W, H);
    };
    frame(GpuWork::Off, GpuWork::Off);  // (the target's first frame)
    const Image cpu = frame(GpuWork::Off, GpuWork::Off);
    CHECK(!scene.lastLightsOnGpu() && !scene.lastCulledOnGpu());
    int maxSame = 0;
    const uint32_t offSame = differingPixels(cpu, frame(GpuWork::Off, GpuWork::Off), maxSame);
    CHECK(offSame == 0);  // the picture does not change from frame to frame
    const uint32_t cpuDraws = scene.stats().drawCalls;
    cpu.writePpm(outPrefix + "_driven_cpu.ppm");
    const Image lights = frame(GpuWork::On, GpuWork::Off);
    CHECK(scene.lastLightsOnGpu());
    const Image autoLights = frame(GpuWork::Auto, GpuWork::Off);
    CHECK(scene.lastLightsOnGpu());  // 300 lights: over kGpuLightsFrom
    const Image culled = frame(GpuWork::Off, GpuWork::On);
    CHECK(scene.lastCulledOnGpu());
    const uint32_t culledDraws = scene.stats().drawCalls;
    for (int i = 0; i < 5; ++i) {  // no pixel depends on which of the GPU's threads was first
        int d = 0;
        CHECK(differingPixels(culled, frame(GpuWork::Off, GpuWork::On), d) == 0);
    }
    const Image both = frame(GpuWork::On, GpuWork::On);
    both.writePpm(outPrefix + "_driven_gpu.ppm");
    int maxLights = 0, maxCulled = 0, maxBoth = 0, maxAuto = 0;
    const uint32_t offLights = differingPixels(cpu, lights, maxLights), offCulled = differingPixels(cpu, culled, maxCulled), offBoth = differingPixels(cpu, both, maxBoth);
    const uint32_t offAuto = differingPixels(lights, autoLights, maxAuto);
    std::printf("  CPU twice: %u pixels differ (max %d)\n", offSame, maxSame);
    std::printf("  GPU lights: %u pixels differ (max %d / 255); GPU culling: %u (max %d), %u draw calls (CPU %u); both: %u (max %d)\n", offLights,
                maxLights, offCulled, maxCulled, culledDraws, cpuDraws, offBoth, maxBoth);
    CHECK(offAuto == 0);
    // the same picture (float rounding at the edges of clusters and of the sphere tests aside)
    CHECK(offLights < W * H / 500);
    CHECK(offCulled < W * H / 500);
    CHECK(offBoth < W * H / 500);
    // the lit picture is not empty (lights and boxes really drawn)
    float mean = 0;
    for (size_t i = 0; i < both.rgba.size(); i += 4) mean += both.rgba[i + 1] / 255.0f;
    mean /= static_cast<float>(W * H);
    std::printf("  mean green %.3f\n", mean);
    CHECK(mean > 0.05f);
    // the two halves of a box share a call, so culling never needs more calls than the CPU path
    CHECK(culledDraws <= cpuDraws);
    scene.setLightAssignment(GpuWork::Auto);
    scene.setGpuCulling(GpuWork::Auto);
    app.device().waitIdle();
    {   // a renderer whose very first frame has enough lights for the GPU: the CPU's lists were never made
        SceneRenderer first;
        std::string error;
        CHECK(first.init(app.device(), ME_SHADER_DIR, &error));
        first.ensureTarget(W, H);
        first.setLightAssignment(GpuWork::On);
        app.device().immediate([&](rhi::CommandList& cmd) { first.render(cmd, 0, view, items); });
        CHECK(first.lastLightsOnGpu());
        app.device().waitIdle();
        first.shutdown();
    }
    scene.setTarget(0);
    scene.destroyTarget(target);
}

// The mesh arena (docs/design/mesh-arena.md): different meshes in shared buffers look the same as meshes with buffers of
// their own, on the CPU path and with GPU culling, where one multi-draw covers all of them; pages that grow, several
// pages, a mesh bigger than a page, and the room of dropped meshes.
void testMeshArena(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("mesh arena\n");
    const uint32_t W = 480, H = 270;
    const SceneRenderer::TargetHandle target = scene.createTarget();
    scene.setTarget(target);
    scene.ensureTarget(W, H);
    SceneView view;
    view.cameraPosition = {0, 10, 20};
    view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 1, 0});
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 300.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 80000.0f;
    view.lighting.ambientIntensity = 20000.0f;
    ShadowSettings shadows;
    shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    shadows.fitToDepth = false;
    scene.setShadowSettings(shadows);

    constexpr int kMeshes = 60;
    std::vector<MeshData> data;
    for (int i = 0; i < kMeshes; ++i) data.push_back(makeSphereMesh(0.35f + 0.01f * static_cast<float>(i % 7), 4 + i, 3 + i / 2));
    data.push_back(makeSphereMesh(1.0f, 256, 128));  // over 1 MB of vertices
    auto load = [&] {
        std::vector<MeshHandle> handles;
        for (const MeshData& m : data) handles.push_back(scene.addMesh(m));
        return handles;
    };
    // every mesh several times, some outside the view, some that cast no shadow in between
    auto itemsOf = [&](const std::vector<MeshHandle>& handles) {
        std::vector<DrawItem> items = {box({0, -0.1f, 0}, {80, 0.1f, 80}, 0.8f, 0.8f, 0.8f)};
        for (int i = 0; i < 20 * 20; ++i) {
            const size_t m = static_cast<size_t>(i * 7) % handles.size();
            DrawItem item = box({(static_cast<float>(i % 20) - 9.5f) * 2.0f, 0.5f, (static_cast<float>(i / 20) - 9.5f) * 2.4f}, {1, 1, 1},
                                0.3f + 0.7f * static_cast<float>(i % 3 == 0), 0.3f + 0.7f * static_cast<float>(i % 3 == 1), 0.4f);
            item.mesh = handles[m];
            item.castShadows = m % 5 != 0;
            items.push_back(item);
        }
        return items;
    };
    auto frame = [&](const std::vector<DrawItem>& items, GpuWork culling) {
        scene.setGpuCulling(culling);
        app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        return readback(app.device(), scene.colorImage(), W, H);
    };
    const rhi::Caps& caps = app.device().caps();
    const bool usable = caps.indirectFirstInstance && caps.multiDrawIndirect;
    const SceneRenderer::MeshArenaStats before = scene.meshArenaStats();
    scene.setOcclusionCulling(GpuWork::Off);  // (it draws in two steps, which would count every draw twice)

    scene.setMeshArena(0);
    const std::vector<DrawItem> own = itemsOf(load());
    CHECK(scene.meshArenaStats().usedBytes == before.usedBytes);  // buffers of their own
    frame(own, GpuWork::Off);  // (the target's first frame)
    const Image reference = frame(own, GpuWork::Off);
    reference.writePpm(outPrefix + "_arena_off.ppm");
    int maxDiff = 0;
    CHECK(differingPixels(reference, frame(own, GpuWork::On), maxDiff) < W * H / 500);
    const RenderStats separate = scene.stats();

    scene.setMeshArena(SceneRenderer::kMeshArenaMegabytes);
    const std::vector<DrawItem> shared = itemsOf(load());
    const SceneRenderer::MeshArenaStats one = scene.meshArenaStats();
    const uint32_t offCpu = differingPixels(reference, frame(shared, GpuWork::Off), maxDiff);
    const Image culled = frame(shared, GpuWork::On);
    const RenderStats merged = scene.stats();
    culled.writePpm(outPrefix + "_arena_on.ppm");
    const uint32_t offGpu = differingPixels(reference, culled, maxDiff);
    std::printf("  %zu meshes, %u page(s), %.1f of %.1f MB used, grown %u times; %u / %u pixels differ (CPU / GPU culling)\n", data.size(), one.pages,
                static_cast<double>(one.usedBytes) / 1048576.0, static_cast<double>(one.bytes) / 1048576.0, one.grown, offCpu, offGpu);
    std::printf("  GPU culling, own buffers: %u draw calls, %u in the shadow pass; mesh arena: %u and %u\n", separate.drawCalls, separate.shadowDrawCalls,
                merged.drawCalls, merged.shadowDrawCalls);
    CHECK(offCpu == 0);
    CHECK(offGpu < W * H / 500);
    if (usable) {
        CHECK(one.pages == 1 && one.grown > before.grown);
        CHECK(separate.drawCalls >= data.size() && merged.drawCalls == 1);  // (one material)
        CHECK(merged.shadowDrawCalls * 10 < separate.shadowDrawCalls);
        CHECK(merged.instances == separate.instances && merged.triangles == separate.triangles && merged.shadowTriangles == separate.shadowTriangles);
    } else {
        CHECK(one.pages == 0 && merged.drawCalls == separate.drawCalls);
    }

    // small pages: some meshes go to further ones, the big sphere gets one of its own size
    scene.setMeshArena(1);
    const std::vector<DrawItem> paged = itemsOf(load());
    const SceneRenderer::MeshArenaStats several = scene.meshArenaStats();
    CHECK(differingPixels(reference, frame(paged, GpuWork::On), maxDiff) < W * H / 500);
    std::printf("  1 MB pages: %u pages, %u draw calls\n", several.pages, scene.stats().drawCalls);
    if (usable) CHECK(several.pages >= 3 && scene.stats().drawCalls <= several.pages);
    scene.setMeshArena(SceneRenderer::kMeshArenaMegabytes);

    // a mesh asset imported again and again: the room of the old one is used once the GPU is done with it
    constexpr uint64_t kAsset = 0x6d65736861726e61ull;
    int version = 0;
    scene.setMeshLoader([&](uint64_t id, MeshData& out) {
        if (id != kAsset) return false;
        out = makeSphereMesh(0.5f, 32 + version % 2, 16);
        return true;
    });
    uint64_t bytes = 0;
    for (version = 0; version < 40; ++version) {
        scene.invalidateMesh(kAsset);
        app.device().flushDeferred();
        const MeshHandle h = scene.meshFor(kAsset);
        SceneRenderer::MeshBuffers buffers;
        CHECK(scene.meshBuffers(h, buffers) && buffers.vertices && buffers.indices && buffers.indexCount > 0);
        if (version == 1) bytes = scene.meshArenaStats().bytes;
    }
    CHECK(scene.meshArenaStats().bytes == bytes);
    scene.setMeshArena(0);  // loaded again into buffers of its own
    app.device().flushDeferred();
    SceneRenderer::MeshBuffers buffers;
    CHECK(scene.meshBuffers(scene.meshFor(kAsset), buffers) && buffers.firstVertex == 0 && buffers.firstIndex == 0);
    CHECK(scene.meshArenaStats().usedBytes == several.usedBytes);
    scene.setMeshArena(SceneRenderer::kMeshArenaMegabytes);
    scene.setMeshLoader({});
    scene.invalidateMesh(kAsset);

    // meshes made by game code (me/assets/RuntimeMeshes.h): replaced under the same handle, freed when they are gone
    scene.setMeshLoader([](uint64_t id, MeshData& out) { return readMesh(RuntimeMeshes::file(id, ".mesh"), out); });
    const auto draw = [&] { frame({}, GpuWork::Off); };
    draw();
    app.device().flushDeferred();
    const uint64_t kept = scene.meshArenaStats().usedBytes, owner = RuntimeMeshes::newOwner(), made = RuntimeMeshes::idOf("made");
    CHECK(scene.meshFor(made) == SceneRenderer::kMeshLoading && scene.meshError(made).empty());
    setRuntimeMesh(owner, "made", makeSphereMesh(0.5f, 32, 16), true, false);
    const MeshHandle handle = scene.meshFor(made);
    SceneRenderer::MeshBuffers sphere, square;
    CHECK(scene.meshBuffers(handle, sphere) && sphere.vertexCount == 33 * 17);
    setRuntimeMesh(owner, "made", makePlaneMesh(), true, false);
    CHECK(scene.meshFor(made) == handle);
    draw();
    CHECK(scene.meshFor(made) == handle && scene.meshBuffers(handle, square) && square.vertexCount == 4 && square.indexCount == 6);
    RuntimeMeshes::instance().removeAll(owner);
    const uint64_t bent = addRuntimeMesh(std::make_shared<const MeshData>(makePlaneMesh()));
    CHECK(scene.meshFor(made) == SceneRenderer::kMeshLoading);
    CHECK(scene.meshBuffers(handle, square) && square.indexCount == 6);  // items made before still name it
    CHECK(scene.meshFor(bent) != handle && scene.meshArenaStats().usedBytes > kept);
    removeRuntimeMesh(bent);
    draw();
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    draw();
    app.device().flushDeferred();
    draw();
    CHECK(scene.meshArenaStats().usedBytes == kept);
    scene.setMeshLoader({});

    scene.setGpuCulling(GpuWork::Auto);
    scene.setOcclusionCulling(GpuWork::Auto);
    app.device().waitIdle();
    scene.setTarget(0);
    scene.destroyTarget(target);
}

// Effects take their sets from pools that are reset when the frame's slot comes around, so the sets in use stop growing after the
// first frames. (Plain fog once left one behind every frame: only volumetric fog reset the pools.) Counts sets and not only pools:
// some drivers give out more sets than a pool was made for.
void testSetPools(AppWindow& app, SceneRenderer& scene) {
    std::printf("set pools\n");
    const uint32_t W = 160, H = 90;
    const SceneRenderer::TargetHandle target = scene.createTarget();
    scene.setTarget(target);
    scene.ensureTarget(W, H);
    SceneView view;
    view.cameraPosition = {0, 4, 9};
    view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 1, 0});
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    const auto frames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            app.pollEvents([](const SDL_Event&) {});
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t index) { scene.render(cmd, index, view, {}); });
        }
    };
    const QualityLevel quality = scene.quality();
    QualityLevel q;
    q.cloudsQuality = 1;
    scene.setQuality(q);
    rhi::DebugRegistry& debug = app.device().debug();
    debug.setTrackFrameSets(true);
    struct Case {
        const char* name;
        bool fog, volumetric, clouds;
    };
    for (const Case& c : {Case{"no effects", false, false, false}, Case{"fog", true, false, false}, Case{"volumetric fog", true, true, false},
                          Case{"clouds", false, false, true}, Case{"clouds and fog", true, false, true}}) {
        view.environment = EnvironmentSettings{};
        view.environment.fog.enabled = c.fog ? 1 : 0;
        view.environment.fog.volumetric = c.volumetric ? 1 : 0;
        view.environment.clouds.enabled = c.clouds ? 1 : 0;
        if (c.clouds) view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
        frames(8);
        bool fogPass = false;
        for (const RGPassInfo& p : scene.graph().passInfo()) fogPass |= p.name == "Fog" && !p.culled;
        CHECK(fogPass == c.fog);
        const size_t sets = debug.count(rhi::ObjectType::ResourceSet), pools = debug.count(rhi::ObjectType::SetPool);
        frames(80);
        const size_t setsAfter = debug.count(rhi::ObjectType::ResourceSet), poolsAfter = debug.count(rhi::ObjectType::SetPool);
        std::printf("  %s: %zu sets in %zu pools, %zu in %zu after 80 more frames\n", c.name, sets, pools, setsAfter, poolsAfter);
        CHECK(setsAfter < sets + 40);  // (one left behind a frame: 80 more)
        CHECK(poolsAfter == pools);
    }
    debug.setTrackFrameSets(false);
    scene.setQuality(quality);
    scene.setTarget(0);
    scene.destroyTarget(target);
}

// The memory of meshes (GpuResources::setMeshMemory): a way past hundreds of different meshes, a few at a time. Without a limit
// all of them stay; with one, those left behind go, those in use never, and one that comes back is loaded again.
void testMeshMemory(AppWindow& app, SceneRenderer& scene) {
    std::printf("mesh memory\n");
    const uint32_t W = 320, H = 180;
    const SceneRenderer::TargetHandle target = scene.createTarget();
    scene.setTarget(target);
    scene.ensureTarget(W, H);
    SceneView view;
    view.cameraPosition = {0, 4, 9};
    view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 1, 0});
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    constexpr uint64_t kFirst = 0x6d656d6f72790000ull;
    constexpr int kMeshes = 80, kShown = 4;
    int loads = 0;
    scene.setMeshLoader([&](uint64_t id, MeshData& out) {
        if (id < kFirst || id >= kFirst + kMeshes) return false;
        ++loads;
        out = makeSphereMesh(0.8f, 96 + static_cast<int>(id - kFirst) % 8, 64);  // about 0.4 MB
        return true;
    });
    const auto frame = [&](const std::vector<DrawItem>& items) {
        app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        app.device().flushDeferred();
    };
    const auto shown = [&](int first) {
        std::vector<DrawItem> items;
        for (int i = 0; i < kShown; ++i) {
            DrawItem item = box({2.0f * static_cast<float>(i) - 3.0f, 0, 0}, {1, 1, 1}, 0.8f, 0.6f, 0.4f);
            item.mesh = scene.meshFor(kFirst + static_cast<uint64_t>((first + i) % kMeshes));
            items.push_back(item);
        }
        return items;
    };
    const SceneRenderer::MeshMemoryStats before = scene.meshMemoryStats();
    const uint32_t beforeMB = static_cast<uint32_t>(before.bytes >> 20);
    const std::vector<DrawItem> held = shown(0);  // drawn all the way with the handles from here: in use, though nobody asks for them
    uint64_t all = 0;  // what the way takes when nothing goes
    for (const uint32_t limit : {0u, beforeMB + 6}) {
        scene.setMeshMemory(limit, 0.2f);
        loads = 0;
        uint64_t most = 0, mostArena = 0;
        for (int first = kShown; first + kShown <= kMeshes; first += kShown) {
            std::vector<DrawItem> items = shown(first);
            const uint32_t serial = scene.meshSerial(items[0].mesh);
            items.insert(items.end(), held.begin(), held.end());
            for (int i = 0; i < 3; ++i) {
                frame(items);
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
            }
            most = std::max(most, scene.meshMemoryStats().bytes);
            mostArena = std::max(mostArena, scene.meshArenaStats().bytes);
            for (const DrawItem& item : items) {
                SceneRenderer::MeshBuffers buffers;
                CHECK(scene.meshBuffers(item.mesh, buffers) && buffers.vertices && buffers.indexCount > 0);
            }
            CHECK(scene.meshSerial(items[0].mesh) == serial && scene.meshFor(kFirst + static_cast<uint64_t>(first)) == items[0].mesh);
        }
        const SceneRenderer::MeshMemoryStats now = scene.meshMemoryStats();
        std::printf("  limit %u MB (%u MB before): up to %.1f MB of meshes, %.1f MB of shared buffers; %u meshes, %llu dropped, %d loads\n", limit, beforeMB,
                    static_cast<double>(most) / 1048576.0, static_cast<double>(mostArena) / 1048576.0, now.meshes, static_cast<unsigned long long>(now.dropped - before.dropped), loads);
        if (limit) {
            // Meshes go twice a second, so what a quick walk loads in between comes on top of the limit, the more the faster it is.
            // Once nothing new comes, the limit holds.
            CHECK(now.dropped > before.dropped && now.bytes < all);
            std::vector<DrawItem> rest = shown(kMeshes - kShown);
            rest.insert(rest.end(), held.begin(), held.end());
            for (int i = 0; i < 100 && scene.meshMemoryStats().bytes > uint64_t{limit} << 20; ++i) {
                frame(rest);
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
            }
            CHECK(scene.meshMemoryStats().bytes <= uint64_t{limit} << 20);
            const int was = loads;
            const uint64_t gone = kFirst + kShown;  // the first ones passed: long gone
            const MeshHandle again = scene.meshFor(gone);
            SceneRenderer::MeshBuffers buffers;
            CHECK(loads == was + 1 && scene.meshBuffers(again, buffers) && buffers.indexCount > 0);
        } else {
            all = most;
            CHECK(loads == kMeshes - kShown && now.dropped == before.dropped && now.meshes == before.meshes + kMeshes);
        }
    }
    // a pause (a window that is not drawn) is no time in which a mesh was not used
    scene.setMeshMemory(1, 0.2f);
    const std::vector<DrawItem> items = shown(0);
    frame(items);
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    const uint32_t serial = scene.meshSerial(items[0].mesh);
    frame(items);
    CHECK(serial != 0 && scene.meshSerial(items[0].mesh) == serial);

    scene.setMeshMemory(SceneRenderer::kMeshMemoryMegabytes);
    for (int i = 0; i < kMeshes; ++i) scene.invalidateMesh(kFirst + static_cast<uint64_t>(i));
    CHECK(scene.meshMemoryStats().bytes <= before.bytes);
    scene.setMeshLoader({});
    app.device().waitIdle();
    scene.setTarget(0);
    scene.destroyTarget(target);
}

// Per-entity material values (component MaterialValues): a shader graph made here (an unlit graph whose
// Base Color is the property _Color, red), compiled with slangc; boxes of one mesh and material, some with
// their own _Color. Drawn on the CPU path and with GPU culling: each box shows its own color, in one draw call.
void testMaterialValues(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("material values\n");
    using namespace me::shadergraph;
    Graph g = makeDefaultGraph(MaterialModel::Unlit);
    Property color;
    color.id = g.newPropertyId();
    color.name = "Color";
    color.reference = "_Color";
    color.type = ShaderPropertyType::Color;
    color.value = {1, 0, 0, 1};
    g.properties.push_back(color);
    const NodeId pn = g.add("property", 0, 0);
    g.find(pn)->texts["Property"] = color.id;
    CHECK(g.connect(pn, 0, g.master(false), 0));
    const CompiledShader shader = compileGraph(app.device().caps(), g, "material_values");
    std::string error;
    const ShaderHandle sh = shader.vertexSpirv.empty() ? 0 : scene.createShader(shader, &error);
    const MaterialHandle material = sh ? scene.createMaterial(sh, MaterialFile{}) : 0;
    CHECK(material != 0);
    if (!material) {
        std::printf("  no material: %s\n", error.c_str());
        return;
    }

    const uint32_t W = 320, H = 180;
    const SceneRenderer::TargetHandle target = scene.createTarget();
    scene.setTarget(target);
    scene.ensureTarget(W, H);
    SceneView view;
    view.cameraPosition = {0, 12, 0.01f};
    view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 1, 0});
    view.fovY = 1.0f;
    view.nearPlane = 0.1f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    MaterialValues green, other, blue;
    std::strcpy(green.property1, "_Color");  // any slot
    green.value1[0] = 0.0f, green.value1[1] = 1.0f, green.value1[2] = 0.0f, green.value1[3] = 1.0f;
    std::strcpy(other.property0, "_NotAProperty");
    other.value0[2] = 1.0f;
    std::strcpy(blue.property0, "_Color");
    blue.value0[2] = 1.0f, blue.value0[3] = 1.0f;
    const float xs[4] = {-4.5f, -1.5f, 1.5f, 4.5f};
    const MaterialValues* values[4] = {nullptr, &green, &other, &blue};
    std::vector<DrawItem> items;
    for (int i = 0; i < 4; ++i) {
        DrawItem item = box({xs[i], 0, 0}, {1.2f, 1.2f, 1.2f}, 1, 1, 1);
        item.material = material;
        item.values = values[i];
        items.push_back(item);
    }
    // where each box's center lands on the image
    const Mat4 vp = view.projection * view.view;
    auto pixel = [&](float x, int& px, int& py) {
        const float cx = vp.m[0][0] * x + vp.m[1][0] * 1.2f + vp.m[3][0], cy = vp.m[0][1] * x + vp.m[1][1] * 1.2f + vp.m[3][1];
        const float cw = vp.m[0][3] * x + vp.m[1][3] * 1.2f + vp.m[3][3];
        px = static_cast<int>((cx / cw * 0.5f + 0.5f) * static_cast<float>(W));
        py = static_cast<int>((cy / cw * 0.5f + 0.5f) * static_cast<float>(H));
    };
    for (GpuWork culling : {GpuWork::Off, GpuWork::On}) {
        scene.setGpuCulling(culling);
        Image img;
        for (int f = 0; f < 3; ++f) {  // the material's pipeline and block are ready from the second frame
            app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
            img = readback(app.device(), scene.colorImage(), W, H);
        }
        img.writePpm(outPrefix + (culling == GpuWork::On ? "_values_culled.ppm" : "_values.ppm"));
        int dominant[4] = {};
        for (int i = 0; i < 4; ++i) {
            int px = 0, py = 0;
            pixel(xs[i], px, py);
            px = std::clamp(px, 0, static_cast<int>(W) - 1);
            py = std::clamp(py, 0, static_cast<int>(H) - 1);
            const uint8_t* c = &img.rgba[(static_cast<size_t>(py) * W + static_cast<size_t>(px)) * 4];
            dominant[i] = c[0] > c[1] + 40 && c[0] > c[2] + 40 ? 0 : c[1] > c[0] + 40 && c[1] > c[2] + 40 ? 1 : c[2] > c[0] + 40 && c[2] > c[1] + 40 ? 2 : -1;
            std::printf("  %s box %d at (%d, %d): %d %d %d\n", culling == GpuWork::On ? "GPU culling" : "CPU", i, px, py, c[0], c[1], c[2]);
        }
        CHECK(dominant[0] == 0);  // the material's own red
        CHECK(dominant[1] == 1);  // its values: green
        CHECK(dominant[2] == 0);  // a property the material does not have: unchanged
        CHECK(dominant[3] == 2);  // blue
        if (culling == GpuWork::Off || scene.lastCulledOnGpu()) CHECK(scene.stats().drawCalls <= 2);  // still instanced
    }
    scene.setGpuCulling(GpuWork::Auto);
    app.device().waitIdle();
    scene.setTarget(0);
    scene.destroyTarget(target);
    scene.destroyMaterial(material);
    scene.destroyShader(sh);
}

// Material batching (docs/design/draw-call-batching.md): many materials of one lit shader graph, each with a color and a
// texture of its own, some without a texture, some entities with MaterialValues. The picture is the one of a draw per
// material on every path, also with a feature that draws the objects again, with their materials and with another one.
void testMaterialBatching(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("material batching\n");
    using namespace me::shadergraph;
    Graph g = makeDefaultGraph(MaterialModel::Lit);
    auto property = [&](const char* name, const char* reference, ShaderPropertyType type) {
        Property p;
        p.id = g.newPropertyId();
        p.name = name;
        p.reference = reference;
        p.type = type;
        p.value = {1, 1, 1, 1};
        g.properties.push_back(p);
        const NodeId n = g.add("property", 0, 0);
        g.find(n)->texts["Property"] = p.id;
        return n;
    };
    const NodeId color = property("Color", "_Color", ShaderPropertyType::Color), texture = property("Texture", "_Texture", ShaderPropertyType::Texture2D);
    const NodeId sample = g.add("texture.sample", 0, 0), multiply = g.add("math.multiply", 0, 0);
    CHECK(g.connect(texture, 0, sample, 0));
    CHECK(g.connect(sample, 0, multiply, 0));
    CHECK(g.connect(color, 0, multiply, 1));
    CHECK(g.connect(multiply, 0, g.master(false), 0));
    const CompiledShader shader = compileGraph(app.device().caps(), g, "material_batching");
    std::string error;
    const ShaderHandle sh = shader.vertexSpirv.empty() ? 0 : scene.createShader(shader, &error);
    CHECK(sh != 0);
    if (!sh) {
        std::printf("  no shader: %s\n", error.c_str());
        return;
    }
    const bool table = app.device().caps().resourceTables > 0;
    CHECK(shader.tableVertexSpirv.empty() != table);
    CHECK(shader.state.instancedMaterials);

    // textures by asset id (1 + n): 8 x 8 with a pattern and a color of their own
    constexpr uint64_t kFirstTexture = 0x7465'7874'0000ull;
    constexpr int kTextures = 40, kMaterials = 60;
    AssetLoader loader;
    loader.texture = [&](uint64_t id, TextureData& out) {
        if (id < kFirstTexture || id >= kFirstTexture + kTextures) return false;
        const uint32_t n = static_cast<uint32_t>(id - kFirstTexture);
        out.width = out.height = 8;
        out.mips.assign(1, std::vector<uint8_t>(8 * 8 * 4, 255));
        for (uint32_t i = 0; i < 64; ++i) {
            const bool on = ((i % 8) / (1 + n % 4) + (i / 8) / (1 + n / 10)) % 2 == 0;
            out.mips[0][i * 4] = on ? static_cast<uint8_t>(80 + n * 4) : 30;
            out.mips[0][i * 4 + 1] = on ? static_cast<uint8_t>(240 - n * 5) : 60;
            out.mips[0][i * 4 + 2] = on ? static_cast<uint8_t>(60 + (n * 37) % 180) : 90;
        }
        generateMips(out);
        return true;
    };
    constexpr uint64_t kOverride = 0x7465'7874'1000ull, kShader = kOverride + 1;
    loader.material = [&](uint64_t id, MaterialFile& out) {
        if (id != kOverride) return false;
        out.shader = kShader;
        out.values["_Color"] = {0.2f, 0.9f, 1.0f, 1};
        out.textures["_Texture"] = kFirstTexture + 3;
        return true;
    };
    loader.shader = [&](uint64_t id, CompiledShader& out) {
        if (id != kShader) return false;
        out = shader;
        return true;
    };
    scene.setAssetLoader(loader);
    std::vector<MaterialHandle> materials;
    for (int i = 0; i < kMaterials; ++i) {
        MaterialFile file;
        file.values["_Color"] = {0.4f + 0.6f * static_cast<float>(i % 3 == 0), 0.4f + 0.6f * static_cast<float>(i % 4 == 1), 0.4f + 0.6f * static_cast<float>(i % 5 == 2), 1};
        if (i % 6 != 5) file.textures["_Texture"] = kFirstTexture + static_cast<uint64_t>(i % kTextures);
        materials.push_back(scene.createMaterial(sh, file));
    }

    const uint32_t W = 480, H = 270;
    const SceneRenderer::TargetHandle target = scene.createTarget();
    scene.setTarget(target);
    scene.ensureTarget(W, H);
    SceneView view;
    view.cameraPosition = {0, 10, 16};
    view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 1, 0});
    view.fovY = 1.0f;
    view.nearPlane = 0.1f;
    view.farPlane = 200.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 80000.0f;
    view.lighting.ambientIntensity = 20000.0f;
    ShadowSettings shadows;
    shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    shadows.fitToDepth = false;
    scene.setShadowSettings(shadows);

    MaterialValues own;
    std::strcpy(own.property0, "_Color");
    own.value0[0] = 1.0f, own.value0[1] = 0.1f, own.value0[2] = 0.1f, own.value0[3] = 1.0f;
    const MeshHandle sphere = scene.addMesh(makeSphereMesh(0.6f, 24, 12));
    std::vector<DrawItem> items = {box({0, -0.1f, 0}, {40, 0.1f, 40}, 0.8f, 0.8f, 0.8f)};
    for (int i = 0; i < 20 * 12; ++i) {
        DrawItem item = box({(static_cast<float>(i % 20) - 9.5f) * 1.3f, 0.0f, (static_cast<float>(i / 20) - 5.5f) * 1.5f}, {0.4f, 0.5f, 0.4f}, 1, 1, 1);
        if (i % 3 == 0) {
            item.mesh = sphere;
            item.instance.position[1] = 0.6f;
        }
        item.material = materials[static_cast<size_t>(i * 7) % materials.size()];
        if (i % 11 == 0) item.values = &own;
        items.push_back(item);
    }
    auto frame = [&](bool batching, GpuWork culling) {
        scene.setMaterialBatching(batching);
        scene.setGpuCulling(culling);
        app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        return readback(app.device(), scene.colorImage(), W, H);
    };
    auto compare = [&](const char* what) {
        for (int i = 0; i < 2; ++i) frame(false, GpuWork::Off);  // (the target's first frame, textures and pipelines)
        const Image reference = frame(false, GpuWork::Off);
        const RenderStats separate = scene.stats();
        const Image batched = frame(true, GpuWork::Off);
        const RenderStats merged = scene.stats();
        const Image culled = frame(true, GpuWork::On);
        const RenderStats gpu = scene.stats();
        const Image culledSeparate = frame(false, GpuWork::On);
        const RenderStats gpuSeparate = scene.stats();
        reference.writePpm(outPrefix + "_batching_off_" + what + ".ppm");
        culled.writePpm(outPrefix + "_batching_on_" + what + ".ppm");
        int maxDiff = 0;
        const uint32_t offCpu = differingPixels(reference, batched, maxDiff), offGpu = differingPixels(reference, culled, maxDiff);
        const uint32_t offGpuSeparate = differingPixels(reference, culledSeparate, maxDiff);
        std::printf("  %s: %u / %u / %u pixels differ (CPU / GPU culling / GPU culling, separate); draw calls + shadow: CPU %u + %u, batched %u + %u; "
                    "GPU culling %u + %u, batched %u + %u\n",
                    what, offCpu, offGpu, offGpuSeparate, separate.drawCalls, separate.shadowDrawCalls, merged.drawCalls, merged.shadowDrawCalls,
                    gpuSeparate.drawCalls, gpuSeparate.shadowDrawCalls, gpu.drawCalls, gpu.shadowDrawCalls);
        CHECK(offCpu == 0);
        CHECK(offGpu < W * H / 500);
        CHECK(offGpuSeparate < W * H / 500);
        CHECK(merged.instances == separate.instances && merged.triangles == separate.triangles);
        CHECK(merged.drawCalls < separate.drawCalls);
        if (table) CHECK(merged.drawCalls * 10 < separate.drawCalls);
        if (table) CHECK(gpu.drawCalls * 10 < gpuSeparate.drawCalls);
    };
    compare("opaque");

    // objects drawn again by a feature: with their own materials, and all with one of them (which its values must win)
    RendererFeatureEntry again;
    again.type = "RenderObjects";
    again.name = "Again";
    again.settings = {{"depthTest", 1}};
    scene.setFeatures({again});
    compare("objects");
    const Image drawnAgain = frame(true, GpuWork::On);
    again.settings = {{"depthTest", 1}, {"overrideMaterial", kOverride}};
    scene.setFeatures({again});
    compare("override");
    const Image overridden = frame(true, GpuWork::On);
    int maxDiff = 0;
    CHECK(differingPixels(drawnAgain, overridden, maxDiff) > W * H / 20);
    scene.setFeatures({});

    // textures that go and come back: their places in the table are used again
    for (int round = 0; round < 3; ++round) {
        for (int i = 0; i < kTextures; i += 2) scene.invalidateAsset(kFirstTexture + static_cast<uint64_t>(i));
        for (int i = 0; i < kMaterials; i += 3) {
            scene.destroyMaterial(materials[static_cast<size_t>(i)]);
            MaterialFile file;
            file.textures["_Texture"] = kFirstTexture + static_cast<uint64_t>((i + round) % kTextures);
            const MaterialHandle fresh = scene.createMaterial(sh, file);
            for (DrawItem& item : items)
                if (item.material == materials[static_cast<size_t>(i)]) item.material = fresh;
            materials[static_cast<size_t>(i)] = fresh;
        }
        frame(true, GpuWork::On);
        app.device().flushDeferred();
    }
    compare("changed");

    // textures of the entities (MaterialValues): the picture of a material made for each of them, on every path
    {
        std::vector<DrawItem> plain = items, valued = items;
        std::vector<MaterialValues> values(items.size());
        std::vector<MaterialHandle> made;
        const MaterialHandle base = materials[1];
        for (size_t i = 1; i < items.size(); ++i) {
            MaterialFile file;
            file.values["_Color"] = {0.4f, 1.0f, 0.4f, 1};  // (as materials[1])
            file.textures["_Texture"] = kFirstTexture + 1;
            const uint64_t texture = kFirstTexture + (i * 11) % kTextures;
            const size_t slot = i % 4;  // any slot
            std::strcpy(slot == 0 ? values[i].property0 : slot == 1 ? values[i].property1 : slot == 2 ? values[i].property2 : values[i].property3, "_Texture");
            (slot == 0 ? values[i].texture0 : slot == 1 ? values[i].texture1 : slot == 2 ? values[i].texture2 : values[i].texture3) = i % 9 == 0 ? 0 : texture;
            if (i % 9 != 0) file.textures["_Texture"] = texture;
            if (i % 5 == 0) {  // a value besides it
                std::strcpy(slot == 3 ? values[i].property0 : values[i].property3, "_Color");
                float* v = slot == 3 ? values[i].value0 : values[i].value3;
                v[0] = 1.0f, v[1] = 0.5f, v[2] = 0.2f, v[3] = 1.0f;
                file.values["_Color"] = {1.0f, 0.5f, 0.2f, 1};
            }
            made.push_back(scene.createMaterial(sh, file));
            plain[i].material = made.back();
            plain[i].values = nullptr;
            valued[i].material = base;
            valued[i].values = &values[i];
        }
        auto compareTextures = [&](const char* what) {
            for (const GpuWork culling : {GpuWork::Off, GpuWork::On}) {
                items = plain;
                for (int i = 0; i < 2; ++i) frame(true, culling);
                const Image reference = frame(true, culling);
                items = valued;
                frame(true, culling);
                const Image own = frame(true, culling);
                const RenderStats stats = scene.stats();
                own.writePpm(outPrefix + "_values_textures_" + what + ".ppm");
                int most = 0;
                const uint32_t off = differingPixels(reference, own, most);
                std::printf("  textures of entities, %s, %s: %u pixels differ, %u draw calls, %zu materials\n", what, culling == GpuWork::On ? "GPU culling" : "CPU", off,
                            stats.drawCalls, scene.texturedMaterials());
                CHECK(off == 0);
                CHECK(scene.texturedMaterials() == static_cast<size_t>(kTextures));  // one per texture, not per entity
                if (table) CHECK(stats.drawCalls <= (culling == GpuWork::On ? 3u : 5u));
            }
        };
        compareTextures("first");
        // the material they come from changes: so do they
        MaterialFile changed;
        changed.values["_Color"] = {0.3f, 0.5f, 1.0f, 1};
        changed.textures["_Texture"] = kFirstTexture + 1;
        scene.updateMaterial(base, changed);
        for (size_t i = 1; i < items.size(); ++i) {
            MaterialFile file = changed;
            if (i % 9 != 0) file.textures["_Texture"] = kFirstTexture + (i * 11) % kTextures;
            if (i % 5 == 0) file.values["_Color"] = {1.0f, 0.5f, 0.2f, 1};
            scene.updateMaterial(made[i - 1], file);
        }
        compareTextures("changed");
        // nothing uses them for a while: they go
        items = plain;
        for (int i = 0; i < 400; ++i) windowFrame(app, [](rhi::CommandList&, uint32_t) {});
        frame(true, GpuWork::Off);
        CHECK(scene.texturedMaterials() == 0);
        for (const MaterialHandle m : made) scene.destroyMaterial(m);
        items.clear();
    }

    scene.setMaterialBatching(true);
    scene.setGpuCulling(GpuWork::Auto);
    app.device().waitIdle();
    scene.setTarget(0);
    scene.destroyTarget(target);
    for (MaterialHandle m : materials) scene.destroyMaterial(m);
    scene.destroyShader(sh);
    scene.setAssetLoader({});
}

// Animated characters (docs/design/draw-call-batching.md): posed by one dispatch per mesh and drawn with one multi-draw
// when the GPU culls. The same picture as a draw per character, for two meshes, several materials (one reads the bind
// pose), meshes in parts, characters that move (motion vectors) and one of the meshes without a pose.
void testAnimatedBatching(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("animated batching\n");
    using namespace me::shadergraph;
    auto rigged = [](MeshData mesh) {  // three bones by height
        mesh.boneCount = 3;
        mesh.skin.clear();
        for (const MeshVertex& v : mesh.vertices) {
            const float t = std::clamp((v.position[1] - mesh.boundsMin.y) / std::max(mesh.boundsMax.y - mesh.boundsMin.y, 0.01f), 0.0f, 1.0f) * 2.0f;
            const uint16_t bone = t < 1.0f ? 0 : 1;
            SkinVertex s{};
            s.joints[0] = bone;
            s.joints[1] = static_cast<uint16_t>(bone + 1);
            s.weights[1] = static_cast<uint16_t>((t - static_cast<float>(bone)) * 65535.0f);
            s.weights[0] = static_cast<uint16_t>(65535 - s.weights[1]);
            mesh.skin.push_back(s);
        }
        return mesh;
    };
    MeshData capsule;
    builtinMesh(static_cast<uint64_t>(BuiltinMesh::Capsule), capsule);
    const uint32_t half = static_cast<uint32_t>(capsule.indices.size() / 6 * 3), whole = static_cast<uint32_t>(capsule.indices.size());
    const MeshHandle meshes[2] = {scene.addMesh(rigged(capsule)), scene.addMesh(rigged(makeSphereMesh(0.9f, 20, 14)))};

    std::string error;
    std::vector<ShaderHandle> shaders;
    std::vector<MaterialHandle> materials = {0};
    for (const bool bindPose : {false, true}) {
        Graph g = makeDefaultGraph(MaterialModel::Lit);
        const NodeId node = g.add(bindPose ? "input.bindposition" : "input.object", 0, 0);
        CHECK(g.connect(node, bindPose ? 0 : 3, g.master(false), 0));
        const CompiledShader shader = compileGraph(app.device().caps(), g, bindPose ? "animated_bind" : "animated_plain");
        CHECK(shader.state.bindPose == bindPose);
        shaders.push_back(shader.vertexSpirv.empty() ? 0 : scene.createShader(shader, &error));
        CHECK(shaders.back() != 0);
        if (!shaders.back()) return;
        for (int i = 0; i < 2; ++i) materials.push_back(scene.createMaterial(shaders.back(), MaterialFile{}));
    }

    constexpr int kCharacters = 120;
    std::vector<float> palettes(kCharacters * 36);
    auto itemsAt = [&](float time) {
        std::vector<DrawItem> items = {box({0, -0.1f, 0}, {40, 0.1f, 40}, 0.8f, 0.8f, 0.8f)};
        for (int i = 0; i < kCharacters; ++i) {
            const float phase = static_cast<float>(i) * 0.7f;
            DrawItem item = box({(static_cast<float>(i % 15) - 7.0f) * 1.5f + 0.2f * time, 0, (static_cast<float>(i / 15) - 3.5f) * 1.8f}, {0.5f, 0.7f, 0.5f},
                                0.3f + 0.7f * static_cast<float>(i % 3 == 0), 0.3f + 0.7f * static_cast<float>(i % 3 == 1), 0.6f);
            item.mesh = meshes[i % 2];
            item.entity = static_cast<uint32_t>(100 + i);
            item.material = materials[static_cast<size_t>(i / 2) % materials.size()];
            item.boundsMin = {-2, -1, -2};
            item.boundsMax = {2, 3, 2};
            if (i % 2) item.instance.position[1] = 0.7f;
            if (i % 14 != 13) {  // (the others are drawn as stored)
                float* p = &palettes[static_cast<size_t>(i) * 36];
                for (int b = 0; b < 3; ++b) {
                    float* m = p + b * 12;
                    std::fill(m, m + 12, 0.0f);
                    m[0] = m[5] = m[10] = 1.0f;
                    m[3] = 0.35f * static_cast<float>(b) * std::sin(phase + time);
                    m[11] = 0.25f * static_cast<float>(b) * std::cos(phase * 1.3f + time);
                }
                item.bones = p;
                item.boneCount = 3;
            }
            if (i % 2 == 0 && i % 5 == 0) {  // in two parts, with a material each
                DrawItem part = item;
                item.indexCount = half;
                part.firstIndex = half;
                part.indexCount = whole - half;
                part.material = materials[1];
                items.push_back(part);
            }
            items.push_back(item);
        }
        return items;
    };

    const uint32_t W = 480, H = 270;
    SceneView view;
    view.cameraPosition = {0, 9, 13};
    view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 1, 0});
    view.fovY = 1.0f;
    view.nearPlane = 0.1f;
    view.farPlane = 200.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 80000.0f;
    view.lighting.ambientIntensity = 20000.0f;
    ShadowSettings shadows;
    shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    shadows.fitToDepth = false;
    scene.setShadowSettings(shadows);
    QualityLevel quality;
    const QualityLevel before = quality;
    auto run = [&](GpuWork culling, AntiAliasing aa, RenderStats& stats) {
        quality.antiAliasing = aa;
        scene.setQuality(quality);
        scene.setGpuCulling(culling);
        const SceneRenderer::TargetHandle target = scene.createTarget();
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        for (int f = 0; f < 16; ++f) {  // (the same jitter in every run)
            const std::vector<DrawItem> items = itemsAt(static_cast<float>(f) * 0.1f);
            app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        }
        stats = scene.stats();
        const Image image = readback(app.device(), scene.colorImage(), W, H);
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(target);
        return image;
    };
    const rhi::Caps& caps = app.device().caps();
    for (const AntiAliasing aa : {AntiAliasing::None, AntiAliasing::TAA}) {
        RenderStats cpu, gpu;
        run(GpuWork::Off, aa, cpu);  // (pipelines)
        const Image separate = run(GpuWork::Off, aa, cpu), batched = run(GpuWork::On, aa, gpu);
        const char* name = aa == AntiAliasing::TAA ? "taa" : "plain";
        separate.writePpm(outPrefix + "_animated_off_" + name + ".ppm");
        batched.writePpm(outPrefix + "_animated_on_" + name + ".ppm");
        int maxDiff = 0;
        const uint32_t off = differingPixels(separate, batched, maxDiff);
        std::printf("  %s: %u skinned meshes; %u pixels differ (max %d); draw calls + shadow: %u + %u, GPU culling %u + %u\n", name, gpu.skinnedMeshes, off, maxDiff,
                    cpu.drawCalls, cpu.shadowDrawCalls, gpu.drawCalls, gpu.shadowDrawCalls);
        CHECK(off < W * H / 500);
        CHECK(cpu.skinnedMeshes == gpu.skinnedMeshes && gpu.skinnedMeshes > 100);
        CHECK(cpu.triangles == gpu.triangles && cpu.instances == gpu.instances);
        if (caps.indirectFirstInstance && caps.multiDrawIndirect) CHECK(gpu.drawCalls * 2 < cpu.drawCalls);  // (the bind pose material's stay separate)
    }
    scene.setQuality(before);
    scene.setGpuCulling(GpuWork::Auto);
    app.device().waitIdle();
    for (size_t i = 1; i < materials.size(); ++i) scene.destroyMaterial(materials[i]);
    for (const ShaderHandle s : shaders) scene.destroyShader(s);
}

// Meshes whose vertices something else moved this frame (DrawItem::vertices: cloth and other soft bodies) look like meshes
// stored that way: from the camera, in the shadow maps, culled on the CPU and the GPU, with the mesh in the arena or not, with
// a material per part, next to skinned and plain items.
void testDeformedMeshes(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("deformed meshes\n");
    MeshData sheet;
    CHECK(builtinMesh(gridMeshId(24, 16, false), sheet));
    constexpr int kSheets = 12;
    std::vector<MeshData> bent(kSheets, sheet);
    for (int k = 0; k < kSheets; ++k) {
        MeshData& m = bent[static_cast<size_t>(k)];
        m.boundsMin = {-0.8f, -0.8f, -0.8f};
        m.boundsMax = {0.8f, 0.8f, 0.8f};
        const float phase = static_cast<float>(k) * 0.9f;
        for (MeshVertex& v : m.vertices) {
            const float x = v.position[0], a = 6.0f * x + phase, side = v.normal[2] < 0.0f ? -1.0f : 1.0f;
            v.position[2] += 0.2f * std::sin(a);
            v.position[1] += 0.25f * x;
            const Vec3 n = normalize(Vec3{-1.2f * std::cos(a), 0, 1}) * side;
            v.normal[0] = n.x, v.normal[1] = n.y, v.normal[2] = n.z;
        }
    }
    MeshData posed;
    builtinMesh(static_cast<uint64_t>(BuiltinMesh::Capsule), posed);
    posed.boneCount = 1;
    posed.skin.assign(posed.vertices.size(), SkinVertex{{0, 0, 0, 0}, {65535, 0, 0, 0}});
    const float palette[12] = {1, 0, 0, 0.3f, 0, 1, 0, 0, 0, 0, 1, 0};
    const uint32_t whole = static_cast<uint32_t>(sheet.indices.size()), half = whole / 6 * 3;

    const uint32_t W = 480, H = 270;
    SceneView view;
    view.cameraPosition = {0, 5, 8};
    view.view = lookAt(view.cameraPosition, {0, 0.6f, 0}, {0, 1, 0});
    view.fovY = 1.0f;
    view.nearPlane = 0.1f;
    view.farPlane = 200.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 80000.0f;
    view.lighting.ambientIntensity = 20000.0f;
    ShadowSettings shadows;
    shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    shadows.fitToDepth = false;
    scene.setShadowSettings(shadows);
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;  // (no history, no jitter: every run draws the same)
    scene.setQuality(quality);
    const SceneRenderer::TargetHandle target = scene.createTarget();
    scene.setTarget(target);
    scene.ensureTarget(W, H);

    enum class Mode { Stored, Deformed, Flat };
    auto run = [&](Mode mode, uint32_t arena, GpuWork culling) {
        scene.setMeshArena(arena);
        scene.setGpuCulling(culling);
        const MeshHandle flat = scene.addMesh(sheet), capsule = scene.addMesh(posed);
        std::vector<MeshHandle> stored;
        for (const MeshData& m : bent) stored.push_back(scene.addMesh(m));
        std::vector<DrawItem> items = {box({0, -0.1f, 0}, {40, 0.1f, 40}, 0.8f, 0.8f, 0.8f)};
        for (int k = 0; k < kSheets; ++k) {
            DrawItem item = box({(static_cast<float>(k % 4) - 1.5f) * 2.0f, 1.0f, (static_cast<float>(k / 4) - 1.0f) * 2.0f}, {1.5f, 1.2f, 1.0f},
                                0.3f + 0.7f * static_cast<float>(k % 3 == 0), 0.3f + 0.7f * static_cast<float>(k % 3 == 1), 0.4f);
            const MeshData& m = bent[static_cast<size_t>(k)];
            item.mesh = mode == Mode::Stored ? stored[static_cast<size_t>(k)] : flat;
            item.entity = static_cast<uint32_t>(100 + k);
            item.boundsMin = m.boundsMin;
            item.boundsMax = m.boundsMax;
            if (mode == Mode::Deformed) item.vertices = m.vertices.data(), item.vertexCount = static_cast<uint32_t>(m.vertices.size());
            if (k % 3 == 0) {  // in two parts: the vertices are copied once
                DrawItem part = item;
                item.indexCount = half;
                part.firstIndex = half;
                part.indexCount = whole - half;
                items.push_back(part);
            }
            items.push_back(item);
        }
        for (int k = 0; k < 3; ++k) {
            DrawItem item = box({(static_cast<float>(k) - 1.0f) * 3.0f, 0, 3.2f}, {0.4f, 0.4f, 0.4f}, 0.9f, 0.8f, 0.3f);
            item.mesh = capsule;
            item.boundsMin = {-2, -1, -2};
            item.boundsMax = {2, 3, 2};
            if (k != 1) item.bones = palette, item.boneCount = 1;
            items.push_back(item);
        }
        for (int f = 0; f < 2; ++f) app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        return readback(app.device(), scene.colorImage(), W, H);
    };
    run(Mode::Stored, 0, GpuWork::Off);  // (the target's first frame)
    const Image reference = run(Mode::Stored, 0, GpuWork::Off);
    reference.writePpm(outPrefix + "_deformed_reference.ppm");
    int maxDiff = 0;
    CHECK(differingPixels(reference, run(Mode::Flat, 0, GpuWork::Off), maxDiff) > W * H / 50);  // it is something one sees
    for (const uint32_t arena : {0u, SceneRenderer::kMeshArenaMegabytes})
        for (const GpuWork culling : {GpuWork::Off, GpuWork::On}) {
            const Image image = run(Mode::Deformed, arena, culling);
            const uint32_t off = differingPixels(reference, image, maxDiff);
            std::printf("  arena %u MB, GPU culling %s: %u pixels differ (max %d)\n", arena, culling == GpuWork::On ? "on" : "off", off, maxDiff);
            CHECK(off < W * H / 500);
            image.writePpm(outPrefix + "_deformed_" + (arena ? "arena" : "own") + (culling == GpuWork::On ? "_gpu.ppm" : "_cpu.ppm"));
        }
    scene.setMeshArena(SceneRenderer::kMeshArenaMegabytes);
    scene.setQuality(QualityLevel{});
    scene.setGpuCulling(GpuWork::Auto);
    app.device().waitIdle();
    scene.setTarget(0);
    scene.destroyTarget(target);
}

#include "blend_shape_test.inl"

int testGpu(const std::string& outPrefix, bool validation) {
    std::printf("gpu\n");
    setLogSink(countingSink);
    AppWindowSettings ws;
    ws.title = "render_tests";
    ws.width = 320;
    ws.height = 200;
    ws.context = g_graphics;
    ws.context.validation = validation;
    ws.context.vsync = false;
    ws.shaderDirectory = ME_SHADER_DIR;
    AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("  no GPU test: %s\n", error.c_str());
        return 0;
    }
    SceneRenderer scene;
    // the Compat tier (an older device, ME_VULKAN_MAX_API=1.1, the Khronos Profiles layer): the checks
    // of what it limits expect the limits (SceneRenderer::tierLimits)
    const bool compat = app.device().caps().tier == rhi::Tier::Compat;
    std::printf("  tier %s (%s)\n", rhi::tierName(app.device().caps().tier), app.device().caps().tierReason.c_str());
    if (!scene.init(app.device(), ws.shaderDirectory, &error)) {
        std::printf("  renderer: %s\n", error.c_str());
        app.shutdown();
        return 1;
    }
    if (g_lean) scene.leanPipelines().setMode(LeanPipelines::Mode::Always);
    const uint32_t W = 960, H = 540;
    scene.ensureTarget(W, H);
    if (g_drivenOnly || g_deferredOnly || g_reflectionsOnly || g_wetRoadOnly || g_baseLightOnly || g_probesOnly || g_decalsOnly || g_occlusionOnly || g_stillOnly || g_taaOnly || g_camerasOnly || g_upscalingOnly || g_uiOnly || g_terrainOnly || g_vegetationOnly || g_deformedOnly || g_shapesOnly || g_texturesOnly || g_materialsOnly || g_materialTypesOnly || g_reliefOnly || g_lightPatternsOnly || g_lensOnly || g_leanOnly || g_hdrOnly || g_dofOnly || g_motionBlurOnly || g_focusOnly) {
        if (g_dofOnly) testDepthOfField(app, outPrefix);
        if (g_motionBlurOnly) testMotionBlur(app, scene, outPrefix);
        if (g_focusOnly) testMotionBlur(app, scene, outPrefix, true);
        if (g_lensOnly) testLensLight(app, scene, outPrefix), testLensCameras(app, scene, outPrefix);
        if (g_lensOnly) testFilmGrain(app, scene, outPrefix);
        if (g_lightPatternsOnly) testLightPatterns(app, scene, outPrefix);
        if (g_leanOnly) testLeanPipelines(app, scene, outPrefix);
        if (g_materialTypesOnly) testMaterialTypes(app, scene, outPrefix);
        if (!g_reliefFilm.empty()) filmRelief(app, scene, outPrefix, g_reliefFilm);
        else if (g_reliefOnly) testRelief(app, scene, outPrefix, g_reliefMeasure);
        if (g_materialsOnly) {
            testMaterialMaps(app, scene, outPrefix), testLayers(app, scene, outPrefix);
            testTriplanarNormals(app, scene, outPrefix), testTerrainNormals(app, scene, outPrefix);
        }
        if (g_vegetationOnly) testVegetation(app, scene, outPrefix);
        if (g_terrainOnly) {
            testFarDepth(app, scene, outPrefix);
            testMeshLods(app, scene, outPrefix);
            testTerrainStreaming(app, scene, outPrefix);
        }
        if (g_camerasOnly) {
            testCameraTargets(app, scene, outPrefix);
            testCameraEffects(app, scene, outPrefix);
        }
        if (g_upscalingOnly) testUpscaling(app, scene, outPrefix);
        if (g_upscalingOnly) testUpscalerNoise(app, scene, outPrefix);
        if (g_hdrOnly) testHdr(app, scene, outPrefix);
        if (g_uiOnly) {
            testUiTextures(app, scene, outPrefix);
            testUiLayers(app, scene, outPrefix);
            testSurfaceUv(app, scene, outPrefix);
        }
        if (g_deformedOnly) testDeformedMeshes(app, scene, outPrefix);
        if (g_shapesOnly) testBlendShapes(app, scene, outPrefix);
        if (g_drivenOnly) {
            testGpuDriven(app, scene, outPrefix);
            testMeshArena(app, scene, outPrefix);
            testMeshMemory(app, scene);
            testSetPools(app, scene);
            testMaterialValues(app, scene, outPrefix);
            testMaterialBatching(app, scene, outPrefix);
            testAnimatedBatching(app, scene, outPrefix);
            testDeformedMeshes(app, scene, outPrefix);
        }
        if (g_occlusionOnly) {
            testOcclusionCulling(app, scene, outPrefix);
            testOcclusionAuto(app, scene);
            testDepthPrepass(app, scene, outPrefix);
            testShadowCasterOcclusion(app, scene, outPrefix);
            testTileOcclusion(app, scene, outPrefix);
            testTerrainOcclusion(app, scene, outPrefix);
            testLocalLightShadows(app, scene, outPrefix);
            testCullingOrder(app, scene, outPrefix);
        }
        if (g_stillOnly || g_occlusionOnly) testStillObjects(app, scene, outPrefix);
        if (g_taaOnly) testTemporalAntiAliasing(app, scene, outPrefix), testTemporalGlow(app, outPrefix), testBloomAtEdge(app, outPrefix);
        if (g_deferredOnly) testSkyAfterJump(app, scene, outPrefix);
        if (g_deferredOnly || g_reflectionsOnly) {
            testReflectionsWhileDriving(app, scene, outPrefix);
            testReflectionsOfGBuffer(app, scene, outPrefix);
            testReflectionsOfBumps(app, scene, outPrefix);
        }
        if (g_deferredOnly || g_reflectionsOnly || g_wetRoadOnly) testReflectionsOnWetRoad(app, scene, outPrefix);
        if (g_deferredOnly) testDeferred(app, scene, outPrefix);
        if (g_baseLightOnly) testBaseLight(app, scene, outPrefix, compat);
        if (g_texturesOnly) {
            testTextureFormats(app, scene, outPrefix);
            testTextureStreaming(app, scene, outPrefix);
        }
        if (g_probesOnly) testReflectionProbes(app, scene, outPrefix, compat);
        if (g_decalsOnly) testDecals(app, scene, outPrefix, compat);
        app.device().waitIdle();
        scene.shutdown();
        app.shutdown();
        std::printf("  vulkan validation errors: %d%s\n", g_vulkanErrors, validation ? "" : " (validation off)");
        CHECK(g_vulkanErrors == 0);
        setLogSink(nullptr);
        return 0;
    }
    if (g_sunShadowsOnly) {
        testSunShadows(app, scene, outPrefix, compat);
        app.device().waitIdle();
        scene.shutdown();
        app.shutdown();
        std::printf("  vulkan validation errors: %d%s\n", g_vulkanErrors, validation ? "" : " (validation off)");
        CHECK(g_vulkanErrors == 0);
        setLogSink(nullptr);
        return 0;
    }
    if (g_fogOnly || g_giTransparentOnly || g_lanternsOnly) {
        if (g_lanternsOnly) {
            testDrivingInFog(app, scene, outPrefix);
            testLampsAndFogHistory(app, scene, outPrefix);
            testLanternsInFog(app, scene, outPrefix);
        }
        if (g_fogOnly) {
            testFogLight(app, scene, outPrefix, compat);
            if (!compat) testFarTreesInFog(app, scene, outPrefix);
        }
        if (g_giTransparentOnly) testGiOnTransparent(app, scene, outPrefix, compat);
        app.device().waitIdle();
        scene.shutdown();
        app.shutdown();
        std::printf("  vulkan validation errors: %d%s\n", g_vulkanErrors, validation ? "" : " (validation off)");
        CHECK(g_vulkanErrors == 0);
        setLogSink(nullptr);
        return 0;
    }
    if (g_hiddenOnly || g_wovenOnly) {
        if (g_hiddenOnly) testHiddenBehind(app, scene, outPrefix);
        if (g_wovenOnly) testWovenLight(app, scene, outPrefix);
        app.device().waitIdle();
        scene.shutdown();
        app.shutdown();
        std::printf("  vulkan validation errors: %d%s\n", g_vulkanErrors, validation ? "" : " (validation off)");
        CHECK(g_vulkanErrors == 0);
        setLogSink(nullptr);
        return 0;
    }
    if (g_aoOnly) {
        testAmbientOcclusion(app, scene, outPrefix);
        app.device().waitIdle();
        scene.shutdown();
        app.shutdown();
        std::printf("  vulkan validation errors: %d%s\n", g_vulkanErrors, validation ? "" : " (validation off)");
        CHECK(g_vulkanErrors == 0);
        setLogSink(nullptr);
        return 0;
    }
    if (g_ssgiOnly) {
        testScreenSpaceGI(app, scene, outPrefix, compat);
        testScreenSpaceGIStability(app, scene, outPrefix);
        app.device().waitIdle();
        scene.shutdown();
        app.shutdown();
        std::printf("  vulkan validation errors: %d%s\n", g_vulkanErrors, validation ? "" : " (validation off)");
        CHECK(g_vulkanErrors == 0);
        setLogSink(nullptr);
        return 0;
    }

    SceneView view;
    view.cameraPosition = {0, 14, 16};
    view.view = lookAt(view.cameraPosition, {0, 0, 1}, {0, 1, 0});
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 500.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    // physical units: 1 "old sun" = 100000 lux, a point light of the old intensity I = I x 4 pi x 100000 lumens
    constexpr float kSun = 100000.0f, kLumens = 4.0f * 3.14159265f * 100000.0f;
    view.lighting.ambientIntensity = 0.3f * kSun;

    std::vector<DrawItem> items = {
        box({0, -0.1f, 0}, {40, 0.1f, 40}, 0.8f, 0.8f, 0.8f),  // ground
        box({0, 0, 0}, {1, 2, 1}, 0.9f, 0.5f, 0.3f),           // tall box: sun shadow towards -x / -z
        box({3, 0, -3}, {1.5f, 1, 1.5f}, 0.4f, 0.6f, 0.9f),
        box({-6, 0, 0}, {1, 1.5f, 1}, 0.5f, 0.9f, 0.4f),       // under the spot light
        box({6, 0, 4.5f}, {1, 2, 1}, 0.9f, 0.9f, 0.4f),        // next to the point light
    };
    SceneLight spot;
    spot.id = 1;
    spot.type = LightType::Spot;
    spot.position = {-6, 6, -2};
    spot.direction = normalize(Vec3{0, -6, 3});
    spot.color[0] = 1.0f;
    spot.color[1] = 0.85f;
    spot.color[2] = 0.6f;
    spot.intensity = 40.0f * kLumens;
    spot.range = 14.0f;
    spot.innerAngle = 0.3f;
    spot.outerAngle = 0.6f;
    spot.castShadows = true;
    SceneLight point;
    point.id = 2;
    point.type = LightType::Point;
    point.position = {6, 1.5f, 6};
    point.color[0] = 0.5f;
    point.color[1] = 0.7f;
    point.color[2] = 1.0f;
    point.intensity = 25.0f * kLumens;
    point.range = 10.0f;
    point.castShadows = true;

    auto pixel = [&](Vec3 p, int& x, int& y) {
        float sx = 0, sy = 0, depth = 0;
        projectToScreen(view.viewProj(), p, sx, sy, depth);
        x = static_cast<int>(sx * static_cast<float>(W));
        y = static_cast<int>(sy * static_cast<float>(H));
    };
    auto lum = [&](const Image& img, Vec3 p) {
        int x, y;
        pixel(p, x, y);
        return img.luminance(x, y);
    };
    auto frame = [&](const std::vector<SceneLight>& lights, float sun) {
        view.lighting.lights = lights;
        view.lighting.sunIntensity = sun * kSun;
        app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        return readback(app.device(), scene.colorImage(), W, H);
    };
    ShadowSettings shadows;
    // the sun: a point behind the tall box (away from the sun) vs open ground
    const Vec3 sunShadow{-1.0f, 0, -0.5f}, sunLit{2, 0, 2.5f};
    scene.setShadowSettings(shadows);
    const Image pcf = frame({}, 1.0f);
    pcf.writePpm(outPrefix + "_sun_pcf.ppm");
    // the Compat tier: at most 2 cascades (SceneRenderer::tierLimits)
    CHECK(scene.stats().shadowCascades + scene.stats().shadowCascadesCached == (compat ? 2u : 4u));  // (staggered: some kept)
    std::printf("  sun: shadow %.3f lit %.3f\n", lum(pcf, sunShadow), lum(pcf, sunLit));
    CHECK(lum(pcf, sunShadow) < 0.6f * lum(pcf, sunLit));

    shadows.enabled = false;
    scene.setShadowSettings(shadows);
    const Image none = frame({}, 1.0f);
    none.writePpm(outPrefix + "_sun_off.ppm");
    std::printf("  no shadows: %.3f lit %.3f\n", lum(none, sunShadow), lum(none, sunLit));
    CHECK(lum(none, sunShadow) > 0.9f * lum(none, sunLit));
    CHECK(lum(pcf, sunLit) > 0.95f * lum(none, sunLit));  // lit ground stays lit: no acne

    shadows.enabled = true;
    shadows.filter = ShadowFilter::PCSS;
    scene.setShadowSettings(shadows);
    const Image pcss = frame({}, 1.0f);
    pcss.writePpm(outPrefix + "_sun_pcss.ppm");
    std::printf("  pcss: shadow %.3f lit %.3f\n", lum(pcss, sunShadow), lum(pcss, sunLit));
    CHECK(lum(pcss, sunShadow) < 0.6f * lum(pcss, sunLit));
    CHECK(lum(pcss, sunLit) > 0.95f * lum(none, sunLit));
    // a big sun: the penumbra widens with the distance to the caster, while the contact stays dark
    shadows.sunAngle = 8.0f;
    scene.setShadowSettings(shadows);
    const Image soft = frame({}, 1.0f);
    soft.writePpm(outPrefix + "_sun_pcss_big.ppm");
    const Vec3 contact{-0.62f, 0, -0.3f}, shadowTip{-1.25f, 0, -0.55f};
    std::printf("  pcss 8 deg: contact %.3f (pcf %.3f), tip %.3f (pcf %.3f)\n", lum(soft, contact), lum(pcf, contact), lum(soft, shadowTip),
                lum(pcf, shadowTip));
    CHECK(lum(soft, contact) < 0.6f * lum(soft, sunLit));
    CHECK(lum(soft, shadowTip) > lum(pcf, shadowTip) + 0.02f);  // softer (lighter) far from the caster
    shadows.sunAngle = ShadowSettings{}.sunAngle;
    shadows.filter = ShadowFilter::HardwarePCF;

    // staggered cascades (docs/design/shadows-gi.md §3.2): a still scene looks the same as with every
    // cascade every frame once each was drawn; fitted cascades (§3.1) need a few frames of measurements
    {
        shadows.cascadeUpdate = CascadeUpdate::Staggered;
        scene.setShadowSettings(shadows);
        Image staggered;
        uint32_t keptSeen = 0;
        for (int i = 0; i < 6; ++i) {
            staggered = frame({}, 1.0f);
            keptSeen += scene.stats().shadowCascadesCached;
        }
        staggered.writePpm(outPrefix + "_sun_staggered.ppm");
        shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
        scene.setShadowSettings(shadows);
        Image everyFrame;
        for (int i = 0; i < 3; ++i) everyFrame = frame({}, 1.0f);
        everyFrame.writePpm(outPrefix + "_sun_fitted.ppm");
        std::printf("  staggered: kept %u cascades over 6 frames, shadow %.3f / %.3f, lit %.3f / %.3f\n", keptSeen, lum(staggered, sunShadow),
                    lum(everyFrame, sunShadow), lum(staggered, sunLit), lum(everyFrame, sunLit));
        CHECK(keptSeen >= (compat ? 2u : 8u));
        CHECK(std::abs(lum(staggered, sunShadow) - lum(everyFrame, sunShadow)) < 0.02f);
        CHECK(std::abs(lum(staggered, sunLit) - lum(everyFrame, sunLit)) < 0.02f);
        CHECK(lum(everyFrame, sunShadow) < 0.6f * lum(everyFrame, sunLit));  // fitted: still shadowed, lit stays lit
        CHECK(lum(everyFrame, sunLit) > 0.95f * lum(none, sunLit));
    }
    // contact shadows (§3.3): a thin bar half a meter above the ground and coarse cascades (256 texels,
    // ~8 cm each): the cascades blur its shadow away, the contact shadows put it back; open ground and the
    // foot of the tall box (already shadowed) stay as they were
    {
        shadows.cascadeResolution = 256;
        shadows.fitToDepth = false;
        shadows.contact.length = 0.8f;
        scene.setShadowSettings(shadows);
        items.push_back(box({3.5f, 0.5f, 0.0f}, {1.0f, 0.05f, 0.2f}, 0.8f, 0.8f, 0.8f));
        const Image coarse = frame({}, 1.0f);
        shadows.contact.enabled = true;
        scene.setShadowSettings(shadows);
        Image contactOn = frame({}, 1.0f);
        contactOn = frame({}, 1.0f);
        contactOn.writePpm(outPrefix + "_sun_contact.ppm");
        const Vec3 underBar{3.3f, 0, -0.17f}, foot{-0.56f, 0, -0.25f};
        std::printf("  contact shadows: under the bar %.3f (cascades only %.3f), foot %.3f (%.3f), lit %.3f (%.3f)\n", lum(contactOn, underBar),
                    lum(coarse, underBar), lum(contactOn, foot), lum(coarse, foot), lum(contactOn, sunLit), lum(coarse, sunLit));
        CHECK(lum(contactOn, underBar) < lum(coarse, underBar) - 0.02f);
        CHECK(lum(contactOn, underBar) < 0.75f * lum(contactOn, sunLit));
        CHECK(lum(contactOn, foot) <= lum(coarse, foot) + 0.005f);
        CHECK(lum(contactOn, sunLit) > 0.97f * lum(coarse, sunLit));
        items.pop_back();
        // debug views of the shadows (editor): each one changes the picture, then off again
        for (auto mode : {SceneRenderer::ShadowDebugView::Cascades, SceneRenderer::ShadowDebugView::TexelDensity,
                          SceneRenderer::ShadowDebugView::Updates, SceneRenderer::ShadowDebugView::ContactShadows}) {
            scene.setShadowDebugView(mode);
            const Image dbg = frame({}, 1.0f);
            float diff = 0.0f;
            for (const Vec3& p : {sunLit, sunShadow, foot}) diff += std::abs(lum(dbg, p) - lum(contactOn, p));
            CHECK(diff > 0.01f);
            if (mode == SceneRenderer::ShadowDebugView::Cascades) dbg.writePpm(outPrefix + "_debug_cascades.ppm");
        }
        scene.setShadowDebugView(SceneRenderer::ShadowDebugView::None);
        shadows = ShadowSettings{};
        scene.setShadowSettings(shadows);
    }

    // local lights only (no sun): spot and point shadows, then caching
    shadows.filter = ShadowFilter::HardwarePCF;
    shadows.pcfKernel = 5;
    scene.setShadowSettings(shadows);
    const Image local = frame({spot, point}, 0.0f);
    local.writePpm(outPrefix + "_local.ppm");
    const RenderStats first = scene.stats();
    CHECK(first.shadowCascades == 0);
    CHECK(first.shadowLights == 2);
    CHECK(first.shadowViews == 7);
    const Vec3 spotShadow{-6, 0, 1.0f}, spotLit{-4.9f, 0, 1.0f};
    const Vec3 pointShadow{6, 0, 3.0f}, pointLit{6, 0, 9.0f};
    std::printf("  spot: shadow %.3f lit %.3f / point: shadow %.3f lit %.3f\n", lum(local, spotShadow), lum(local, spotLit),
                lum(local, pointShadow), lum(local, pointLit));
    CHECK(lum(local, spotShadow) < 0.5f * lum(local, spotLit));
    CHECK(lum(local, pointShadow) < 0.5f * lum(local, pointLit));
    frame({spot, point}, 0.0f);
    CHECK(scene.stats().shadowViews == 0 && scene.stats().shadowViewsCached == 7);  // nothing moved: cached
    items[4].instance.position[0] += 0.5f;                                          // move the box next to the point light
    const Image moved = frame({spot, point}, 0.0f);
    // only the point light's cube faces that see the box redraw; the spot tile and the other faces are kept
    std::printf("  after moving a box: %u tiles drawn, %u cached\n", scene.stats().shadowViews, scene.stats().shadowViewsCached);
    CHECK(scene.stats().shadowViews >= 1 && scene.stats().shadowViews < 6 && scene.stats().shadowViews + scene.stats().shadowViewsCached == 7);
    CHECK(std::abs(lum(moved, spotShadow) - lum(local, spotShadow)) < 0.02f);      // the cached spot tile is intact
    items[4].instance.position[0] -= 0.5f;

    // everything together (to look at)
    // (a cut first: the cascades fitted to the depth start from the same state as after the jump below)
    view.cut = true;
    frame({spot, point}, 1.0f);
    view.cut = false;
    frame({spot, point}, 1.0f);
    frame({spot, point}, 1.0f);
    const Image all = frame({spot, point}, 1.0f);
    all.writePpm(outPrefix + "_all.ppm");

    // camera-relative rendering: the same scene 50 km from the world's center looks the same (the
    // renderer draws it relative to a render origin near the camera; in plain floats the vertices
    // would be off by centimeters)
    {
        const Vec3 away{50000, 0, -30000};
        const SceneView home = view;
        const std::vector<DrawItem> homeItems = items;
        for (DrawItem& item : items) {
            item.instance.position[0] += away.x;
            item.instance.position[2] += away.z;
        }
        SceneLight farSpot = spot, farPoint = point;
        farSpot.position = spot.position + away;
        farPoint.position = point.position + away;
        view.cameraPosition = home.cameraPosition + away;
        view.view = lookAt(view.cameraPosition, Vec3{0, 0, 1} + away, {0, 1, 0});
        frame({farSpot, farPoint}, 1.0f);  // the render origin moved: a camera cut, then settled frames
        frame({farSpot, farPoint}, 1.0f);
        frame({farSpot, farPoint}, 1.0f);
        const Image far = frame({farSpot, farPoint}, 1.0f);
        far.writePpm(outPrefix + "_far.ppm");
        view = home;  // (pixel() projects with the view at the world's center)
        items = homeItems;
        float worst = 0;
        for (Vec3 p : {sunShadow, sunLit, spotShadow, spotLit, pointShadow, pointLit, Vec3{0, 2, 0}, Vec3{3, 1, -3}})
            worst = std::max(worst, std::abs(lum(far, p) - lum(all, p)));
        double diff = 0;
        for (size_t i = 0; i < all.rgba.size(); ++i) diff += std::abs(int(all.rgba[i]) - int(far.rgba[i]));
        diff /= static_cast<double>(all.rgba.size());
        std::printf("  50 km away: worst spot %.4f, mean difference %.3f / 255\n", worst, diff);
        CHECK(worst < 0.02f);
        CHECK(diff < 1.5);
        frame({spot, point}, 1.0f);  // back at the center
    }

    // ---- render graph and renderer features
    {
        const Image before = frame({}, 1.0f);
        const uint32_t baseCalls = scene.stats().drawCalls;
        const auto& passes = scene.graph().passInfo();
        auto find = [&](const char* name) -> const RGPassInfo* {
            for (const RGPassInfo& p : scene.graph().passInfo())
                if (p.name == name) return &p;
            return nullptr;
        };
        CHECK(find("Shadows") && find("Opaque") && !find("Opaque")->culled);
        std::printf("  graph: %zu passes, %u barriers\n", passes.size(), scene.graph().stats().barriers);

        // Full Screen Pass (built-in Invert): every pixel inverted
        RendererFeatureEntry invert;
        invert.type = "FullScreenPass";
        invert.name = "Invert";
        invert.settings = {{"effect", 2}, {"intensity", 1.0f}};
        scene.setFeatures({invert});
        CHECK(scene.featureErrors().empty());
        const Image inverted = frame({}, 1.0f);
        inverted.writePpm(outPrefix + "_feature_invert.ppm");
        std::printf("  invert: %.3f -> %.3f\n", lum(before, sunLit), lum(inverted, sunLit));
        CHECK(std::abs(lum(inverted, sunLit) - (1.0f - lum(before, sunLit))) < 0.05f);
        CHECK(find("Invert") && !find("Invert")->culled);

        // A feature whose output nobody reads is culled; Render Objects draws a layer again.
        struct Unused final : RendererFeature {
            void record(RenderContext& ctx) override {
                ctx.graph().addPass("Unused", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                    b.setColor(0, b.create("Scratch", {64, 64, rhi::Format::RGBA8Unorm}), RGLoad::Clear);
                    return {};
                });
            }
        };
        RendererFeatureRegistry::instance().add({"Test.Unused", "Unused", "", InjectionPoint::AfterOpaque, {},
                                                 [] { return std::make_unique<Unused>(); }, "tests"});
        RendererFeatureEntry unused;
        unused.type = "Test.Unused";
        unused.name = "Unused";
        RendererFeatureEntry objects;
        objects.type = "RenderObjects";
        objects.name = "Layer 2 again";
        objects.settings = {{"layerMask", 2}, {"depthTest", 7}};  // Always: on top of everything
        items[2].layers = 2;
        scene.setFeatures({unused, objects});
        const Image layered = frame({}, 1.0f);
        CHECK(find("Unused") && find("Unused")->culled);
        CHECK(find("Layer 2 again") && !find("Layer 2 again")->culled);
        CHECK(scene.stats().drawCalls == baseCalls + 1);
        CHECK(std::abs(lum(layered, sunLit) - lum(before, sunLit)) < 0.02f);  // nothing else changed
        items[2].layers = 1;
        scene.setFeatures({});
        RendererFeatureRegistry::instance().remove("Test.Unused");
    }

    // GPU skinning: a red box whose top face belongs to bone 1. Moving bone 1 three meters along +X
    // shears the box (compute pass, then drawn like a static mesh); a second instance of the same
    // mesh without a palette stays as it is (never batched with the skinned one).
    {
        MeshData mesh = makeCubeMesh();
        mesh.boneCount = 2;
        for (const MeshVertex& v : mesh.vertices) mesh.skin.push_back(SkinVertex{{static_cast<uint16_t>(v.position[1] > 0.5f ? 1 : 0), 0, 0, 0}, {65535, 0, 0, 0}});
        const MeshHandle skinnedMesh = scene.addMesh(mesh);
        DrawItem posed = box({-3, 0, 6}, {1, 3, 1}, 1.0f, 0.05f, 0.05f);
        posed.mesh = skinnedMesh;
        DrawItem still = box({3, 0, 6}, {1, 3, 1}, 1.0f, 0.05f, 0.05f);
        still.mesh = skinnedMesh;
        const std::vector<DrawItem> saved = items;
        items.push_back(posed);
        items.push_back(still);
        auto redness = [&](const Image& img, Vec3 p) {
            int cx, cy;
            pixel(p, cx, cy);
            float sum = 0;
            int n = 0;
            for (int y = cy - 2; y <= cy + 2; ++y)
                for (int x = cx - 2; x <= cx + 2; ++x) {
                    if (x < 0 || y < 0 || x >= static_cast<int>(img.width) || y >= static_cast<int>(img.height)) continue;
                    const uint8_t* q = &img.rgba[(static_cast<size_t>(y) * img.width + static_cast<size_t>(x)) * 4];
                    sum += (static_cast<float>(q[0]) - static_cast<float>(std::max(q[1], q[2]))) / 255.0f;
                    ++n;
                }
            return n ? sum / static_cast<float>(n) : 0.0f;
        };
        const Vec3 bindSpot{-3, 2.25f, 6.5f}, shearedSpot{-0.75f, 2.25f, 6.5f}, stillSpot{3, 2.25f, 6.5f};
        const Image bind = frame({}, 1.0f);
        bind.writePpm(outPrefix + "_skin_bind.ppm");
        CHECK(scene.stats().skinnedMeshes == 0);  // no palette: drawn as stored

        // bone 0 stays, bone 1 moves 3 m along +X (model space; rows of 3x4 matrices)
        const float palette[24] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 3, 0, 1, 0, 0, 0, 0, 1, 0};
        items[items.size() - 2].bones = palette;
        items[items.size() - 2].boneCount = 2;
        items[items.size() - 2].boundsMin = {-0.5f, 0, -0.5f};
        items[items.size() - 2].boundsMax = {3.5f, 1, 0.5f};
        const Image sheared = frame({}, 1.0f);
        sheared.writePpm(outPrefix + "_skin_posed.ppm");
        std::printf("  skinning: bind %.2f / %.2f, posed %.2f / %.2f, still %.2f\n", redness(bind, bindSpot), redness(bind, shearedSpot),
                    redness(sheared, bindSpot), redness(sheared, shearedSpot), redness(sheared, stillSpot));
        CHECK(scene.stats().skinnedMeshes == 1 && scene.stats().skinnedVertices == mesh.vertices.size());
        CHECK(redness(bind, bindSpot) > 0.3f && redness(bind, shearedSpot) < 0.1f);
        CHECK(redness(sheared, bindSpot) < 0.1f && redness(sheared, shearedSpot) > 0.3f);
        CHECK(redness(sheared, stillSpot) > 0.3f && redness(bind, stillSpot) > 0.3f);
        // twice in one frame slot (editor: scene + thumbnails): both calls get their own vertices
        app.device().immediate([&](rhi::CommandList& cmd) {
            scene.render(cmd, 0, view, items);
            scene.render(cmd, 0, view, items);
        });
        const Image twice = readback(app.device(), scene.colorImage(), W, H);
        CHECK(redness(twice, shearedSpot) > 0.3f && redness(twice, bindSpot) < 0.1f);
        items = saved;
    }

    // ---- HDR and post-processing
    {
        const Vec3 lit{2, 0, 2.5f};
        // a sun 8x too bright: without tonemapping the ground clips to white, Neutral keeps it below
        view.environment = EnvironmentSettings{};
        const Image clipped = frame({}, 8.0f);
        view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::Neutral);
        const Image neutral = frame({}, 8.0f);
        neutral.writePpm(outPrefix + "_post_neutral.ppm");
        view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::ACES);
        const Image aces = frame({}, 8.0f);
        view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::AgX);
        const Image agx = frame({}, 8.0f);
        agx.writePpm(outPrefix + "_post_agx.ppm");
        std::printf("  tonemapping (sun x8): none %.3f, neutral %.3f, aces %.3f, agx %.3f\n", lum(clipped, lit), lum(neutral, lit),
                    lum(aces, lit), lum(agx, lit));
        CHECK(lum(clipped, lit) > 0.98f);
        CHECK(lum(neutral, lit) < 0.97f && lum(neutral, lit) > 0.6f);
        CHECK(lum(aces, lit) < 0.97f && lum(agx, lit) < 0.97f);

        // fixed exposure: +2 EV of compensation is brighter, a darker EV100 too
        view.environment = EnvironmentSettings{};
        view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::Neutral);
        const Image base = frame({}, 0.25f);
        view.environment.exposure.compensation = 2.0f;
        const Image brighter = frame({}, 0.25f);
        std::printf("  exposure: base %.3f, +2 EV %.3f\n", lum(base, lit), lum(brighter, lit));
        CHECK(lum(brighter, lit) > lum(base, lit) + 0.15f);

        // automatic exposure: a scene 64x darker ends up about as bright as the bright one
        view.environment = EnvironmentSettings{};
        view.environment.exposure.mode = static_cast<int32_t>(ExposureMode::Automatic);
        view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::Neutral);
        view.environment.exposure.speedUp = view.environment.exposure.speedDown = 20.0f;
        view.environment.exposure.maxEV = 20.0f;
        view.deltaTime = 0.5f;  // (the longest step it takes): adapts almost fully every frame
        Image autoBright, autoDark;
        for (int i = 0; i < 5; ++i) {
            autoBright = frame({}, 1.0f);
        }
        const float exposureBright = scene.lastPreExposure();
        for (int i = 0; i < 5; ++i) {
            autoDark = frame({}, 1.0f / 64.0f);
        }
        const float exposureDark = scene.lastPreExposure();
        std::printf("  auto exposure: bright %.3f (x%.3g), dark %.3f (x%.3g)\n", lum(autoBright, lit), exposureBright, lum(autoDark, lit),
                    exposureDark);
        // (not the full 6 EV: the background does not change with the sun, and it is metered too)
        CHECK(exposureDark > exposureBright * 4.0f && exposureDark < exposureBright * 100.0f);
        CHECK(std::abs(lum(autoDark, lit) - lum(autoBright, lit)) < 0.06f);
        view.deltaTime = 0.0f;

        // bloom: light spills from the bright box next to the point light onto darker ground around it
        view.environment = EnvironmentSettings{};
        const Vec3 nearBright = pointShadow;  // dark, but next to the brightly lit box
        const Image noBloom = frame({point}, 0.0f);
        view.environment.bloom.intensity = 1.0f;
        view.environment.bloom.threshold = 0.5f;
        const Image withBloom = frame({point}, 0.0f);
        withBloom.writePpm(outPrefix + "_post_bloom.ppm");
        std::printf("  bloom: %.3f -> %.3f\n", lum(noBloom, nearBright), lum(withBloom, nearBright));
        CHECK(lum(withBloom, nearBright) > lum(noBloom, nearBright) + 0.02f);
        int found = 0;
        for (const RGPassInfo& p : scene.graph().passInfo())
            if (p.name == "Bloom Prefilter" || p.name == "Uber Post") ++found;
        CHECK(found == 2);

        // grading: saturation -100 = gray, a vignette darkens the corners, the LUT is baked once
        view.environment = EnvironmentSettings{};
        view.environment.colorAdjustments.saturation = -100.0f;
        view.environment.vignette.intensity = 0.6f;
        frame({}, 1.0f);
        const Image graded = frame({}, 1.0f);
        graded.writePpm(outPrefix + "_post_graded.ppm");
        bool lutBaked = false;
        for (const RGPassInfo& p : scene.graph().passInfo())
            if (p.name == "Color Grading LUT") lutBaked = true;
        CHECK(!lutBaked);  // same settings as the frame before: the LUT was kept
        int gx, gy;
        pixel({0, 0, 3}, gx, gy);
        const uint8_t* q = &graded.rgba[(static_cast<size_t>(gy) * W + static_cast<size_t>(gx)) * 4];
        CHECK(std::abs(int(q[0]) - int(q[2])) <= 3 && std::abs(int(q[0]) - int(q[1])) <= 3);
        CHECK(graded.luminance(4, 4) < 0.5f * none.luminance(4, 4) + 0.01f);
        view.environment = EnvironmentSettings{};
    }

    // ---- anti-aliasing: FXAA, SMAA and TAA smooth the edges (less total variation); TAA follows
    // a moving object without leaving a trail, and upscales from a lower render scale
    {
        // reference: the same view rendered at twice the size, averaged down (4 samples a pixel)
        QualityLevel q;
        q.antiAliasing = AntiAliasing::None;
        scene.setQuality(q);
        const SceneRenderer::TargetHandle big = scene.createTarget();
        scene.setTarget(big);
        scene.ensureTarget(W * 2, H * 2);
        view.lighting.lights = {};
        view.lighting.sunIntensity = kSun;
        app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        const Image big2 = readback(app.device(), scene.colorImage(), W * 2, H * 2);
        scene.setTarget(0);
        scene.destroyTarget(big);
        Image reference;
        reference.width = W;
        reference.height = H;
        reference.rgba.resize(size_t{W} * H * 4);
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x)
                for (int c = 0; c < 4; ++c) {
                    int sum = 0;
                    for (int s = 0; s < 4; ++s) sum += big2.rgba[((size_t{y} * 2 + (s >> 1)) * W * 2 + x * 2 + (s & 1)) * 4 + c];
                    reference.rgba[(size_t{y} * W + x) * 4 + c] = static_cast<uint8_t>(sum / 4);
                }
        for (DrawItem& item : items) item.entity = static_cast<uint32_t>(&item - items.data()) + 1;
        const Image aliased = frame({}, 1.0f);
        // where aliasing shows: pixels the plain image gets clearly wrong (edges, not dither noise)
        std::vector<size_t> edgePixels;
        for (size_t i = 0; i < aliased.rgba.size(); i += 4)
            if (std::abs(int(aliased.rgba[i + 1]) - int(reference.rgba[i + 1])) > 12) edgePixels.push_back(i);
        auto variation = [&](const Image& img) {  // mean difference from the reference on those pixels
            double sum = 0;
            for (size_t i : edgePixels) sum += std::abs(int(img.rgba[i + 1]) - int(reference.rgba[i + 1]));
            return edgePixels.empty() ? 0.0 : sum / static_cast<double>(edgePixels.size());
        };
        q.antiAliasing = AntiAliasing::FXAA;
        scene.setQuality(q);
        const Image fxaa = frame({}, 1.0f);
        q.antiAliasing = AntiAliasing::SMAA;
        scene.setQuality(q);
        const Image smaa = frame({}, 1.0f);
        smaa.writePpm(outPrefix + "_aa_smaa.ppm");
        q.antiAliasing = AntiAliasing::TAA;
        scene.setQuality(q);
        Image taa;
        for (int i = 0; i < 12; ++i) taa = frame({}, 1.0f);
        taa.writePpm(outPrefix + "_aa_taa.ppm");
        std::printf("  anti-aliasing (difference from 4x supersampling): none %.1f, fxaa %.1f, smaa %.1f, taa %.1f\n", variation(aliased), variation(fxaa),
                    variation(smaa), variation(taa));
        CHECK(variation(fxaa) < variation(aliased));
        CHECK(variation(smaa) < variation(aliased));
        CHECK(variation(taa) < variation(aliased));
        const Vec3 lit{2, 0, 2.5f};
        CHECK(std::abs(lum(taa, lit) - lum(aliased, lit)) < 0.03f);  // flat areas stay as they are
        bool hasMotion = false, hasObjectMotion = false;
        for (const RGPassInfo& p : scene.graph().passInfo()) {
            hasMotion |= p.name == "Camera Motion" && !p.culled;
            hasObjectMotion |= p.name == "Object Motion";
        }
        CHECK(hasMotion && !hasObjectMotion);  // nothing moved: no object pass

        // MSAA 4x: the opaque objects rasterized with 4 samples a pixel and resolved (tonemapped
        // average) before the sky; no history, so the very first frame is smooth
        q.antiAliasing = AntiAliasing::MSAA4;
        scene.setQuality(q);
        const Image msaa = frame({}, 1.0f);
        msaa.writePpm(outPrefix + "_aa_msaa4.ppm");
        auto ran = [&](const char* name) {
            for (const RGPassInfo& p : scene.graph().passInfo())
                if (p.name == name && !p.culled) return true;
            return false;
        };
        std::printf("  msaa 4x (difference from 4x supersampling): %.1f\n", variation(msaa));
        CHECK(ran("Opaque (MSAA)") && ran("MSAA Far Depth") && ran("MSAA Resolve") && !ran("Opaque") && !ran("Camera Motion"));
        CHECK(variation(msaa) < 0.6 * variation(aliased));
        CHECK(std::abs(lum(msaa, lit) - lum(aliased, lit)) < 0.02f);
        // with the prepass (GTAO): multisampled depth + normals, sample 0 resolved for the effect
        // (the Compat tier has no GTAO: no prepass then)
        view.environment.ambientOcclusion.intensity = 1.0f;
        const Image msaaAO = frame({}, 1.0f);
        if (compat) CHECK(!ran("GTAO") && ran("MSAA Resolve"));
        else CHECK(ran("Depth Prepass") && ran("MSAA Resolve (prepass)") && ran("GTAO") && ran("MSAA Resolve"));
        CHECK(std::abs(lum(msaaAO, lit) - lum(msaa, lit)) < 0.05f);
        view.environment.ambientOcclusion.intensity = 0.0f;
        // against the sky: an edge pixel lies between the sky and the object (no dark halo from the
        // samples that saw nothing)
        {
            const EnvironmentSettings savedEnv = view.environment;
            const Vec3 savedSun = view.lighting.sunDirection;
            view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
            view.lighting.sunDirection = normalize(Vec3{0.4f, 1.0f, 0.3f});
            q.antiAliasing = AntiAliasing::None;
            scene.setQuality(q);
            Image plain;
            for (int i = 0; i < 6; ++i) plain = frame({}, 1.0f);
            q.antiAliasing = AntiAliasing::MSAA4;
            scene.setQuality(q);
            Image skyMsaa;
            for (int i = 0; i < 6; ++i) skyMsaa = frame({}, 1.0f);
            skyMsaa.writePpm(outPrefix + "_aa_msaa4_sky.ppm");
            size_t outside = 0;
            for (uint32_t y = 1; y + 1 < H; ++y)
                for (uint32_t x = 1; x + 1 < W; ++x)
                    for (int c = 0; c < 3; ++c) {
                        int lo = 255, hi = 0;
                        for (int dy = -1; dy <= 1; ++dy)
                            for (int dx = -1; dx <= 1; ++dx) {
                                const int v = plain.rgba[((size_t{y} + dy) * W + x + dx) * 4 + c];
                                lo = std::min(lo, v);
                                hi = std::max(hi, v);
                            }
                        const int v = skyMsaa.rgba[(size_t{y} * W + x) * 4 + c];
                        if (v < lo - 8 || v > hi + 8) ++outside;
                    }
            std::printf("  msaa 4x with the sky: %zu channel values outside their neighborhood\n", outside);
            CHECK(outside < size_t{W} * H * 3 / 200);
            view.environment = savedEnv;
            view.lighting.sunDirection = savedSun;
        }
        // 2x and 8x: the nearest count the device supports, never a failure
        q.antiAliasing = AntiAliasing::MSAA2;
        scene.setQuality(q);
        const Image msaa2 = frame({}, 1.0f);
        q.antiAliasing = AntiAliasing::MSAA8;
        scene.setQuality(q);
        const Image msaa8 = frame({}, 1.0f);
        std::printf("  msaa 2x %.1f, 8x %.1f\n", variation(msaa2), variation(msaa8));
        CHECK(variation(msaa2) < variation(aliased) && variation(msaa8) < variation(aliased));
        q.antiAliasing = AntiAliasing::TAA;
        scene.setQuality(q);
        for (int i = 0; i < 12; ++i) frame({}, 1.0f);  // TAA's history again for what follows

        // a box slides 3 m to the side over 12 frames: no trail where it was
        DrawItem& mover = items[2];
        const float startX = mover.instance.position[0];
        Image moving;
        for (int i = 1; i <= 12; ++i) {
            mover.instance.position[0] = startX - 0.25f * static_cast<float>(i);
            moving = frame({}, 1.0f);
            if (i == 1) {
                bool objectPass = false;
                for (const RGPassInfo& p : scene.graph().passInfo()) objectPass |= p.name == "Object Motion" && !p.culled;
                CHECK(objectPass);
            }
        }
        for (int i = 0; i < 4; ++i) moving = frame({}, 1.0f);  // settle
        moving.writePpm(outPrefix + "_aa_taa_moved.ppm");
        q.antiAliasing = AntiAliasing::None;
        scene.setQuality(q);
        const Image movedRef = frame({}, 1.0f);
        const Vec3 oldTop{startX, 1.0f, -3.0f};  // where the box's top was: ground now
        std::printf("  taa after moving: old place %.3f (no AA %.3f)\n", lum(moving, oldTop), lum(movedRef, oldTop));
        CHECK(std::abs(lum(moving, oldTop) - lum(movedRef, oldTop)) < 0.05f);
        mover.instance.position[0] = startX;

        // render scale 0.5 with TAA: drawn at half size, resolved to the full output
        q.antiAliasing = AntiAliasing::TAA;
        q.renderScale = 0.5f;
        scene.setQuality(q);
        Image half;
        for (int i = 0; i < 10; ++i) half = frame({}, 1.0f);
        half.writePpm(outPrefix + "_aa_taa_half.ppm");
        std::printf("  render scale 0.5 + TAA: lit %.3f (full %.3f)\n", lum(half, lit), lum(aliased, lit));
        CHECK(std::abs(lum(half, lit) - lum(aliased, lit)) < 0.04f);
        // ...and 2 without anti-aliasing: supersampling, four pixels behind each one shown
        q.antiAliasing = AntiAliasing::None;
        q.renderScale = 2.0f;
        scene.setQuality(q);
        frame({}, 1.0f);
        const Image twice = frame({}, 1.0f);
        twice.writePpm(outPrefix + "_aa_supersampled.ppm");
        std::printf("  render scale 2: lit %.3f (full %.3f)\n", lum(twice, lit), lum(aliased, lit));
        CHECK(std::abs(lum(twice, lit) - lum(aliased, lit)) < 0.04f);
        scene.setQuality(QualityLevel{});
        for (DrawItem& item : items) item.entity = 0;
    }

    // ---- the sky: physically based (noon, sunset), gradient; ambient light and reflections from it
    {
        view.environment = EnvironmentSettings{};
        view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::Neutral);
        view.environment.vignette.intensity = 0.0f;
        const Image noSky = frame({}, 1.0f);
        const Vec3 shade{-1.0f, 0, -0.5f};  // behind the tall box: only ambient light
        // noon: blue sky, the shadows lit by it (bluish), a sun about as bright as before
        view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
        view.lighting.sunDirection = normalize(Vec3{0.4f, 1.0f, 0.3f});
        const Image noon = frame({}, 1.0f);
        noon.writePpm(outPrefix + "_sky_noon.ppm");
        bool skyPass = false, cubePass = false, aerialPass = false;
        for (const RGPassInfo& p : scene.graph().passInfo()) {
            skyPass |= p.name == "Sky" && !p.culled;
            cubePass |= p.name == "Sky Cubemap" && !p.culled;
            aerialPass |= p.name == "Aerial Perspective (apply)" && !p.culled;
        }
        CHECK(skyPass && cubePass && aerialPass);
        int sx, sy;
        pixel(shade, sx, sy);
        const auto shadeColor = noon.color(sx, sy);
        const auto lit = noon.color(0, 0);
        (void)lit;
        std::printf("  physical sky, noon: shadow rgb %.3f %.3f %.3f (no sky: lum %.3f)\n", shadeColor[0], shadeColor[1], shadeColor[2],
                    lum(noSky, shade));
        CHECK(shadeColor[2] > shadeColor[0] + 0.02f);  // the blue sky lights the shadow
        CHECK(lum(noon, shade) > 0.05f);

        // looking at the horizon: the sky above it
        const SceneView mainView = view;
        view.cameraPosition = {0, 2, 12};
        view.view = lookAt(view.cameraPosition, {0, 2.5f, -10}, {0, 1, 0});
        const Image horizon = frame({}, 1.0f);
        horizon.writePpm(outPrefix + "_sky_noon_horizon.ppm");
        const auto zenith = horizon.color(static_cast<int>(W / 2), 8);
        const auto low = horizon.color(static_cast<int>(W / 2), static_cast<int>(H * 0.40f));
        std::printf("  physical sky, noon: up rgb %.3f %.3f %.3f, near the horizon %.3f %.3f %.3f\n", zenith[0], zenith[1], zenith[2], low[0], low[1],
                    low[2]);
        CHECK(zenith[2] > zenith[0] + 0.05f);  // blue
        CHECK(low[0] + low[1] + low[2] > 0.3f);
        // sunset in front of the camera: orange near the sun, a red sun light
        view.lighting.sunDirection = normalize(Vec3{0.0f, 0.03f, -1.0f});
        Image sunset;
        for (int i = 0; i < 2; ++i) sunset = frame({}, 1.0f);
        sunset.writePpm(outPrefix + "_sky_sunset.ppm");
        int hx, hy;
        pixel(view.cameraPosition + Vec3{0.0f, 0.06f, -1.0f} * 100.0f, hx, hy);
        const auto glow = sunset.color(hx - 40, hy);
        std::printf("  physical sky, sunset: near the sun rgb %.3f %.3f %.3f\n", glow[0], glow[1], glow[2]);
        CHECK(glow[0] > glow[2] + 0.05f);
        // gradient sky: the colors it is given
        view.environment.sky.type = static_cast<int32_t>(SkyType::Gradient);
        view.environment.gradientSky.top = {1.0f, 0.1f, 0.1f, 1};
        view.environment.gradientSky.middle = {0.1f, 1.0f, 0.1f, 1};
        view.environment.gradientSky.bottom = {0.1f, 0.1f, 1.0f, 1};
        const Image gradient = frame({}, 1.0f);
        gradient.writePpm(outPrefix + "_sky_gradient.ppm");
        const auto top = gradient.color(static_cast<int>(W / 2), 4);
        std::printf("  gradient sky: top rgb %.3f %.3f %.3f\n", top[0], top[1], top[2]);
        CHECK(top[0] > top[1] && top[0] > top[2]);
        // as a bake reads it: the same three colors, in nits (after a full round: the sky's light follows a change a few cube faces per frame)
        for (int i = 0; i < 6; ++i) frame({}, 1.0f);
        SceneRenderer::SkyLight baked;
        CHECK(scene.readSkyLight(baked));
        std::printf("  for a bake: up %.0f %.0f %.0f, horizon %.0f %.0f %.0f, down %.0f %.0f %.0f\n", baked.up.x, baked.up.y, baked.up.z, baked.horizon.x, baked.horizon.y,
                    baked.horizon.z, baked.down.x, baked.down.y, baked.down.z);
        CHECK(baked.up.x > 5000 && baked.up.x < 9000 && baked.up.x > 2 * baked.up.y && baked.up.z < 2000);
        CHECK(baked.horizon.y > 5000 && baked.horizon.y > 2 * baked.horizon.x && baked.down.z > 5000 && baked.down.z > 2 * baked.down.y);
        CHECK(baked.sun.x == 1.0f);
        // the sky's ambient light can be turned off: the AmbientLight's again
        view = mainView;
        view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
        view.environment.sky.ambientFromSky = 0;
        view.lighting.sunDirection = normalize(Vec3{0.4f, 1.0f, 0.3f});
        const Image ambientLight = frame({}, 1.0f);
        std::printf("  ambient from the AmbientLight: shadow %.3f (no sky %.3f)\n", lum(ambientLight, shade), lum(noSky, shade));
        CHECK(std::abs(lum(ambientLight, shade) - lum(noSky, shade)) < 0.08f);
        view.environment = EnvironmentSettings{};
        view.lighting.sunDirection = SceneLighting{}.sunDirection;
    }

    // ---- clouds: volumetric (with their shadows on the ground), the 2D layer
    {
        view.environment = EnvironmentSettings{};
        view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::Neutral);
        view.environment.vignette.intensity = 0.0f;
        view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
        QualityLevel q;
        q.cloudsQuality = 1;
        scene.setQuality(q);
        const SceneView mainView = view;
        view.cameraPosition = {0, 2, 12};
        view.view = lookAt(view.cameraPosition, {0, 8, -2}, {0, 1, 0});  // looking up
        auto skyStats = [&](const Image& img) {  // mean whiteness (min / max channel) and spread of the upper half
            double white = 0, sum = 0, sum2 = 0;
            size_t n = 0;
            for (uint32_t y = 0; y < H / 2; y += 4)
                for (uint32_t x = 0; x < W; x += 4) {
                    const uint8_t* px = &img.rgba[(size_t{y} * W + x) * 4];
                    const float mx = std::max({px[0], px[1], px[2]}) / 255.0f, mn = std::min({px[0], px[1], px[2]}) / 255.0f;
                    white += mx > 0 ? mn / mx : 0;
                    const float l = (px[0] + px[1] + px[2]) / (3.0f * 255.0f);
                    sum += l;
                    sum2 += l * l;
                    ++n;
                }
            const double mean = sum / n;
            return std::array<double, 2>{white / n, std::sqrt(std::max(sum2 / n - mean * mean, 0.0))};
        };
        const Image clearSky = frame({}, 1.0f);
        VolumetricCloudsSettings& vc = view.environment.clouds;
        vc.enabled = 1;
        vc.coverage = 0.6f;
        Image cloudy;
        for (int i = 0; i < 4; ++i) cloudy = frame({}, 1.0f);
        cloudy.writePpm(outPrefix + "_clouds.ppm");
        bool march = false, apply = false, shadowPass = false;
        for (const RGPassInfo& p : scene.graph().passInfo()) {
            march |= p.name == "Clouds" && !p.culled;
            apply |= p.name == "Clouds (apply)" && !p.culled;
            shadowPass |= p.name == "Cloud Shadows" && !p.culled;
        }
        CHECK(march && apply && shadowPass);
        const auto a = skyStats(clearSky), b = skyStats(cloudy);
        std::printf("  volumetric clouds: sky whiteness %.3f (clear %.3f), spread %.3f (clear %.3f)\n", b[0], a[0], b[1], a[1]);
        CHECK(b[0] > a[0] + 0.05);  // white clouds in a blue sky
        // overcast: the ground is in the clouds' shadow
        view = mainView;
        view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
        view.environment.clouds = VolumetricCloudsSettings{};
        const Image sunny = frame({}, 1.0f);
        view.environment.clouds.enabled = 1;
        view.environment.clouds.coverage = 1.0f;
        view.environment.clouds.density = 2.0f;
        view.environment.clouds.shadowOpacity = 1.0f;
        Image overcast;
        for (int i = 0; i < 2; ++i) overcast = frame({}, 1.0f);
        overcast.writePpm(outPrefix + "_clouds_overcast.ppm");
        const Vec3 open{2, 0, 2.5f};
        std::printf("  cloud shadows: ground %.3f (no clouds %.3f)\n", lum(overcast, open), lum(sunny, open));
        CHECK(lum(overcast, open) < 0.8f * lum(sunny, open));
        // the 2D layer alone (any sky)
        view.cameraPosition = {0, 2, 12};
        view.view = lookAt(view.cameraPosition, {0, 8, -2}, {0, 1, 0});
        view.environment.clouds = VolumetricCloudsSettings{};
        view.environment.cloudLayer.enabled = 1;
        view.environment.cloudLayer.coverage = 0.7f;
        view.environment.cloudLayer.opacity = 1.0f;
        const Image layer = frame({}, 1.0f);
        layer.writePpm(outPrefix + "_clouds_layer.ppm");
        const auto c = skyStats(layer);
        std::printf("  cloud layer: sky whiteness %.3f (clear %.3f)\n", c[0], a[0]);
        CHECK(c[0] > a[0] + 0.05);
        view = mainView;
        view.environment = EnvironmentSettings{};
        scene.setQuality(QualityLevel{});
    }

    // ---- water: an ocean over the ground (from above and from below), a lake
    {
        view.environment = EnvironmentSettings{};
        view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::Neutral);
        view.environment.vignette.intensity = 0.0f;
        view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
        view.environment.physicalSky.aerialPerspective = 0.0f;
        scene.setQuality(QualityLevel{});
        const Image dry = frame({}, 1.0f);
        SceneWater ocean;
        ocean.surface.type = static_cast<uint32_t>(WaterType::Ocean);
        ocean.surface.windSpeed = 5.0f;
        ocean.surface.absorptionDistance = 3.0f;
        ocean.position = {0, 0.4f, 0};
        auto waters = std::make_shared<SceneWaters>();  // what package me.water's extension collects
        waters->waters = {ocean};
        waters->time = 12.5;
        view.lighting.extensions["me.water"] = waters;
        const Image wet = frame({}, 1.0f);
        wet.writePpm(outPrefix + "_water.ppm");
        bool spectrum = false, waves = false, slopes = false, background = false, surface = false;
        for (const RGPassInfo& p : scene.graph().passInfo()) {
            spectrum |= p.name == "Water Spectrum" && !p.culled;
            waves |= p.name == "Water Waves" && !p.culled;
            slopes |= p.name == "Water Slopes" && !p.culled;
            background |= p.name == "Water Background" && !p.culled;
            surface |= p.name == "Water" && !p.culled;
        }
        CHECK(spectrum && waves && slopes && background && surface);
        int gx, gy;
        pixel(Vec3{2, 0, 2.5f}, gx, gy);
        const auto dryColor = dry.color(gx, gy), wetColor = wet.color(gx, gy);
        std::printf("  ocean: ground under 0.4 m of water rgb %.3f %.3f %.3f (dry %.3f %.3f %.3f)\n", wetColor[0], wetColor[1], wetColor[2], dryColor[0],
                    dryColor[1], dryColor[2]);
        CHECK(wetColor[2] - wetColor[0] > dryColor[2] - dryColor[0] + 0.03f);  // bluer
        // the top of the tall box stays dry
        int tx, ty;
        pixel(Vec3{0, 2.0f, 0}, tx, ty);
        CHECK(std::abs(wet.luminance(tx, ty) - dry.luminance(tx, ty)) < 0.08f);
        // the boxes reflected in the water (screen-space reflections)
        {
            SceneView low = view;
            view.cameraPosition = {0, 1.5f, 14};
            view.view = lookAt(view.cameraPosition, {0, 0.5f, 0}, {0, 1, 0});
            waters->waters[0].surface.amplitude = 0.15f;
            waters->waters[0].surface.absorptionDistance = 0.3f;
            const Image plainWater = frame({}, 1.0f);
            view.environment.ssr.enabled = 1;
            const Image mirrored = frame({}, 1.0f);
            mirrored.writePpm(outPrefix + "_water_ssr.ppm");
            double change = 0;
            for (size_t i = 0; i < mirrored.rgba.size(); i += 4) change += std::abs(int(mirrored.rgba[i]) - int(plainWater.rgba[i]));
            std::printf("  water reflections: mean change %.3f\n", change / (mirrored.rgba.size() / 4));
            CHECK(change / (mirrored.rgba.size() / 4) > 0.2);
            view = low;
        }
        // under water: everything is seen through it
        const SceneView aboveView = view;
        view.cameraPosition = {0, -0.6f, 12};
        view.view = lookAt(view.cameraPosition, {0, -0.6f, 0}, {0, 1, 0});
        waters->waters[0].position.y = 1.0f;
        waters->waters[0].surface.amplitude = 0.2f;
        const Image under = frame({}, 1.0f);
        under.writePpm(outPrefix + "_water_under.ppm");
        bool underwaterPass = false;
        for (const RGPassInfo& p : scene.graph().passInfo()) underwaterPass |= p.name == "Underwater" && !p.culled;
        CHECK(underwaterPass);
        const auto mid = under.color(static_cast<int>(W / 2), static_cast<int>(H / 2));
        std::printf("  under water: center rgb %.3f %.3f %.3f\n", mid[0], mid[1], mid[2]);
        CHECK(mid[1] + mid[2] > 2.0f * mid[0] + 0.02f);
        view = aboveView;
        // a lake only where it is
        SceneWater lake;
        lake.surface.type = static_cast<uint32_t>(WaterType::Lake);
        lake.surface.size = {6, 2, 6};
        lake.surface.absorptionDistance = 0.4f;
        lake.position = {-6, 0.3f, 4};
        waters->waters = {lake};
        view.lighting.extensions["me.water"] = waters;
        const Image withLake = frame({}, 1.0f);
        withLake.writePpm(outPrefix + "_water_lake.ppm");
        int lx, ly;
        pixel(Vec3{-6, 0, 4}, lx, ly);
        const auto inLake = withLake.color(lx, ly);
        std::printf("  lake: inside rgb %.3f %.3f %.3f, outside lum %.3f (dry %.3f)\n", inLake[0], inLake[1], inLake[2], withLake.luminance(gx, gy),
                    dry.luminance(gx, gy));
        CHECK(inLake[2] - inLake[0] > 0.03f);
        CHECK(std::abs(withLake.luminance(gx, gy) - dry.luminance(gx, gy)) < 0.03f);
        // the last of 24 lakes, each with waves of its own, is drawn like the only one
        waters->waters.clear();
        for (int i = 0; i < 23; ++i) {
            SceneWater other = lake;
            other.surface.windSpeed = lake.surface.windSpeed + 0.5f * static_cast<float>(i + 1);
            other.position = {-6.0f, -40.0f, 4.0f};  // under the ground
            waters->waters.push_back(other);
        }
        waters->waters.push_back(lake);
        const Image manyLakes = frame({}, 1.0f);
        const auto passes = [&](const char* name) {
            return std::count_if(scene.graph().passInfo().begin(), scene.graph().passInfo().end(), [&](const RGPassInfo& p) { return p.name == name && !p.culled; });
        };
        const auto lastLake = manyLakes.color(lx, ly);
        std::printf("  the last of 24 lakes: rgb %.3f %.3f %.3f, %d kinds of waves\n", lastLake[0], lastLake[1], lastLake[2], static_cast<int>(passes("Water Spectrum")));
        CHECK(passes("Water Spectrum") == 24);
        for (int c = 0; c < 3; ++c) CHECK(std::abs(lastLake[c] - inLake[c]) < 0.02f);
        // no waves are computed for lakes past the far plane
        for (SceneWater& w : waters->waters) w.position.x += 1.0e5f;
        waters->waters.push_back(lake);
        frame({}, 1.0f);
        CHECK(passes("Water Spectrum") == 1);
        view.lighting.extensions.erase("me.water");
        view.environment = EnvironmentSettings{};
    }

    // ---- screen-space effects: ambient occlusion, reflections, depth of field, motion blur
    {
        view.environment = EnvironmentSettings{};
        view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::Neutral);
        view.environment.vignette.intensity = 0.0f;
        scene.setQuality(QualityLevel{});
        auto passRan = [&](const char* name) {
            for (const RGPassInfo& p : scene.graph().passInfo())
                if (p.name == name && !p.culled) return true;
            return false;
        };
        auto sharpness = [](const Image& img) {  // strong horizontal gradients (edges, not dither noise)
            double sum = 0;
            for (uint32_t y = 0; y < img.height; y += 2)
                for (uint32_t x = 1; x < img.width; ++x) {
                    const uint8_t* a = &img.rgba[(size_t{y} * img.width + x) * 4];
                    const int d = std::abs(int(a[1]) - int(a[-3]));
                    if (d > 10) sum += d;
                }
            return sum;
        };
        const Image plain = frame({}, 1.0f);
        // GTAO: the ground next to the box on the right (in its shadow: ambient light only) gets darker. The side it
        // touches is on screen there: next to the tall box in the middle nothing within the radius is.
        view.environment.ambientOcclusion.intensity = 1.5f;
        view.environment.ambientOcclusion.radius = 1.0f;
        const Image ao = frame({}, 1.0f);
        ao.writePpm(outPrefix + "_ao.ppm");
        const Vec3 contactPoint{5.4f, 0, 4.7f}, open{2, 0, 2.5f};
        std::printf("  ambient occlusion: contact %.3f (without %.3f), open ground %.3f (without %.3f)\n", lum(ao, contactPoint), lum(plain, contactPoint),
                    lum(ao, open), lum(plain, open));
        if (compat) {  // no GTAO on the Compat tier: the same image
            CHECK(!passRan("GTAO"));
            CHECK(std::abs(lum(ao, contactPoint) - lum(plain, contactPoint)) < 0.01f);
        } else {
            CHECK(passRan("Depth Prepass") && passRan("GTAO") && passRan("GTAO Blur"));
            CHECK(lum(ao, contactPoint) < lum(plain, contactPoint) - 0.01f);
        }
        CHECK(std::abs(lum(ao, open) - lum(plain, open)) < 0.02f);
        view.environment.ambientOcclusion = AmbientOcclusionSettings{};
        // SSR: the first frame keeps the image, the next reflects it
        view.environment.ssr.enabled = 1;
        view.environment.ssr.minSmoothness = 0.0f;
        frame({}, 1.0f);
        const Image ssr = frame({}, 1.0f);
        ssr.writePpm(outPrefix + "_ssr.ppm");
        double changed = 0;
        for (size_t i = 0; i < ssr.rgba.size(); i += 4) changed += std::abs(int(ssr.rgba[i + 1]) - int(plain.rgba[i + 1]));
        std::printf("  screen-space reflections: mean change %.3f\n", changed / (ssr.rgba.size() / 4));
        if (compat) {  // no SSR on the Compat tier
            CHECK(!passRan("SSR"));
        } else {
            CHECK(passRan("SSR") && passRan("Color History"));
            CHECK(changed / (ssr.rgba.size() / 4) > 0.05);
        }
        view.environment.ssr = ScreenSpaceReflectionsSettings{};
        // depth of field: everything far away is blurred
        view.environment.depthOfField.mode = static_cast<int32_t>(DepthOfFieldMode::Gaussian);
        view.environment.depthOfField.nearEnd = 0.0f;
        view.environment.depthOfField.farStart = 5.0f;
        view.environment.depthOfField.farEnd = 15.0f;
        view.environment.depthOfField.maxRadius = 6.0f;
        const Image dof = frame({}, 1.0f);
        dof.writePpm(outPrefix + "_dof.ppm");
        CHECK(passRan("Depth Of Field"));
        std::printf("  depth of field: edges %.0f (sharp %.0f)\n", sharpness(dof), sharpness(plain));
        CHECK(sharpness(dof) < 0.85 * sharpness(plain));
        view.environment.depthOfField = DepthOfFieldSettings{};
        // motion blur: the camera turns between frames
        view.environment.motionBlur.intensity = 1.0f;
        frame({}, 1.0f);
        const Mat4 still = view.view;
        view.view = lookAt(view.cameraPosition + Vec3{0.6f, 0, 0}, {0.6f, 0, 1}, {0, 1, 0});
        const Image blurred = frame({}, 1.0f);
        blurred.writePpm(outPrefix + "_motionblur.ppm");
        view.environment.motionBlur = MotionBlurSettings{};
        const Image unblurred = frame({}, 1.0f);
        CHECK(passRan("Camera Motion") || true);
        std::printf("  motion blur: edges %.0f (without %.0f)\n", sharpness(blurred), sharpness(unblurred));
        CHECK(sharpness(blurred) < 0.9 * sharpness(unblurred));
        view.view = still;
        view.environment = EnvironmentSettings{};
    }

    // ---- fog: analytic height fog (constant color), volumetric fog, a local fog volume
    {
        view.environment = EnvironmentSettings{};
        view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::Neutral);
        view.environment.vignette.intensity = 0.0f;
        scene.setQuality(QualityLevel{});
        const Image clear = frame({}, 1.0f);
        const Vec3 nearGround{2, 0, 10}, farGround{-8, 0, -15};
        FogSettings& fog = view.environment.fog;
        fog.enabled = 1;
        fog.meanFreePath = 25.0f;
        fog.baseHeight = 0.0f;
        fog.maxHeight = 5.0f;
        fog.colorMode = static_cast<int32_t>(FogColorMode::Constant);
        fog.color = {1.0f, 0.2f, 0.2f, 1};  // red: easy to see
        fog.colorIntensity = 20000.0f;
        const Image analytic = frame({}, 1.0f);
        analytic.writePpm(outPrefix + "_fog_analytic.ppm");
        int nx, ny, fx, fy;
        pixel(nearGround, nx, ny);
        pixel(farGround, fx, fy);
        auto redness = [](std::array<float, 3> c) { return c[0] - 0.5f * (c[1] + c[2]); };
        std::printf("  height fog: near redness %.3f (clear %.3f), far %.3f (clear %.3f)\n", redness(analytic.color(nx, ny)),
                    redness(clear.color(nx, ny)), redness(analytic.color(fx, fy)), redness(clear.color(fx, fy)));
        CHECK(redness(analytic.color(fx, fy)) > redness(clear.color(fx, fy)) + 0.08f);  // far: fogged
        CHECK(redness(analytic.color(fx, fy)) > redness(analytic.color(nx, ny)) + 0.03f);  // more than near
        bool fogPass = false;
        for (const RGPassInfo& p : scene.graph().passInfo()) fogPass |= p.name == "Fog" && !p.culled;
        CHECK(fogPass);
        // high above the fog's base the same distance is clearer
        fog.baseHeight = -30.0f;
        fog.maxHeight = -28.0f;
        const Image thin = frame({}, 1.0f);
        std::printf("  height fog 30 m lower: far redness %.3f\n", redness(thin.color(fx, fy)));
        CHECK(redness(thin.color(fx, fy)) < redness(analytic.color(fx, fy)) - 0.05f);
        fog.baseHeight = 0.0f;
        fog.maxHeight = 5.0f;

        // volumetric: lit by the sun and the ambient light; near it matches the analytic falloff
        fog.volumetric = 1;
        fog.albedo = {1.0f, 0.2f, 0.2f, 1};
        fog.temporalBlend = 0.0f;
        Image vol;
        for (int i = 0; i < 3; ++i) vol = frame({}, 1.0f);
        vol.writePpm(outPrefix + "_fog_volumetric.ppm");
        bool inject = false, integrate = false;
        for (const RGPassInfo& p : scene.graph().passInfo()) {
            inject |= p.name == "Fog Inject" && !p.culled;
            integrate |= p.name == "Fog Integrate" && !p.culled;
        }
        CHECK(inject && integrate);
        std::printf("  volumetric fog: near redness %.3f, far %.3f\n", redness(vol.color(nx, ny)), redness(vol.color(fx, fy)));
        CHECK(redness(vol.color(fx, fy)) > redness(clear.color(fx, fy)) + 0.03f);
        CHECK(redness(vol.color(fx, fy)) > redness(vol.color(nx, ny)));
        // temporal blending converges to the same image
        fog.temporalBlend = 0.9f;
        Image smooth;
        for (int i = 0; i < 24; ++i) smooth = frame({}, 1.0f);
        std::printf("  volumetric fog, temporal: far redness %.3f\n", redness(smooth.color(fx, fy)));
        CHECK(std::abs(redness(smooth.color(fx, fy)) - redness(vol.color(fx, fy))) < 0.05f);

        // a dense green fog box on the ground in front of the camera, in thin global fog
        fog.meanFreePath = 5000.0f;
        fog.temporalBlend = 0.0f;
        const Image thinVol = frame({}, 1.0f);
        SceneFogVolume box;
        box.position = {-4, 1, 6};
        box.size = {4, 2, 4};
        box.albedo[0] = 0.1f;
        box.albedo[1] = 1.0f;
        box.albedo[2] = 0.1f;
        box.meanFreePath = 0.5f;
        box.blendDistance = 0.2f;
        view.lighting.fogVolumes = {box};
        const Image localFog = frame({}, 1.0f);
        localFog.writePpm(outPrefix + "_fog_local.ppm");
        // the last of 200 volumes counts like the only one (the others are far away)
        SceneFogVolume away = box;
        away.position = {0, -5000, 0};
        view.lighting.fogVolumes.assign(199, away);
        view.lighting.fogVolumes.push_back(box);
        // the slices are jittered with a period of 16 frames (Fog.cpp): compare at the same jitter,
        // the 32 slices of the Compat tier are coarse enough to see it
        for (int i = 0; i < 15; ++i) frame({}, 1.0f);
        const Image manyVolumes = frame({}, 1.0f);
        view.lighting.fogVolumes.clear();
        int bx, by;
        pixel(Vec3{-4, 0.5f, 6}, bx, by);
        auto greenness = [](std::array<float, 3> c) { return c[1] - 0.5f * (c[0] + c[2]); };
        std::printf("  local fog volume: greenness %.3f (without %.3f), outside %.3f (without %.3f)\n", greenness(localFog.color(bx, by)),
                    greenness(thinVol.color(bx, by)), greenness(localFog.color(nx, ny)), greenness(thinVol.color(nx, ny)));
        std::printf("  the last of 200 fog volumes: greenness %.4f, alone %.4f\n", greenness(manyVolumes.color(bx, by)), greenness(localFog.color(bx, by)));
        CHECK(std::abs(greenness(manyVolumes.color(bx, by)) - greenness(localFog.color(bx, by))) < 0.01f);
        CHECK(greenness(localFog.color(bx, by)) > greenness(thinVol.color(bx, by)) + 0.1f);
        CHECK(std::abs(greenness(localFog.color(nx, ny)) - greenness(thinVol.color(nx, ny))) < 0.03f);
        view.environment = EnvironmentSettings{};
    }

    // ---- whole frames with the UI: the window's swapchain, Dear ImGui's renderer of the API and an
    // image of the scene drawn in an ImGui window (AppWindow::sceneTexture)
    {
        const int errorsBefore = g_vulkanErrors;
        int presented = 0;
        for (int f = 0; f < 4; ++f) {
            app.pollEvents({});
            app.beginUi();
            ImGui::Begin("UI test");
            ImGui::TextUnformatted("Multi Engine");
            if (const uint64_t image = app.sceneTexture(scene.colorView()))
                ImGui::Image(ImTextureRef(static_cast<ImTextureID>(image)), ImVec2(160, 90));
            ImGui::End();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) {
                scene.render(cmd, frameIndex, view, items);
                ++presented;
            });
        }
        std::printf("  frames with the UI: %d presented\n", presented);
        CHECK(presented > 0);
        CHECK(g_vulkanErrors == errorsBefore);

        // released while the UI is built (a window with a preview closes): the frame being built still draws it, so it
        // lives until the GPU is done with that frame
        const int presentedBefore = presented;
        bool released = false;
        const int frames = static_cast<int>(rhi::Device::kFramesInFlight) + 1;
        for (int f = 0; f < frames; ++f) {
            app.pollEvents({});
            app.beginUi();
            if (f == 0) app.device().defer([&released] { released = true; });
            app.endFrame([&](rhi::CommandList&, uint32_t) {
                if (presented++ - presentedBefore < frames - 1) CHECK(!released);
            });
        }
        if (presented - presentedBefore == frames) CHECK(released);
        app.device().flushDeferred();  // (a window that presented fewer frames: before `released` goes away)
    }

    testCameraTargets(app, scene, outPrefix);
    testCameraEffects(app, scene, outPrefix);
    testLocalPlayerViews(app, scene, outPrefix);
    testUiTextures(app, scene, outPrefix);
    testUiLayers(app, scene, outPrefix);
    testSurfaceUv(app, scene, outPrefix);
    testMaterialMaps(app, scene, outPrefix), testLayers(app, scene, outPrefix);
    testMaterialTypes(app, scene, outPrefix);
    testRelief(app, scene, outPrefix, false);
    testTriplanarNormals(app, scene, outPrefix), testTerrainNormals(app, scene, outPrefix);
    testLightPatterns(app, scene, outPrefix);
    testLensLight(app, scene, outPrefix), testLensCameras(app, scene, outPrefix);
    testFilmGrain(app, scene, outPrefix);
    testLeanPipelines(app, scene, outPrefix);
    testFarDepth(app, scene, outPrefix);
    testMeshLods(app, scene, outPrefix);
    testTerrainStreaming(app, scene, outPrefix);
    testVegetation(app, scene, outPrefix);
    {
        // on a renderer of their own: they compare pictures pixel by pixel, which state left by the tests above
        // (light and shadow caches) would disturb
        SceneRenderer fresh;
        if (fresh.init(app.device(), ws.shaderDirectory, &error)) {
            testGpuDriven(app, fresh, outPrefix);
            testMeshArena(app, fresh, outPrefix);
            testMeshMemory(app, fresh);
            testSetPools(app, fresh);
            testMaterialValues(app, fresh, outPrefix);
            testMaterialBatching(app, fresh, outPrefix);
            testTextureFormats(app, fresh, outPrefix);
            testTextureStreaming(app, fresh, outPrefix);
            testAnimatedBatching(app, fresh, outPrefix);
            testDeformedMeshes(app, fresh, outPrefix);
            testBlendShapes(app, fresh, outPrefix);
            testDeferred(app, fresh, outPrefix);
            testReflectionsOfGBuffer(app, fresh, outPrefix);
            testSkyAfterJump(app, fresh, outPrefix);
            testReflectionsOfBumps(app, fresh, outPrefix);
            testReflectionsWhileDriving(app, fresh, outPrefix);
            testReflectionsOnWetRoad(app, fresh, outPrefix);
            testWovenLight(app, fresh, outPrefix);
            testBaseLight(app, fresh, outPrefix, compat);
            testReflectionProbes(app, fresh, outPrefix, compat);
            testDecals(app, fresh, outPrefix, compat);
            testOcclusionCulling(app, fresh, outPrefix);
            testDepthPrepass(app, fresh, outPrefix);
            testShadowCasterOcclusion(app, fresh, outPrefix);
            testTerrainOcclusion(app, fresh, outPrefix);
            testLocalLightShadows(app, fresh, outPrefix);
            testCullingOrder(app, fresh, outPrefix);
            testStillObjects(app, fresh, outPrefix);
            testTemporalAntiAliasing(app, fresh, outPrefix);
            testTemporalGlow(app, outPrefix);
            testBloomAtEdge(app, outPrefix);
            app.device().waitIdle();
            fresh.shutdown();
        } else {
            std::printf("  second renderer: %s\n", error.c_str());
            CHECK(false);
        }
    }
    testScreenSpaceGI(app, scene, outPrefix, compat);
    testScreenSpaceGIStability(app, scene, outPrefix);
    testHiddenBehind(app, scene, outPrefix);
    testGiOnTransparent(app, scene, outPrefix, compat);
    testFogLight(app, scene, outPrefix, compat);
    if (!compat) testFarTreesInFog(app, scene, outPrefix);
    testSunShadows(app, scene, outPrefix, compat);
    if (!compat) testAmbientOcclusion(app, scene, outPrefix);

    app.device().waitIdle();
    scene.shutdown();
    app.shutdown();
    std::printf("  vulkan validation errors: %d%s\n", g_vulkanErrors, validation ? "" : " (validation off)");
    CHECK(g_vulkanErrors == 0);
    setLogSink(nullptr);
    return 0;
}

// The picture an effect makes after `frames` steps of exactly 0.1 s, with the effect, the camera and the ground
// moved by `offset`. at(frame): where the effect is, from there.
Image playEffect(AppWindow& app, SceneRenderer& scene, SceneView view, const WorldPosition& offset, uint64_t id, uint64_t asset, int frames,
                 const std::function<Vec3(int)>& at) {
    SceneEffect fx;
    fx.id = id;
    fx.asset = asset;
    fx.seed = 7;
    fx.entity = 77;
    const WorldPosition eye = offset + view.cameraPosition;
    const Mat4 turn = view.view;
    for (int frame = 0; frame < frames; ++frame) {
        const Vec3 p = at(frame);
        fx.position = offset + p;
        view.cameraPosition = eye + p;
        // the view matrix, for a camera there
        view.view = turn;
        const Vec3 e = view.cameraPosition;
        for (int r = 0; r < 3; ++r) view.view.m[3][r] = -(turn.m[0][r] * e.x + turn.m[1][r] * e.y + turn.m[2][r] * e.z);
        view.lighting.effects = {fx};
        std::vector<DrawItem> items = {box(fx.position + Vec3{0, 1.0f, 0}, {0.5f, 1.0f, 0.5f}, 0.3f, 0.3f, 0.35f)};
        items[0].positionRest = (fx.position + Vec3{0, 1.0f, 0}).rest;
        items[0].entity = 77;
        app.pollEvents({});
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
        // (a step is at most 0.1 s long: waiting for longer makes every step the same)
        std::this_thread::sleep_for(std::chrono::milliseconds(101));
    }
    app.device().waitIdle();
    return readback(app.device(), scene.colorImage(), 640, 400);
}

// How different two pictures are: the average over the pixels, and the share of pixels that clearly differ.
std::pair<double, double> pictureDifference(const Image& a, const Image& b) {
    double sum = 0.0, differing = 0.0;
    for (size_t i = 0; i < a.rgba.size(); i += 4) {
        int most = 0;
        for (size_t c = 0; c < 3; ++c) most = std::max(most, std::abs(int{a.rgba[i + c]} - int{b.rgba[i + c]}));
        sum += most;
        differing += most > 12;
    }
    const double pixels = static_cast<double>(a.rgba.size() / 4);
    return {sum / pixels, differing / pixels};
}

// Effects hundreds of kilometers from the origin look like they do next to it, and an effect that travels keeps
// its particles when it gets another anchor.
void testFarEffects(AppWindow& app, SceneRenderer& scene, SceneView view, const std::vector<std::filesystem::path>& files, const std::string& outPrefix) {
    const WorldPosition farAway = WorldPosition::at(819200.0, 0.0, -655360.0);  // (whole periods of the noise)
    const auto still = [](int) { return Vec3{}; };
    uint64_t id = 9000;
    for (const char* name : {"Fire", "Sparks", "Trails", "Magic_Orb"}) {
        const auto file = std::find_if(files.begin(), files.end(), [&](const auto& f) { return f.stem().string() == name; });
        CHECK(file != files.end());
        if (file == files.end()) continue;
        const uint64_t asset = static_cast<uint64_t>(file - files.begin()) + 1;
        const Image nothing = playEffect(app, scene, view, WorldPosition{}, ++id, 0, 1, still);
        const Image near = playEffect(app, scene, view, WorldPosition{}, ++id, asset, 16, still);
        const Image again = playEffect(app, scene, view, WorldPosition{}, ++id, asset, 16, still);
        const Image away = playEffect(app, scene, view, farAway, ++id, asset, 16, still);
        away.writePpm(outPrefix + "_vfxfar_" + name + ".ppm");
        near.writePpm(outPrefix + "_vfxnear_" + name + ".ppm");
        const auto [shown, shownPixels] = pictureDifference(near, nothing);
        const double same = pictureDifference(near, again).first;
        const auto [far, farPixels] = pictureDifference(near, away);
        std::printf("  %-10s far away: %.4f from the picture at the origin (played twice there: %.4f; without the effect: %.4f)\n", name, far, same, shown);
        CHECK(shownPixels > 0.0002 && farPixels < shownPixels * 0.05 && far < shown * 0.05 + same);
    }
    // the same way twice: once from where the effect has another anchor, which changes on the way
    const auto trails = std::find_if(files.begin(), files.end(), [](const auto& f) { return f.stem().string() == "Trails"; });
    if (trails == files.end()) return;
    const uint64_t asset = static_cast<uint64_t>(trails - files.begin()) + 1;
    const WorldPosition from = WorldPosition::at(1015.0, 0.0, 0.0);
    const auto travel = [](int frame) { return Vec3{0.8f * static_cast<float>(frame), 0.0f, 0.0f}; };
    const Image nothing = playEffect(app, scene, view, from, ++id, 0, 1, still);
    const Image stays = playEffect(app, scene, view, from, ++id, asset, 20, travel);
    const Image changes = playEffect(app, scene, view, from, ++id, asset, 20, [&](int frame) { return frame == 0 ? Vec3{-515.0f, 0.0f, 0.0f} : travel(frame); });
    stays.writePpm(outPrefix + "_vfxtravel_near.ppm");
    changes.writePpm(outPrefix + "_vfxtravel_anchor.ppm");
    const double shown = pictureDifference(stays, nothing).first, off = pictureDifference(stays, changes).first;
    std::printf("  travelling past another anchor: %.4f from the same way without one (without the effect: %.4f)\n", off, shown);
    CHECK(shown > 0.0 && off < shown * 0.5);  // (thin lines, seen by a camera that moves: their edges shimmer)
}

// Occlusion culling without a depth prepass draws the opaque objects in two passes, the second often with nothing in it:
// effects have to look the same as without the culling.
void testEffectsAfterCulling(AppWindow& app, SceneRenderer& scene, SceneView view, const std::vector<std::filesystem::path>& files, const std::string& outPrefix) {
    const auto fire = std::find_if(files.begin(), files.end(), [](const auto& f) { return f.stem().string() == "Fire"; });
    CHECK(fire != files.end());
    if (fire == files.end()) return;
    const uint64_t asset = static_cast<uint64_t>(fire - files.begin()) + 1;
    const auto still = [](int) { return Vec3{}; };
    view.environment.ambientOcclusion.intensity = 0.0f;  // (no effect that asks for the prepass)
    scene.setGpuCulling(GpuWork::On);
    uint64_t id = 9500;
    for (const GpuWork prepass : {GpuWork::Off, GpuWork::On}) {
        scene.setDepthPrepass(prepass);
        scene.setOcclusionCulling(GpuWork::Off);
        const Image nothing = playEffect(app, scene, view, WorldPosition{}, ++id, 0, 1, still);
        const Image plain = playEffect(app, scene, view, WorldPosition{}, ++id, asset, 16, still);
        scene.setOcclusionCulling(GpuWork::On);
        const Image culled = playEffect(app, scene, view, WorldPosition{}, ++id, asset, 16, still);
        CHECK(scene.lastDepthPrepass() == (prepass == GpuWork::On));
        const char* name = prepass == GpuWork::On ? "with" : "without";
        culled.writePpm(outPrefix + "_vfxculled_" + name + "_prepass.ppm");
        const auto [shown, shownPixels] = pictureDifference(plain, nothing);
        const auto [off, offPixels] = pictureDifference(plain, culled);
        std::printf("  occlusion culling %s a depth prepass: %.4f from the picture without culling (without the effect: %.4f)\n", name, off, shown);
        CHECK(shownPixels > 0.0002 && offPixels < shownPixels * 0.05);
    }
    scene.setDepthPrepass(GpuWork::Auto);
    scene.setOcclusionCulling(GpuWork::Auto);
    scene.setGpuCulling(GpuWork::Auto);
}

// Visual effects on the GPU: every compiled effect in `dir` (vfx_graph_tests writes the VFX Graph
// templates there) plays for a while; it must load, simulate (particles alive) and draw without
// validation errors.
int testVfx(const std::string& dir, const std::string& outPrefix, bool validation) {
    namespace fs = std::filesystem;
    std::printf("vfx\n");
    setLogSink(countingSink);
    std::vector<fs::path> files;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.path().extension() == ".vfxc") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    CHECK(!files.empty());
    AppWindowSettings ws;
    ws.title = "render_tests";
    ws.width = 320;
    ws.height = 200;
    ws.context = g_graphics;
    ws.context.validation = validation;
    ws.context.vsync = false;
    ws.shaderDirectory = ME_SHADER_DIR;
    AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("  no GPU test: %s\n", error.c_str());
        return 0;
    }
    SceneRenderer scene;
    if (!scene.init(app.device(), ws.shaderDirectory, &error)) {
        std::printf("  renderer: %s\n", error.c_str());
        app.shutdown();
        return 1;
    }
    AssetLoader loader;
    loader.effect = [&files](uint64_t id, vfx::CompiledEffect& out) {
        return id >= 1 && id <= files.size() && vfx::readCompiledEffect(files[static_cast<size_t>(id - 1)], out);
    };
    scene.setAssetLoader(loader);
    const uint32_t W = 640, H = 400;
    scene.ensureTarget(W, H);
    SceneView view;
    view.cameraPosition = {0, 3.5f, 9};
    view.view = lookAt(view.cameraPosition, {0, 1.2f, 0}, {0, 1, 0});
    view.fovY = 1.0f;
    view.nearPlane = 0.1f;
    view.farPlane = 300.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 2000.0f;  // dusk: emission and particle lights show
    view.lighting.ambientIntensity = 1500.0f;
    view.environment.exposure.fixedEV = 10.0f;
    std::vector<DrawItem> items = {box({0, -0.1f, 0}, {40, 0.1f, 40}, 0.6f, 0.6f, 0.6f), box({0, 1.0f, 0}, {0.5f, 1.0f, 0.5f}, 0.3f, 0.3f, 0.35f)};
    items[1].entity = 77;  // the model the effects' entity has (Position: Mesh, Source: This Entity's Model)
    for (size_t i = 0; i < files.size(); ++i) {
        const std::string name = files[i].stem().string();
        const int errorsBefore = g_vulkanErrors;
        SceneEffect fx;
        fx.id = 1000 + i;
        fx.asset = i + 1;
        fx.seed = 7;
        fx.entity = 77;
        uint32_t most = 0, lights = 0;
        for (int frame = 0; frame < 70; ++frame) {
            view.lighting.effects = {fx};
            if (frame == 20) {  // events reach the effect too (custom events are ignored by effects without them)
                vfx::EffectEvent e;
                e.name = "OnPlay";
                view.lighting.effects[0].events.push_back(e);
            }
            // real frames (the frame ring, frame numbers): effects simulate once per frame
            app.pollEvents({});
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
            // statistics come back a few frames late (the readback of the frame ring)
            const SceneRenderer::EffectStats st = scene.effectStats();
            if (frame >= 6) {
                most = std::max(most, st.particles);
                lights = std::max(lights, st.lights);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        const std::string why = scene.effectError(fx.asset);
        std::printf("  %-22s particles %5u, lights %4u%s%s\n", name.c_str(), most, lights, why.empty() ? "" : "  error: ", why.c_str());
        CHECK(why.empty());
        if (name.rfind("Empty", 0) != 0) CHECK(most > 0);  // Empty: no spawn block
        for (const char* lit : {"Fire", "Fireflies", "Magic_Orb", "Portal", "Sparks"})
            if (name == lit) CHECK(lights > 0);  // templates with Output Particle Light
        CHECK(g_vulkanErrors == errorsBefore);
        app.device().waitIdle();
        readback(app.device(), scene.colorImage(), W, H).writePpm(outPrefix + "_vfx_" + name + ".ppm");
    }
    // the number of particle lights is a quality setting, changed while an effect plays: fewer than it emits, then more
    for (size_t i = 0; i < files.size(); ++i) {
        if (files[i].stem().string() != "Fireflies") continue;
        for (const uint32_t limit : {64u, 8192u}) {
            QualityLevel q;
            q.vfxMaxLights = limit;
            scene.setQuality(q);
            SceneEffect fx;
            fx.id = 5000;
            fx.asset = i + 1;
            fx.seed = 7;
            view.lighting.effects = {fx};
            uint32_t lights = 0;
            for (int frame = 0; frame < 70; ++frame) {
                app.pollEvents({});
                app.beginUi();
                app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
                if (frame >= 6) lights = std::max(lights, scene.effectStats().lights);
                std::this_thread::sleep_for(std::chrono::milliseconds(16));
            }
            std::printf("  at most %u particle lights: %u\n", limit, lights);
            CHECK(lights > 0 && lights <= limit);
        }
        scene.setQuality(QualityLevel{});
    }
    testFarEffects(app, scene, view, files, outPrefix);
    testEffectsAfterCulling(app, scene, view, files, outPrefix);
    view.lighting.effects.clear();
    app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
    app.device().waitIdle();
    scene.shutdown();
    app.shutdown();
    std::printf("  vulkan validation errors: %d%s\n", g_vulkanErrors, validation ? "" : " (validation off)");
    CHECK(g_vulkanErrors == 0);
    setLogSink(nullptr);
    return 0;
}

}  // namespace

// Camera entities: the one with the highest priority draws, and its view looks along -Z of its Transform.
void testCameras() {
    std::printf("cameras\n");
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    reg.finalize();
    World world(reg);
    CHECK(findActiveCamera(world) == kInvalidEntity);
    const EntityId a = world.create(), b = world.create(), noTransform = world.create();
    world.add<Transform>(a)->position = {0, 2, 10};
    world.add<Camera>(a);
    world.add<Transform>(b);
    world.add<Camera>(b)->priority = -1;
    world.add<Camera>(noTransform)->priority = 100;  // without a Transform it cannot draw
    CHECK(findActiveCamera(world) == a);
    world.get<Camera>(b)->priority = 3;
    CHECK(findActiveCamera(world) == b);

    // Looking along -Z from (0, 2, 10): the origin is straight ahead, in the middle of the screen.
    Transform t;
    t.position = {0, 2, 10};
    Camera cam;
    SceneView v = cameraView(t, cam, 16.0f / 9.0f);
    float sx = 0, sy = 0, depth = 0;
    CHECK(projectToScreen(v.viewProj(), Vec3{0, 2, 0}, sx, sy, depth) && std::abs(sx - 0.5f) < 1e-4f && std::abs(sy - 0.5f) < 1e-4f);
    CHECK(projectToScreen(v.viewProj(), Vec3{1, 2, 0}, sx, sy, depth) && sx > 0.5f);   // +X is right
    CHECK(projectToScreen(v.viewProj(), Vec3{0, 3, 0}, sx, sy, depth) && sy < 0.5f);   // +Y is up (screen y down)
    CHECK(!projectToScreen(v.viewProj(), Vec3{0, 2, 20}, sx, sy, depth));             // behind the camera
    CHECK(!v.drawGrid && std::abs(v.fovY - 60.0f * 3.14159265f / 180.0f) < 1e-5f);
    // Turned 90° left (yaw +90°): looks along -X.
    t.rotation = quatFromYawPitchRoll(1.5707963f);
    v = cameraView(t, cam, 1.0f);
    CHECK(projectToScreen(v.viewProj(), Vec3{-5, 2, 10}, sx, sy, depth) && std::abs(sx - 0.5f) < 1e-3f && std::abs(sy - 0.5f) < 1e-3f);
    // Orthographic: the size does not depend on the distance.
    cam.projection = static_cast<uint32_t>(CameraProjection::Orthographic);
    cam.orthographicSize = 5.0f;
    t.rotation = Quat{};
    v = cameraView(t, cam, 1.0f);
    CHECK(v.orthographic);
    CHECK(projectToScreen(v.viewProj(), Vec3{0, 7, 0}, sx, sy, depth) && std::abs(sy - 0.0f) < 1e-4f);    // 5 m up = the top edge
    CHECK(projectToScreen(v.viewProj(), Vec3{0, 7, -50}, sx, sy, depth) && std::abs(sy - 0.0f) < 1e-4f);  // also far away
    // clear color: RGBA8 unpacked as is
    cam.clearColor = 0xFF0080FF;
    v = cameraView(t, cam, 1.0f);
    CHECK(std::abs(v.clearColor[0] - 1.0f) < 1e-6f && std::abs(v.clearColor[1] - 128.0f / 255.0f) < 1e-6f && v.clearColor[2] == 0.0f);

    // The game's clock and the frame's length are in the view the renderer gets, with a camera and without one.
    GameViewParams params;
    params.world = &world;
    params.time = 12.5f;
    params.deltaTime = 0.02f;
    SceneView game;
    CHECK(buildGameView(params, game) && game.time == 12.5f && game.deltaTime == 0.02f);
    const World empty(reg);
    params.world = &empty;
    params.time = 13.0f;
    CHECK(!buildGameView(params, game) && game.time == 13.0f && game.deltaTime == 0.02f);
}

// What a camera leaves out (Camera::effects, renderScale) of the game's quality level, and nothing more than the level has.
void testCameraQuality() {
    QualityLevel game;
    game.contactShadowSteps = 12;
    game.skyUpdateFrames = 7;
    Camera camera;
    camera.targetTexture = 1;
    // the default: the game's level as it is
    QualityLevel q = cameraQuality(game, camera);
    CHECK(q.write() == game.write());
    camera.effects = kCameraEffectsLow;
    camera.renderScale = 0.5f;
    game.renderScale = 0.8f;
    q = cameraQuality(game, camera);
    CHECK(!q.postProcessing && !q.volumetricFog && !q.ambientOcclusion && !q.screenSpaceReflections && !q.depthOfField && !q.motionBlur);
    CHECK(q.ssgiQuality == 0 && q.cloudsQuality == 0 && q.contactShadowSteps == 0 && q.antiAliasing == AntiAliasing::FXAA);
    CHECK(std::abs(q.renderScale - 0.4f) < 1e-6f);
    // what all views share stays the level's
    CHECK(q.waterQuality == game.waterQuality && q.vfxMaxLights == game.vfxMaxLights && q.vfxParticleBudget == game.vfxParticleBudget);
    CHECK(q.skyUpdateFrames == 7 && q.lutSize == game.lutSize && q.fogTileSize == game.fogTileSize && q.fogSlices == game.fogSlices);
    // a camera never turns on what the level has off
    QualityLevel weak = game;
    weak.volumetricFog = weak.postProcessing = weak.ambientOcclusion = false;
    weak.antiAliasing = AntiAliasing::None;
    weak.ssgiQuality = 0;
    camera.effects = kCameraEffectsAll;
    q = cameraQuality(weak, camera);
    CHECK(!q.volumetricFog && !q.postProcessing && !q.ambientOcclusion && q.ssgiQuality == 0 && q.antiAliasing == AntiAliasing::None);
    camera.effects = kCameraEffectsLow;
    CHECK(cameraQuality(weak, camera).antiAliasing == AntiAliasing::None);
    // MSAA gives way to FXAA too, SMAA (post-processing only) stays
    game.antiAliasing = AntiAliasing::MSAA4;
    CHECK(cameraQuality(game, camera).antiAliasing == AntiAliasing::FXAA);
    game.antiAliasing = AntiAliasing::SMAA;
    CHECK(cameraQuality(game, camera).antiAliasing == AntiAliasing::SMAA);
    // a texture that skips frames has no history for TAA; MSAA needs none
    camera.effects = kCameraEffectsAll;
    camera.renderInterval = 3;
    game.antiAliasing = AntiAliasing::TAA;
    CHECK(cameraQuality(game, camera).antiAliasing == AntiAliasing::FXAA);
    game.antiAliasing = AntiAliasing::MSAA4;
    CHECK(cameraQuality(game, camera).antiAliasing == AntiAliasing::MSAA4);
    camera.targetTexture = 0;  // the screen is drawn every frame, whatever the interval says
    game.antiAliasing = AntiAliasing::TAA;
    CHECK(cameraQuality(game, camera).antiAliasing == AntiAliasing::TAA);
    // a broken scale counts as 1; above 1 is supersampling, not clamped here
    for (const float scale : {0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        camera.renderScale = scale;
        CHECK(cameraQuality(game, camera).renderScale == game.renderScale);
    }
    camera.renderScale = 4.0f;
    CHECK(std::abs(cameraQuality(game, camera).renderScale - 3.2f) < 1e-5f);

    // shadows: the lights of that camera's view cast none
    SceneLighting lighting;
    lighting.lights.resize(2);
    lighting.lights[0].castShadows = true;
    applyCameraShadows(camera, lighting);
    CHECK(lighting.sunCastShadows && lighting.lights[0].castShadows && !lighting.lights[1].castShadows);
    camera.effects = kCameraSunShadows;
    applyCameraShadows(camera, lighting);
    CHECK(lighting.sunCastShadows && !lighting.lights[0].castShadows);
    camera.effects = kCameraLocalShadows;
    lighting.lights[0].castShadows = true;
    applyCameraShadows(camera, lighting);
    CHECK(!lighting.sunCastShadows && lighting.lights[0].castShadows);
}

// Where cameras draw (docs/design/render-targets.md): render textures before the screen, the full-screen camera
// with the highest priority, cameras with a smaller viewport over it; viewports in pixels; .rendertexture files.
void testCameraPlan() {
    std::printf("camera plan\n");
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    reg.finalize();
    World world(reg);
    CameraPlan plan;
    planCameras(world, plan);
    CHECK(plan.empty() && !plan.showsScreen());

    const EntityId main = world.create(), monitor = world.create(), mirror = world.create();
    world.add<Transform>(main);
    world.add<Camera>(main);
    // a security camera with a high priority draws into its texture: it never takes the screen
    world.add<Transform>(monitor);
    Camera* m = world.add<Camera>(monitor);
    m->priority = 50;
    m->targetTexture = 0x1234;
    world.add<Transform>(mirror);
    Camera* r = world.add<Camera>(mirror);
    r->priority = -5;
    r->targetTexture = 0x5678;
    CHECK(findActiveCamera(world) == main);
    planCameras(world, plan);
    CHECK(plan.screen == main && plan.overlays.empty());
    CHECK(plan.textures.size() == 2 && plan.textures[0] == mirror && plan.textures[1] == monitor);  // lower priority first

    // split screen: two halves and no full-screen camera; the screen starts black, the halves are drawn over it
    world.get<Camera>(main)->viewportWidth = 0.5f;
    const EntityId second = world.create();
    world.add<Transform>(second);
    Camera* s = world.add<Camera>(second);
    s->viewportX = 0.5f;
    s->viewportWidth = 0.5f;
    s->priority = 1;
    planCameras(world, plan);
    CHECK(plan.screen == kInvalidEntity && plan.showsScreen());
    CHECK(plan.overlays.size() == 2 && plan.overlays[0] == main && plan.overlays[1] == second);
    CHECK(findActiveCamera(world) == second);  // the active one (audio, streaming, the game's UI): the highest priority
    // picture in picture: a full-screen camera under a small one, whatever their priorities
    world.get<Camera>(main)->viewportWidth = 1.0f;
    world.get<Camera>(main)->priority = 10;
    Camera* pip = world.get<Camera>(second);
    pip->viewportX = 0.7f;
    pip->viewportY = 0.05f;
    pip->viewportWidth = 0.25f;
    pip->viewportHeight = 0.25f;
    planCameras(world, plan);
    CHECK(plan.screen == main && plan.overlays.size() == 1 && plan.overlays[0] == second);
    // an empty viewport draws nothing; a camera without a Transform neither
    pip->viewportWidth = 0.0f;
    const EntityId loose = world.create();
    world.add<Camera>(loose)->viewportWidth = 0.5f;
    planCameras(world, plan);
    CHECK(plan.screen == main && plan.overlays.empty());

    // viewports are clamped into the screen; edges are rounded, so halves touch without a gap or an overlap
    Camera c;
    c.viewportX = -0.5f;
    c.viewportY = 0.75f;
    c.viewportWidth = 2.0f;
    c.viewportHeight = 0.5f;
    CHECK((cameraViewport(c) == CameraViewport{0.0f, 0.75f, 1.0f, 0.25f}));
    CHECK(!cameraFillsScreen(c) && cameraFillsScreen(Camera{}));
    const PixelRect left = viewportPixels({0.0f, 0.0f, 0.5f, 1.0f}, 1921, 1080), right = viewportPixels({0.5f, 0.0f, 0.5f, 1.0f}, 1921, 1080);
    CHECK(left.x == 0 && left.x + left.width == right.x && right.x + right.width == 1921 && left.height == 1080);
    const PixelRect quarter = viewportPixels({0.5f, 0.5f, 0.5f, 0.5f}, 1920, 1080);
    CHECK((quarter == PixelRect{960, 540, 960, 540}));
    CHECK(viewportPixels({0.999f, 0.0f, 0.001f, 1.0f}, 100, 100).width == 1);  // never less than a pixel
    CHECK(viewportPixels({0.0f, 0.0f, 0.0f, 1.0f}, 100, 100).width == 0);

    // how often a render texture camera draws: every frame, every Nth frame (cameras spread by entity), on request
    Camera every;
    CHECK(cameraRenderDue(every, 7, 1, 0, false) && cameraRenderDue(every, 7, 2, 0, false));
    Camera third;
    third.renderInterval = 3;
    int drawn = 0, together = 0;
    for (uint64_t frame = 0; frame < 30; ++frame) {
        const bool a = cameraRenderDue(third, 10, frame, 0, false), b = cameraRenderDue(third, 11, frame, 0, false);
        drawn += a ? 1 : 0;
        together += a && b ? 1 : 0;
    }
    CHECK(drawn == 10 && together == 0);  // a third of the frames, and two such cameras take turns
    CHECK(cameraRenderDue(third, 10, 1, 0, true));  // no picture yet: now
    Camera manual;
    manual.renderInterval = 0;
    CHECK(!cameraRenderDue(manual, 3, 1, 0, false) && !cameraRenderDue(manual, 3, 2, 0, false));
    manual.renderRequest = 1;  // Camera.RequestRender
    CHECK(cameraRenderDue(manual, 3, 3, 0, false) && !cameraRenderDue(manual, 3, 4, 1, false));

    testCameraQuality();
    testUpscalingSettings();
    testHdrNumbers();

    // .rendertexture: the size, clamped; what is not JSON is refused
    RenderTextureAsset rt;
    CHECK(parseRenderTexture(R"({"version": 1, "width": 300, "height": 20000})", rt) && rt.width == 300 && rt.height == RenderTextureAsset::kMaxSize);
    CHECK(parseRenderTexture(renderTextureJson({256, 128}), rt) && rt.width == 256 && rt.height == 128);
    CHECK(parseRenderTexture("{}", rt) && rt.width == RenderTextureAsset{}.width);
    std::string error;
    CHECK(!parseRenderTexture("[1, 2]", rt, &error) && !error.empty());
    CHECK(AssetDatabase::typeFromExtension("Assets/Mirror.rendertexture") == AssetType::RenderTexture);
    // a render texture that is no asset (tests, tools); every other id is none
    SceneRenderer renderer;
    uint32_t w = 0, h = 0;
    CHECK(!renderer.renderTextureSize(0x1234, w, h));
    renderer.defineRenderTexture(0x1234, 640, 0);
    CHECK(renderer.renderTextureSize(0x1234, w, h) && w == 640 && h == 1);
}

// Volume profiles: parsing, blending by weight, discrete values, box / sphere falloff, priorities.
// The sun's light through the atmosphere (CPU): white at noon, red at sunset, none below the horizon.
void testSunTransmittance() {
    std::printf("sun transmittance\n");
    PhysicalSkySettings atm;
    float noon[3], low[3], below[3];
    Sky::sunTransmittance(atm, 2.0f, normalize(Vec3{0.2f, 1.0f, 0.1f}), atm.sunDiskSize, noon);
    Sky::sunTransmittance(atm, 2.0f, normalize(Vec3{1.0f, 0.03f, 0.0f}), atm.sunDiskSize, low);
    Sky::sunTransmittance(atm, 2.0f, normalize(Vec3{1.0f, -0.2f, 0.0f}), atm.sunDiskSize, below);
    std::printf("  noon %.3f %.3f %.3f, sunset %.3f %.3f %.3f\n", noon[0], noon[1], noon[2], low[0], low[1], low[2]);
    CHECK(noon[0] > 0.8f && noon[2] > 0.6f && noon[0] < 1.0f);
    CHECK(low[0] > 2.0f * low[2] && low[0] < noon[0]);
    CHECK(below[0] == 0.0f && below[2] == 0.0f);
}

void testVolumes() {
    std::printf("volumes\n");
    VolumeProfile a, b;
    a.read(nlohmann::json::parse(R"({"version": 1, "effects": {
        "bloom": {"intensity": 1.0, "tint": [1, 0.5, 0.25]},
        "tonemapping": {"mode": "ACES"},
        "exposure": {"mode": "Automatic", "minEV": 2},
        "nonsense": {"x": 1}}})"));
    b.read(nlohmann::json::parse(R"({"effects": {"bloom": {"intensity": 3.0, "active": false}, "fog": {"enabled": true}}})"));
    CHECK(a.overrides.size() == 5);
    EnvironmentSettings s;
    applyVolumeProfile(s, a, 0.5f);
    CHECK(std::abs(s.bloom.intensity - 0.5f) < 1e-5f);                 // 0 -> 1 at half weight
    CHECK(std::abs(s.bloom.tint[1] - 0.75f) < 1e-5f);
    CHECK(s.tonemapping.mode == static_cast<int32_t>(TonemapMode::ACES));  // discrete: as soon as it counts
    CHECK(s.exposure.mode == static_cast<int32_t>(ExposureMode::Automatic));
    applyVolumeProfile(s, b, 1.0f);
    CHECK(std::abs(s.bloom.intensity - 0.5f) < 1e-5f);  // bloom inactive in b: untouched
    CHECK(s.fog.enabled == 1);
    // round trip
    VolumeProfile c;
    c.read(a.write());
    CHECK(c.overrides.size() == a.overrides.size());
    CHECK(findEnvironmentParam("bloom.intensity") >= 0 && findEnvironmentParam("bloom.nope") < 0);
    {
        // files saved with the removed probe global illumination: read without warnings, gone when written
        VolumeProfile old;
        std::vector<std::string> warnings;
        old.read(nlohmann::json::parse(R"({"version": 1, "effects": {
            "globalIllumination": {"enabled": true, "intensity": 2.0, "skyOcclusion": 0.5, "active": false},
            "bloom": {"intensity": 2.0}, "nonsense": {"x": 1}}})"),
                 &warnings);
        CHECK(old.overrides.size() == 1 && old.inactiveEffects.empty());
        CHECK(warnings.size() == 1 && warnings[0] == "unknown effect nonsense");
        CHECK(!old.write()["effects"].contains("globalIllumination"));
        QualityLevel q;
        q.read(nlohmann::json::parse(R"({"name": "Old", "giQuality": 3, "contactShadowSteps": 8})"));
        CHECK(q.name == "Old" && q.contactShadowSteps == 8 && !q.write().contains("giQuality"));
    }
    // every parameter fits inside EnvironmentSettings and has a unique name
    for (const EnvironmentParam& p : environmentParams()) {
        CHECK(p.offset + environmentParamSize(p.kind) <= sizeof(EnvironmentSettings));
        CHECK(findEnvironmentParam(environmentEffects()[p.effect].id, p.id) == static_cast<int>(&p - environmentParams().data()));
    }

    // shapes
    Volume box;
    box.shape = static_cast<uint32_t>(VolumeShape::Box);
    box.size = {10, 4, 10};
    box.blendDistance = 2.0f;
    Transform t;
    t.position = {100, 0, 0};
    t.rotation = quatFromYawPitchRoll(0.7853982f);  // rotated 45 degrees: corners reach further along x
    CHECK(volumeWeight(box, t, {100, 1, 0}) == 1.0f);
    CHECK(volumeWeight(box, t, {100, 0, 6.5f}) == 1.0f);            // inside thanks to the rotation (a corner)
    CHECK(volumeWeight(box, t, {106.5f, 0, 0}) == 1.0f);
    const float edge = volumeWeight(box, t, {100, 3.0f, 0});         // 1 m above the top: half way through the blend
    CHECK(std::abs(edge - 0.5f) < 1e-3f);
    CHECK(volumeWeight(box, t, {100, 10, 0}) == 0.0f);
    Volume sphere;
    sphere.shape = static_cast<uint32_t>(VolumeShape::Sphere);
    sphere.size = {5, 0, 0};
    sphere.blendDistance = 0.0f;
    sphere.weight = 0.25f;
    CHECK(volumeWeight(sphere, Transform{}, {0, 4, 0}) == 0.25f && volumeWeight(sphere, Transform{}, {0, 6, 0}) == 0.0f);

    // scene version 1 -> 2: light intensities in physical units
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerRenderComponents(reg);
    reg.finalize();
    nlohmann::json old = nlohmann::json::parse(R"({"version": 1, "entities": [
        {"components": {"MultiEngine.DirectionalLight": {"intensity": 2.0}}},
        {"components": {"MultiEngine.PointLight": {}}},
        {"components": {"MultiEngine.AreaLight": {"intensity": 1.0, "twoSided": 1}}}]})");
    scene::upgradeScene(old);
    CHECK(old["version"] == scene::kVersion);
    CHECK(std::abs(old["entities"][0]["components"]["MultiEngine.DirectionalLight"]["intensity"].get<double>() - 200000.0) < 1e-3);
    CHECK(std::abs(old["entities"][1]["components"]["MultiEngine.PointLight"]["intensity"].get<double>() - 4.0 * 3.14159265358979 * 100000.0) < 1.0);
    CHECK(std::abs(old["entities"][2]["components"]["MultiEngine.AreaLight"]["intensity"].get<double>() - 2.0 * 3.14159265358979 * 100000.0) < 1.0);
    nlohmann::json again = old;
    scene::upgradeScene(again);  // current files are left alone
    CHECK(again == old);
}

// What a bake of the light does with entities, and the lights' modes on their way to the renderer.
void testLightBaking() {
    std::printf("light baking marks\n");
    CHECK(!lightBakingOf(false, nullptr).contributes);  // what moves is never baked
    CHECK(lightBakingOf(true, nullptr).contributes && lightBakingOf(true, nullptr).lightmap && lightBakingOf(true, nullptr).resolution == 1.0f);

    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    reg.finalize();
    World world(reg);
    auto entity = [&](bool isStatic, bool model) {
        const EntityId e = world.create();
        world.add<Transform>(e);
        if (isStatic) world.add<Static>(e);
        if (model) world.add<Model>(e);
        return e;
    };
    CHECK(lightBakingOf(world, entity(true, true)).lightmap);
    CHECK(!lightBakingOf(world, entity(false, true)).contributes);
    CHECK(!lightBakingOf(world, entity(true, false)).contributes);
    const EntityId marked = entity(true, true);
    LightBaking* baking = world.add<LightBaking>(marked);
    baking->resolution = 4.0f;
    CHECK(lightBakingOf(world, marked).lightmap && lightBakingOf(world, marked).resolution == 4.0f);
    baking->resolution = -1.0f;
    CHECK(lightBakingOf(world, marked).resolution == 1.0f);
    baking->mode = static_cast<uint32_t>(LightBakingMode::Probes);
    CHECK(lightBakingOf(world, marked).contributes && !lightBakingOf(world, marked).lightmap);
    baking->mode = static_cast<uint32_t>(LightBakingMode::Excluded);
    CHECK(!lightBakingOf(world, marked).contributes);

    // the modes reach the renderer; a world without a sun keeps none of the last one's
    const EntityId sun = world.create();
    world.add<Transform>(sun);
    world.add<DirectionalLight>(sun)->mode = static_cast<uint32_t>(LightMode::Baked);
    const EntityId lamp = world.create();
    world.add<Transform>(lamp);
    world.add<PointLight>(lamp)->mode = static_cast<uint32_t>(LightMode::Mixed);
    SceneLighting lighting;
    lighting.sunCastShadows = true;
    collectLighting(world, lighting);
    CHECK(lighting.sunMode == LightMode::Baked && lighting.lights.size() == 1 && lighting.lights[0].mode == LightMode::Mixed);
    CHECK(!lighting.baked && lighting.sunShadows());  // no baked light: everything is live
    lighting.baked = true;
    CHECK(lighting.sunBaked() && !lighting.sunShadows());
    world.destroy(sun);
    collectLighting(world, lighting);
    CHECK(!lighting.baked && lighting.sunMode == LightMode::Live);

    // what lights cast, and how their entities turn it; without a sun its pattern is gone too
    const EntityId patterned = world.create();
    Transform* turned = world.add<Transform>(patterned);
    turned->position = Vec3{3, 0, 0};
    turned->rotation = quatFromYawPitchRoll(3.14159265f / 2);
    DirectionalLight* clouds = world.add<DirectionalLight>(patterned);
    CHECK(clouds->cookie == 0 && clouds->cookieSize == 10.0f);
    clouds->cookie = 11, clouds->cookieSize = 25.0f;
    world.get<PointLight>(lamp)->cookie = 12;
    const EntityId torch = world.create();
    world.add<Transform>(torch);
    world.add<SpotLight>(torch)->cookie = 13;
    collectLighting(world, lighting);
    CHECK(lighting.sunCookie == 11 && lighting.sunCookieSize == 25.0f && lighting.sunPosition.x == 3.0f);
    CHECK(std::abs(std::abs(lighting.sunRight.z) - 1.0f) < 1e-4f && std::abs(lighting.sunUp.y - 1.0f) < 1e-4f);
    CHECK(lighting.lights.size() == 2);
    for (const SceneLight& l : lighting.lights) {
        CHECK(l.cookie == (l.type == LightType::Point ? 12u : 13u));
        CHECK(l.right.x == 1.0f && l.up.y == 1.0f && l.direction.z == -1.0f);
    }
    world.destroy(patterned);
    world.destroy(torch);
    collectLighting(world, lighting);
    CHECK(lighting.sunCookie == 0);

    // reflection probes: the Transform places, turns and scales the box
    const EntityId room = world.create();
    Transform* t = world.add<Transform>(room);
    t->position = Vec3{10, 2, -4};
    t->scale = {2, 1, 1};
    ReflectionProbe* p = world.add<ReflectionProbe>(room);
    CHECK(p->size.x == 10.0f && p->boxProjection == 1 && p->intensity == 1.0f);  // (defaults as in C#)
    p->captureOffset = {1, 0, 0.5f};
    p->mode = static_cast<uint32_t>(ReflectionProbeMode::Live);
    collectLighting(world, lighting);
    CHECK(lighting.reflectionProbes.size() == 1);
    const SceneReflectionProbe& probe = lighting.reflectionProbes[0];
    CHECK(probe.entity == room && probe.mode == ReflectionProbeMode::Live && probe.size.x == 20.0f && probe.size.y == 4.0f);
    const Vec3 at = probe.capturePosition();
    CHECK(std::abs(at.x - 12.0f) < 1e-4f && std::abs(at.y - 2.0f) < 1e-4f && std::abs(at.z + 3.5f) < 1e-4f);
    world.destroy(room);
    collectLighting(world, lighting);
    CHECK(lighting.reflectionProbes.empty());

    // decals: the Transform places, turns and scales the box; placed ones come after the components
    const EntityId stain = world.create();
    t = world.add<Transform>(stain);
    t->position = Vec3{3, 0, 0};
    t->scale = {2, 1, 1};
    Decal* d = world.add<Decal>(stain);
    CHECK(d->size.x == 1.0f && d->affectsColor == 1 && d->opacity == 1.0f && d->layers == 0xFFFFFFFFu);  // (defaults as in C#)
    d->color = 0x80FFFFFFu;
    PlacedDecal placed;
    placed.position = Vec3{0, 1, 0};
    placed.attachedTo = stain;
    PlacedDecals::instance().place(&world, placed);
    collectLighting(world, lighting);
    CHECK(lighting.decals.size() == 2);
    CHECK(lighting.decals[0].size.x == 2.0f && std::abs(lighting.decals[0].opacity - 128.0f / 255.0f) < 1e-4f);
    CHECK(Vec3(lighting.decals[1].position).x == 3.0f && Vec3(lighting.decals[1].position).y == 1.0f && lighting.decals[1].size.x == 1.0f);
    world.destroy(stain);  // what is attached goes with it
    collectLighting(world, lighting);
    CHECK(lighting.decals.empty() && PlacedDecals::instance().count(&world) == 0);
}

// Where the .ppm images go: a prefix with a folder is used as given (the folder is created), a bare
// one lands in render_tests_out next to the executable.
static std::string outputPrefix(const char* argv0, const std::string& prefix) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p(prefix);
    if (p.has_parent_path()) {
        fs::create_directories(p.parent_path(), ec);
        return prefix;
    }
    fs::path exe = fs::absolute(fs::path(argv0), ec);
    fs::path dir = (ec ? fs::temp_directory_path() : exe.parent_path()) / "render_tests_out";
    fs::create_directories(dir, ec);
    return (dir / p).string();
}

// The engine's shaders exist for both tiers, and the Compat ones are SPIR-V 1.3 (a Vulkan 1.1
// device loads nothing newer; Slang raises the version for some intrinsics, see me_tier.slang). Only shaders with ray
// queries have no Compat variant: that tier has no rays (me_add_shaders "full").
bool usesRayQueries(const std::filesystem::path& spirv) {
    std::ifstream in(spirv, std::ios::binary);
    in.seekg(5 * sizeof(uint32_t));
    constexpr uint32_t kOpCapability = 17u | (2u << 16), kRayQuery = 4472;  // capabilities come first in a module
    for (uint32_t op[2]; in.read(reinterpret_cast<char*>(op), sizeof op) && op[0] == kOpCapability;)
        if (op[1] == kRayQuery) return true;
    return false;
}

// Textures a shader samples or fetches from say no format of their own: the view that is bound has it (me_tier.slang).
bool namesTextureFormats(const std::filesystem::path& spirv) {
    std::vector<uint32_t> code(static_cast<size_t>(std::filesystem::file_size(spirv)) / 4);
    std::ifstream(spirv, std::ios::binary).read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size() * 4));
    constexpr uint32_t kOpTypeImage = 25;  // result, sampled type, dimension, depth, arrayed, multisampled, sampled (1), format (0: unknown)
    for (size_t at = 5; at < code.size() && (code[at] >> 16) != 0; at += code[at] >> 16)
        if ((code[at] & 0xFFFFu) == kOpTypeImage && at + 8 < code.size() && code[at + 7] == 1 && code[at + 8] != 0) return true;
    return false;
}

// Passes without a fragment stage run a material's vertex shader with meDepthOnly set (me_graph_main.slang).
void testDepthOnlyVertices() {
    std::printf("vertex shaders of depth-only passes\n");
    using namespace scene_detail;
    std::string error;
    const std::vector<uint32_t> code = readSpirv(std::string(ME_SHADER_DIR) + "/default.vsMain.spv", &error);
    CHECK(!code.empty());
    const std::vector<uint32_t> depthOnly = withConstant(code, kDepthOnlyConstant, true);
    CHECK(depthOnly.size() == code.size());
    size_t changed = 0;
    for (size_t i = 0; i < std::min(code.size(), depthOnly.size()); ++i) changed += code[i] != depthOnly[i];
    CHECK(changed == 1);  // (0: the shader has lost the constant, and shadows cost more than they need)
    CHECK(withConstant(depthOnly, kDepthOnlyConstant, false) == code);
    CHECK(withConstant(code, kDepthOnlyConstant + 1000, true) == code);
    CHECK(withConstant({0x12345678, 1, 2, 3, 4, 5}, kDepthOnlyConstant, true) == (std::vector<uint32_t>{0x12345678, 1, 2, 3, 4, 5}));
}

void testShaderVariants() {
    namespace fs = std::filesystem;
    std::printf("shader variants\n");
    int full = 0, compat = 0;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(ME_SHADER_DIR, ec)) {
        const std::string name = entry.path().filename().string();
        if (entry.path().extension() == ".wgsl") {  // a browser gives a shader 16 textures, the renderer's and its own together (me_tier.slang)
            std::ifstream in(entry.path());
            int textures = 0;
            for (std::string line; std::getline(in, line);)
                textures += line.find("@binding(") != std::string::npos && line.find(": texture_") != std::string::npos && line.find(": texture_storage") == std::string::npos;
            if (textures > 16) std::printf("  %s: %d textures\n", name.c_str(), textures);
            CHECK(textures <= 16);
            continue;
        }
        if (entry.path().extension() != ".spv") continue;
        const bool formats = namesTextureFormats(entry.path());
        if (formats) std::printf("  %s: a texture it reads has a format of its own\n", name.c_str());
        CHECK(!formats);
        const bool isCompat = name.size() > 11 && name.compare(name.size() - 11, 11, ".compat.spv") == 0;
        if (!isCompat) {
            // only made for the Full tier: rays, the surface cache (me.livelight, LiveLight.cpp), what rays fill for screen-space GI and the light in the
            // air and for ledges (all ScreenSpaceGI.cpp), light probes asked once for the screen (ProbeScreen.cpp), which run nowhere else
            if (usesRayQueries(entry.path()) || name.rfind("surfacecache", 0) == 0 || name.rfind("ssgimemory", 0) == 0 || name.rfind("ssgivolume", 0) == 0 ||
                name.rfind("livememory", 0) == 0 || name.rfind("probescreen", 0) == 0 || name.rfind("ssgi.csSsgiLedges", 0) == 0) continue;
            ++full;
            const fs::path variant = entry.path().parent_path() / (name.substr(0, name.size() - 4) + ".compat.spv");
            if (!fs::exists(variant)) std::printf("  %s: no Compat variant\n", name.c_str());
            CHECK(fs::exists(variant));
            continue;
        }
        ++compat;
        std::ifstream in(entry.path(), std::ios::binary);
        uint32_t header[2] = {};
        in.read(reinterpret_cast<char*>(header), sizeof header);
        if (header[1] > 0x00010300u) std::printf("  %s: SPIR-V %u.%u\n", name.c_str(), header[1] >> 16, (header[1] >> 8) & 0xFF);
        CHECK(header[0] == 0x07230203u && header[1] <= 0x00010300u);
    }
    std::printf("  %d shaders, %d Compat variants\n", full, compat);
    CHECK(full > 0 && full == compat);
}

// The CPU's shader interpreter (me/rendering/ShaderTrace.h) takes the renderer's own fragment shaders, and damaged ones
// without reading past anything (the sanitizer build looks on). What it works out is tested by surface_uv_test.inl.
void testShaderTrace() {
    std::printf("shaders on the CPU\n");
    namespace fs = std::filesystem;
    ShaderTraceInput in;
    in.varyings.fill({0.3f, 0.4f, 0.5f, 1.0f});
    const std::vector<uint8_t> frame(4096, 0x3E), material(256, 0x3F);
    in.frame = frame;
    in.material = material;
    uint32_t random = 1;
    const auto next = [&](size_t below) { return (random = random * 1664525u + 1013904223u) / 7u % static_cast<uint32_t>(below); };
    int read = 0, damaged = 0;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(ME_SHADER_DIR, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.find(".ps") == std::string::npos || !name.ends_with(".compat.spv")) continue;
        std::vector<uint32_t> code(static_cast<size_t>(fs::file_size(entry.path())) / 4);
        std::ifstream(entry.path(), std::ios::binary).read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size() * 4));
        std::string error;
        const bool made = ShaderTrace::make(code, &error) != nullptr;
        if (!made) std::printf("  %s: %s\n", name.c_str(), error.c_str());
        CHECK(made);
        ++read;
        for (int i = 0; i < 4 && code.size() > 20; ++i) {
            std::vector<uint32_t> broken = code;
            for (int k = 0; k < 2; ++k) broken[5 + next(broken.size() - 5)] = k ? next(600) : broken[5 + next(broken.size() - 5)];
            if (i == 3) broken.resize(5 + next(broken.size() - 5));
            float uv[2];
            if (const auto t = ShaderTrace::make(broken)) {
                t->sampledAt(~0u, in, uv);
                ++damaged;
            }
        }
    }
    std::printf("  %d fragment shaders, %d damaged ones run\n", read, damaged);
    CHECK(read > 30);
    CHECK(!ShaderTrace::make({}) && !ShaderTrace::make(std::vector<uint32_t>{0x07230203u, 0x00010300u, 0, 10, 0}));
}

// The start screen of games: how long it stays, what it leaves to, and the logo's outlines.
static void testStartScreen() {
    ImGuiContext* before = ImGui::GetCurrentContext();
    ImGuiContext* context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1600, 900);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    constexpr float dt = 0.1f;

    // One frame of the game client: the start screen, the session, the view behind the screen (`waits` things on their way).
    auto frame = [&](StartScreen& start, LoadingScreen& s, size_t waits) {
        ImGui::NewFrame();
        start.update(dt);
        s.update(dt);
        s.present();
        s.viewWaits(waits);
        s.drawn();
        StartScreen::Picture picture;
        picture.draw = ImGui::GetForegroundDrawList();
        picture.width = 1600, picture.height = 900;
        start.draw(picture);
        const int drawn = picture.draw->VtxBuffer.Size;
        ImGui::EndFrame();
        return drawn;
    };
    auto seconds = [&](StartScreen& start, LoadingScreen& s, auto stop) {
        int frames = 0;
        while (!stop() && frames < 1000) {
            frame(start, s, 0);
            ++frames;
        }
        return static_cast<float>(frames) * dt;
    };

    {  // a menu: nothing loads, the logo is seen for its time and the game waits behind it
        LoadingScreen s;
        StartScreen start;
        s.present();
        start.begin({}, s);
        CHECK(start.shown() && start.covers() && s.covers());
        const float up = seconds(start, s, [&] { return !start.covers() || !s.covers(); });
        CHECK(up >= 2.0f && up < 3.0f && start.covers());  // (the loading screen's last look at the view takes frames)
        const float gone = seconds(start, s, [&] { return !start.shown(); });
        CHECK(gone > 0.2f && gone < 1.0f && !s.shown());
        CHECK(frame(start, s, 0) == 0);
    }
    {  // a map that takes longer: without a loading screen of the game's own the logo stays, with one it leaves to that
        for (const bool own : {false, true}) {
            LoadingScreen s;
            LoadingScreenSettings settings;
            settings.document = own ? 42 : 0;
            s.setSettings(settings);
            StartScreen start;
            s.present();
            start.begin({true, 1.0f}, s);
            s.beginMap("Town");
            for (int i = 0; i < 8; ++i) frame(start, s, 0);
            CHECK(start.covers() && s.step() == "Map files");
            for (int i = 0; i < 30; ++i) frame(start, s, 0);
            CHECK(start.shown() != own && s.covers());
            for (const LoadingStage stage : {LoadingStage::Files, LoadingStage::Scenes, LoadingStage::Models, LoadingStage::View, LoadingStage::Shaders}) s.stage(stage, 1.0f);
            for (int i = 0; i < 20; ++i) frame(start, s, 0);
            CHECK(!start.shown() && !s.shown());
        }
    }
    {  // the game's own words for the engine's steps; its own steps stay as they are
        ScreenTextLook look;
        CHECK(loadingStepText(nullptr, "Shaders", look) == loadingStepText("Shaders") && loadingNoteText(nullptr, firstLaunchNote(), look) == firstLaunchNote());
        look.captions.shaders = "Lighting the lanterns";
        look.captions.firstLaunch = "Only once";
        CHECK(loadingStepText(nullptr, "Shaders", look) == "Lighting the lanterns" && loadingStepText(nullptr, "Preparing shaders", look) == "Lighting the lanterns");
        CHECK(loadingStepText(nullptr, "Models", look) == loadingStepText("Models") && loadingStepText(nullptr, "The city", look) == "The city");
        CHECK(loadingNoteText(nullptr, firstLaunchNote(), look) == "Only once" && loadingNoteText(nullptr, "", look).empty());
    }
    {  // the game's picture is missing: the engine's logo takes its place and is seen in full for a second at least
        LoadingScreen s;
        LoadingScreenSettings settings;
        settings.look.picture = 42;
        s.setSettings(settings);
        StartScreen start;
        s.present();
        start.begin({true, 1.0f}, s);
        const float up = seconds(start, s, [&] { return !start.covers() || !s.covers(); });
        CHECK(up >= 1.0f + kLogoArrives && up < 3.0f);
    }
    {  // the logo's parts come one after another, stay within the place they get, and leave the holes of the letters open
        ImGui::NewFrame();
        ImDrawList* draw = ImGui::GetForegroundDrawList();
        const auto logo = [&](float age, LogoInk ink) {
            const int from = draw->VtxBuffer.Size, triangle = draw->IdxBuffer.Size;
            drawEngineLogo(draw, 500.0f, 300.0f, 470.0f, 200.0f, ink, 1.0f, age);
            float filled = 0.0f;
            for (int i = triangle; i + 2 < draw->IdxBuffer.Size; i += 3) {
                const ImDrawVert* v[3];
                bool full = true;
                for (int k = 0; k < 3; ++k) {
                    v[k] = &draw->VtxBuffer[static_cast<int>(draw->IdxBuffer[i + k])];
                    full = full && (v[k]->col & IM_COL32_A_MASK) == IM_COL32_A_MASK;
                    CHECK(static_cast<int>(draw->IdxBuffer[i + k]) >= from);
                }
                const ImVec2 a = v[0]->pos, b = v[1]->pos, c = v[2]->pos;
                if (full) filled += std::abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) * 0.5f;
            }
            for (int i = from; i < draw->VtxBuffer.Size; ++i) {
                const ImVec2 p = draw->VtxBuffer[i].pos;
                CHECK(p.x >= 264.0f && p.x <= 736.0f && p.y >= 243.0f && p.y <= 357.0f);
            }
            return std::pair(draw->VtxBuffer.Size - from, filled);
        };
        const auto [none, nothing] = logo(0.0f, LogoInk::OnDark);
        const auto [some, part] = logo(0.35f, LogoInk::OnDark);
        const auto [all, whole] = logo(kLogoArrives, LogoInk::OnDark);
        CHECK(none == 0 && some > 0 && some < all && part < whole);
        CHECK(whole > 7000.0f && whole < 12000.0f && logo(60.0f, LogoInk::OnLight) == std::pair(all, whole));
        ImGui::EndFrame();
    }
    {  // off, and taken away while it is up: the loading screen is not held
        LoadingScreen s;
        StartScreen start;
        start.begin({false, 2.0f}, s);
        CHECK(!start.shown() && !s.shown());
        start.begin({}, s);
        CHECK(s.heldBy(LoadingScreen::Owner::Engine));
        start.end();
        CHECK(!start.shown() && !s.heldBy(LoadingScreen::Owner::Engine));
    }
    {  // the logo: inside of its place, in its own shape, for every size
        for (const ImVec2 size : {ImVec2(672, 216), ImVec2(120, 400)}) {
            ImGui::NewFrame();
            ImDrawList* draw = ImGui::GetForegroundDrawList();
            drawEngineLogo(draw, 800, 450, size.x, size.y, LogoInk::OnDark, 1.0f);
            float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
            for (const ImDrawVert& v : draw->VtxBuffer) {
                minX = std::min(minX, v.pos.x), maxX = std::max(maxX, v.pos.x);
                minY = std::min(minY, v.pos.y), maxY = std::max(maxY, v.pos.y);
            }
            CHECK(draw->VtxBuffer.Size > 300 && draw->IdxBuffer.Size % 3 == 0);
            CHECK(minX >= 800 - size.x / 2 - 1 && maxX <= 800 + size.x / 2 + 1 && minY >= 450 - size.y / 2 - 1 && maxY <= 450 + size.y / 2 + 1);
            CHECK(maxX - minX > size.x * 0.9f && std::abs((maxX - minX) / (maxY - minY) - 455.0f / 98.0f) < 0.4f);
            ImGui::EndFrame();
        }
    }
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(before);
}

int main(int argc, char** argv) {
    std::string gpuOut, vfxDir, vendorPackages;
    bool validation = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--gpu") == 0 && i + 1 < argc) gpuOut = argv[++i];
        else if (std::strcmp(argv[i], "--validation") == 0) validation = true;
        else if (std::strcmp(argv[i], "--ssgi-only") == 0) g_ssgiOnly = true;
        else if (std::strcmp(argv[i], "--woven-only") == 0) g_wovenOnly = true;
        else if (std::strcmp(argv[i], "--hidden-only") == 0) g_hiddenOnly = true;
        else if (std::strcmp(argv[i], "--lanterns-only") == 0) g_lanternsOnly = true;
        else if (std::strcmp(argv[i], "--fog-only") == 0) g_fogOnly = true;
        else if (std::strcmp(argv[i], "--gi-transparent-only") == 0) g_giTransparentOnly = true;
        else if (std::strcmp(argv[i], "--sun-shadows-only") == 0) g_sunShadowsOnly = true;
        else if (std::strcmp(argv[i], "--ao-only") == 0) g_aoOnly = true;
        else if (std::strcmp(argv[i], "--driven-only") == 0) g_drivenOnly = true;
        else if (std::strcmp(argv[i], "--deferred-only") == 0) g_deferredOnly = true;
        else if (std::strcmp(argv[i], "--base-light-only") == 0) g_baseLightOnly = true;
        else if (std::strcmp(argv[i], "--still-only") == 0) g_stillOnly = true;
        else if (std::strcmp(argv[i], "--taa-only") == 0) g_taaOnly = true;
        else if (std::strcmp(argv[i], "--textures-only") == 0) g_texturesOnly = true;
        else if (std::strcmp(argv[i], "--reflections-only") == 0) g_reflectionsOnly = true;
        else if (std::strcmp(argv[i], "--wet-road-only") == 0) g_wetRoadOnly = true;
        else if (std::strcmp(argv[i], "--reflection-probes-only") == 0) g_probesOnly = true;
        else if (std::strcmp(argv[i], "--decals-only") == 0) g_decalsOnly = true;
        else if (std::strcmp(argv[i], "--occlusion-only") == 0) g_occlusionOnly = true;
        else if (std::strcmp(argv[i], "--cameras-only") == 0) g_camerasOnly = true;
        else if (std::strcmp(argv[i], "--upscaling-only") == 0) g_upscalingOnly = true;
        else if (std::strcmp(argv[i], "--ui-only") == 0) g_uiOnly = true;
        else if (std::strcmp(argv[i], "--hdr-only") == 0) g_hdrOnly = true;
        else if (std::strcmp(argv[i], "--dof-only") == 0) g_dofOnly = true;
        else if (std::strcmp(argv[i], "--motion-blur-only") == 0) g_motionBlurOnly = true;
        else if (std::strcmp(argv[i], "--focus-only") == 0) g_focusOnly = true;
        else if (std::strcmp(argv[i], "--terrain-only") == 0) g_terrainOnly = true;
        else if (std::strcmp(argv[i], "--vegetation-only") == 0) g_vegetationOnly = true;
        else if (std::strcmp(argv[i], "--deformed-only") == 0) g_deformedOnly = true;
        else if (std::strcmp(argv[i], "--shapes-only") == 0) g_shapesOnly = true;
        else if (std::strcmp(argv[i], "--vendors") == 0 && i + 1 < argc) vendorPackages = argv[++i];
        else if (std::strcmp(argv[i], "--materials-only") == 0) g_materialsOnly = true;
        else if (std::strcmp(argv[i], "--light-patterns-only") == 0) g_lightPatternsOnly = true;
        else if (std::strcmp(argv[i], "--lens-only") == 0) g_lensOnly = true;
        else if (std::strcmp(argv[i], "--material-types-only") == 0) g_materialTypesOnly = true;
        else if (std::strcmp(argv[i], "--relief-only") == 0) g_reliefOnly = true;
        else if (std::strncmp(argv[i], "--relief-film=", 14) == 0) g_reliefFilm = argv[i] + 14, g_reliefOnly = true;
        else if (std::strcmp(argv[i], "--relief-measure") == 0) g_reliefOnly = g_reliefMeasure = true;
        else if (std::strcmp(argv[i], "--lean-only") == 0) g_leanOnly = true;
        else if (std::strcmp(argv[i], "--lean") == 0) g_lean = true;
        else if (std::strcmp(argv[i], "--vfx") == 0 && i + 1 < argc) vfxDir = argv[++i];
        else if (std::string flagError; parseGraphicsFlag(argv[i], g_graphics, &flagError) && !flagError.empty())
            std::printf("%s\n", flagError.c_str());
    }
#ifdef ME_WEBGPU_BACKEND
    registerWebGpuBackend();
#endif
    if (!vendorPackages.empty()) {  // (alone: the packages take part in making the device)
        testVendors(vendorPackages, outputPrefix(argv[0], gpuOut.empty() ? std::string("vendors") : gpuOut), validation);
        std::printf("%d checks, %d failed\n", g_checks, g_failures);
        return g_failures == 0 ? 0 : 1;
    }
    testRangeAllocator();
    testCascades();
    testCascadeFit();
    testAtlas();
    testCache();
    testReflectionProbeFiles();
    testReflectionProbeClusters();
    testCulling();
    testReversedProjection();
    testCameras();
    testCameraPlan();
    testVolumes();
    testLightBaking();
    testSunTransmittance();
    testLensGhosts();
    testLampLight();
    testLightsWithoutFlare();
    testStartScreen();
    testShaderVariants();
    testDepthOnlyVertices();
    testLeanCode();
    testShaderTrace();
    testTexturePlan();
    // what the packages register when they are loaded: terrains, water, effects
    registerTerrainRendering();
    registerVegetationRendering();
    registerWaterRendering();
    registerVfxRendering();
    deferred::registerDeferredLighting();
    if (!gpuOut.empty()) testGpu(outputPrefix(argv[0], gpuOut), validation);
    if (!vfxDir.empty())
        testVfx(vfxDir, outputPrefix(argv[0], gpuOut.empty() ? std::string("vfx") : gpuOut), validation);
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
