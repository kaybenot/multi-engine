// Renderer benchmark: fixed scenes and a fixed camera at 1920x1080, measured over many frames.
//
//   render_bench [--scene simple|many|outdoor|vfx|all] [--frames N] [--warmup N] [--vfx <dir of .vfxc>]
//                [--out <folder>] [--validation] [--runs N] [--shaders <dir>] [--compare <folder>]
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

#include "TerrainRenderer.h"
#include "TerrainRendering.h"
#include "VfxRendering.h"
#include "WaterRenderer.h"
#include "WaterRendering.h"
#include "me/assets/Mesh.h"
#include "me/core/Log.h"
#include "me/render/AppWindow.h"
#ifdef ME_WEBGPU_BACKEND
#include "me/render/WebGpuBackend.h"
#endif
#include "me/render/SceneRenderer.h"
#include "me/terrain/TerrainStore.h"
#include "me/vfx/VfxEffect.h"

using namespace me;
using namespace me::render;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t W = 1920, H = 1080;
int g_vulkanErrors = 0;

void sink(LogLevel level, std::string_view message) {
    if (level == LogLevel::Error && message.find("[vulkan]") != std::string_view::npos) ++g_vulkanErrors;
    if (level >= LogLevel::Warn) std::fprintf(stderr, "%.*s\n", static_cast<int>(message.size()), message.data());
}

DrawItem box(Vec3 position, Vec3 scale, float r, float g, float b, MeshHandle mesh = 0) {
    DrawItem item;
    item.mesh = mesh;
    SceneInstance& in = item.instance;
    in.position[0] = position.x;
    in.position[1] = position.y;
    in.position[2] = position.z;
    in.scale[0] = scale.x;
    in.scale[1] = scale.y;
    in.scale[2] = scale.z;
    in.color[0] = r;
    in.color[1] = g;
    in.color[2] = b;
    in.color[3] = 1.0f;
    return item;
}

// Deterministic pseudo random numbers (the same scene on every run and machine).
struct Rng {
    uint32_t s = 12345;
    float next() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return static_cast<float>(s & 0xFFFFFF) / static_cast<float>(0xFFFFFF);
    }
    float range(float a, float b) { return a + (b - a) * next(); }
};

struct Scene {
    std::string name;
    SceneView view;
    std::vector<DrawItem> items;
    QualityLevel quality;
    ShadowSettings shadows;
    // Moving things (characters): called before every frame with the scene's clock.
    std::function<void(Scene&, float)> animate;
    std::vector<float> palettes;  // bone palettes of the skinned items (animate fills them)
    // > 0: the sun goes once around the sky in this many seconds (azimuth 360 degrees, elevation
    // 15..65 degrees and back): the "moving sun" variant of a scene (<name>_sun).
    float sunCycle = 0.0f;
};

void camera(SceneView& v, Vec3 eye, Vec3 target, float farPlane = 2000.0f) {
    v.cameraPosition = eye;
    v.view = lookAt(eye, target, {0, 1, 0});
    v.fovY = 1.0472f;
    v.nearPlane = 0.1f;
    v.farPlane = farPlane;
    v.projection = perspective(v.fovY, static_cast<float>(W) / static_cast<float>(H), v.nearPlane, v.farPlane);
    v.drawGrid = false;
}

// What a game's volume usually turns on: automatic exposure, ACES, bloom, physical sky.
void gameLook(EnvironmentSettings& e) {
    e.exposure.mode = static_cast<int32_t>(ExposureMode::Automatic);
    e.tonemapping.mode = static_cast<int32_t>(TonemapMode::ACES);
    e.bloom.intensity = 0.3f;
    e.sky.type = static_cast<int32_t>(SkyType::Physical);
}

Scene simpleScene() {
    Scene s;
    s.name = "simple";
    camera(s.view, {0, 14, 16}, {0, 0, 1});
    gameLook(s.view.environment);
    s.items = {box({0, -0.1f, 0}, {40, 0.1f, 40}, 0.8f, 0.8f, 0.8f), box({0, 0, 0}, {1, 2, 1}, 0.9f, 0.5f, 0.3f),
               box({3, 0, -3}, {1.5f, 1, 1.5f}, 0.4f, 0.6f, 0.9f), box({-6, 0, 0}, {1, 1.5f, 1}, 0.5f, 0.9f, 0.4f),
               box({6, 0, 4.5f}, {1, 2, 1}, 0.9f, 0.9f, 0.4f)};
    return s;
}

// Many objects of many meshes (draw calls, instancing, culling, shadows) and many lights.
Scene manyScene(SceneRenderer& renderer) {
    Scene s;
    s.name = "many";
    camera(s.view, {0, 25, 70}, {0, 0, 0});
    gameLook(s.view.environment);
    s.view.environment.ambientOcclusion.intensity = 1.0f;
    std::vector<MeshHandle> meshes;
    for (int i = 0; i < 48; ++i) meshes.push_back(renderer.addMesh(makeSphereMesh(0.5f, 12 + i, 6 + i / 2)));
    meshes.push_back(0);  // the cube
    Rng rng;
    s.items.push_back(box({0, -0.1f, 0}, {200, 0.1f, 200}, 0.7f, 0.7f, 0.7f));
    for (int i = 0; i < 6000; ++i) {
        const float x = rng.range(-90, 90), z = rng.range(-90, 90), size = rng.range(0.4f, 2.5f);
        DrawItem it = box({x, 0, z}, {size, size * rng.range(0.5f, 3.0f), size}, rng.next(), rng.next(), rng.next(),
                          meshes[static_cast<size_t>(rng.next() * static_cast<float>(meshes.size() - 1) + 0.5f)]);
        it.entity = static_cast<uint32_t>(i + 1);
        s.items.push_back(it);
    }
    constexpr float kLumens = 4.0f * 3.14159265f * 100000.0f;
    for (int i = 0; i < 400; ++i) {
        SceneLight l;
        l.id = static_cast<uint64_t>(i + 1);
        l.type = i % 4 == 0 ? LightType::Spot : LightType::Point;
        l.position = {rng.range(-90, 90), rng.range(1, 6), rng.range(-90, 90)};
        l.direction = normalize(Vec3{rng.range(-1, 1), -2, rng.range(-1, 1)});
        l.color[0] = rng.range(0.3f, 1);
        l.color[1] = rng.range(0.3f, 1);
        l.color[2] = rng.range(0.3f, 1);
        l.intensity = rng.range(2, 10) * kLumens;
        l.range = rng.range(5, 15);
        l.castShadows = i < 24;
        s.view.lighting.lights.push_back(l);
    }
    s.view.lighting.sunIntensity = 20000.0f;  // late afternoon: the local lights show
    return s;
}

// Terrain + ocean + volumetric clouds + volumetric fog + screen-space effects.
Scene outdoorScene() {
    Scene s;
    s.name = "outdoor";
    camera(s.view, {0, 40, 0}, {300, 10, 300}, 5000.0f);
    EnvironmentSettings& e = s.view.environment;
    gameLook(e);
    e.clouds.enabled = 1;
    e.fog.enabled = 1;
    e.fog.volumetric = 1;
    e.fog.meanFreePath = 600.0f;
    e.fog.maxHeight = 80.0f;
    e.ambientOcclusion.intensity = 1.0f;
    e.ssr.enabled = 1;
    s.quality.cloudsQuality = 2;

    auto data = std::make_shared<TerrainData>();
    data->create(1025, 1024.0f, 0.0f);
    std::vector<float>& h = data->finalHeights();
    const uint32_t n = data->resolution();
    for (uint32_t z = 0; z < n; ++z)
        for (uint32_t x = 0; x < n; ++x) {
            const float fx = static_cast<float>(x) / static_cast<float>(n), fz = static_cast<float>(z) / static_cast<float>(n);
            float v = 0, amp = 30, freq = 3;
            for (int o = 0; o < 5; ++o, amp *= 0.45f, freq *= 2.1f)
                v += amp * std::sin(fx * freq * 6.28318f + static_cast<float>(o)) * std::cos(fz * freq * 5.1f + static_cast<float>(o) * 1.7f);
            h[size_t{z} * n + x] = v + 10.0f;
        }
    data->baseHeights() = h;
    data->finalChangedAll();
    TerrainStore::instance().put(0xBE7C4001, data);
    auto terrains = std::make_shared<std::vector<SceneTerrain>>();
    SceneTerrain t;
    t.terrain.data = 0xBE7C4001;
    t.position = {-200, -15, -200};
    t.entity = 1;
    terrains->push_back(t);
    s.view.lighting.extensions["me.terrain"] = terrains;

    auto waters = std::make_shared<SceneWaters>();
    SceneWater ocean;
    ocean.surface.type = static_cast<uint32_t>(WaterType::Ocean);
    ocean.position = {0, 0, 0};
    ocean.entity = 2;
    waters->waters = {ocean};
    waters->time = 12.5;
    s.view.lighting.extensions["me.water"] = waters;

    Rng rng;
    for (int i = 0; i < 300; ++i) {
        const float x = rng.range(50, 500), z = rng.range(50, 500);
        s.items.push_back(box({x, rng.range(0, 30), z}, {2, rng.range(3, 12), 2}, 0.5f, 0.4f, 0.3f));
    }
    return s;
}

Scene vfxScene(size_t effects) {
    Scene s;
    s.name = "vfx";
    camera(s.view, {0, 6, 22}, {0, 1.5f, 0}, 300.0f);
    gameLook(s.view.environment);
    s.view.lighting.sunIntensity = 2000.0f;  // dusk: emission and particle lights show
    s.view.lighting.ambientIntensity = 1500.0f;
    s.items = {box({0, -0.1f, 0}, {60, 0.1f, 60}, 0.6f, 0.6f, 0.6f)};
    const int perRow = 4;
    for (size_t i = 0; i < effects; ++i) {
        SceneEffect fx;
        fx.id = 1000 + i;
        fx.asset = i + 1;
        fx.seed = 7;
        fx.entity = static_cast<uint32_t>(100 + i);
        fx.position = {(static_cast<float>(i % perRow) - 1.5f) * 6.0f, 0, -static_cast<float>(i / perRow) * 6.0f};
        DrawItem pillar = box(fx.position, {0.5f, 1.0f, 0.5f}, 0.3f, 0.3f, 0.35f);
        pillar.entity = fx.entity;  // Position: Mesh samples this model
        s.items.push_back(pillar);
        s.view.lighting.effects.push_back(fx);
    }
    return s;
}

// A room with a window (walls 0.3 m thick, interior x -5..5, z -4..4, y 0..3.5), a red wall (colored
// bounce light), furniture and a shadowed lamp; the sun shines in through the window. The camera is
// inside: what global illumination and light leaking are about.
Scene interiorScene() {
    Scene s;
    s.name = "interior";
    camera(s.view, {-4.4f, 1.6f, -2.6f}, {2.5f, 0.8f, 3.0f}, 500.0f);
    gameLook(s.view.environment);
    s.view.environment.ambientOcclusion.intensity = 1.0f;
    s.view.lighting.sunDirection = normalize(Vec3{0.25f, 0.55f, 1.0f});  // from +z: through the window onto the floor
    const float wall[3] = {0.8f, 0.78f, 0.74f};
    auto w = [&](Vec3 p, Vec3 size) { s.items.push_back(box(p, size, wall[0], wall[1], wall[2])); };
    s.items.push_back(box({0, -0.4f, 0}, {200, 0.1f, 200}, 0.45f, 0.5f, 0.35f));  // the ground outside
    w({0, -0.3f, 0}, {10.6f, 0.3f, 8.6f});     // floor
    w({0, 3.5f, 0}, {10.6f, 0.3f, 8.6f});      // ceiling
    w({0, 0, -4.15f}, {10.6f, 3.5f, 0.3f});    // back wall
    w({-5.15f, 0, 0}, {0.3f, 3.5f, 8.6f});     // left wall
    s.items.push_back(box({5.15f, 0, 0}, {0.3f, 3.5f, 8.6f}, 0.85f, 0.08f, 0.06f));  // red wall
    w({-3.25f, 0, 4.15f}, {3.5f, 3.5f, 0.3f}); // the window wall: left of the window
    w({3.25f, 0, 4.15f}, {3.5f, 3.5f, 0.3f});  // right of it
    w({0, 0, 4.15f}, {3.0f, 1.0f, 0.3f});      // below
    w({0, 2.5f, 4.15f}, {3.0f, 1.0f, 0.3f});   // above
    s.items.push_back(box({0.5f, 0.75f, 0.5f}, {2.0f, 0.08f, 1.0f}, 0.55f, 0.35f, 0.2f));  // table top
    for (int i = 0; i < 4; ++i)
        s.items.push_back(box({0.5f + ((i & 1) ? 0.9f : -0.9f), 0, 0.5f + ((i & 2) ? 0.4f : -0.4f)}, {0.08f, 0.75f, 0.08f}, 0.5f, 0.3f, 0.18f));
    s.items.push_back(box({-3.0f, 0, -3.65f}, {1.5f, 2.2f, 0.6f}, 0.3f, 0.45f, 0.7f));  // cupboard against the back wall
    s.items.push_back(box({3.5f, 0, -2.5f}, {1.2f, 0.5f, 2.0f}, 0.75f, 0.7f, 0.6f));    // bed
    s.items.push_back(box({-2.0f, 0, 2.0f}, {0.5f, 3.5f, 0.5f}, 0.7f, 0.7f, 0.7f));     // pillar
    Rng rng;
    for (int i = 0; i < 60; ++i)  // outside: rocks and posts the window looks at
        s.items.push_back(box({rng.range(-30, 30), -0.3f, rng.range(8, 50)}, {rng.range(0.5f, 2), rng.range(0.5f, 4), rng.range(0.5f, 2)}, 0.5f,
                              0.5f, 0.45f));
    SceneLight lamp;
    lamp.id = 1;
    lamp.type = LightType::Point;
    lamp.position = {-3.0f, 2.8f, 1.0f};
    lamp.intensity = 800.0f;  // lumens: a 60 W bulb
    lamp.range = 9.0f;
    lamp.color[1] = 0.85f;
    lamp.color[2] = 0.65f;
    lamp.castShadows = true;
    s.view.lighting.lights.push_back(lamp);
    return s;
}

// A dense forest: trunks, canopies of spheres, thin leaf cards (thin objects for contact shadows)
// and undergrowth; the camera at eye height inside it.
// clipLeaves: a material with alpha clip (shaders/defaultclip.slang): the leaf cards become bigger and
// alpha-clipped (foliage as games draw it), 10 per tree; 0: 2 cm thin boxes of the default material.
Scene forestScene(SceneRenderer& renderer, MaterialHandle clipLeaves = 0) {
    Scene s;
    s.name = "forest";
    camera(s.view, {0, 1.7f, 0}, {40, 4, 60}, 1500.0f);
    gameLook(s.view.environment);
    s.view.environment.ambientOcclusion.intensity = 1.0f;
    s.view.lighting.sunDirection = normalize(Vec3{-0.5f, 0.75f, 0.4f});
    const MeshHandle sphere = renderer.addMesh(makeSphereMesh(0.5f, 16, 8));
    s.items.push_back(box({0, -0.1f, 0}, {400, 0.1f, 400}, 0.3f, 0.4f, 0.2f));
    Rng rng;
    for (int i = 0; i < 2500; ++i) {
        const float x = rng.range(-120, 120), z = rng.range(-120, 120);
        if (x * x + z * z < 4.0f) continue;  // not in the camera
        const float height = rng.range(4, 9), crown = rng.range(1.8f, 3.2f);
        s.items.push_back(box({x, 0, z}, {0.35f, height, 0.35f}, 0.35f, 0.25f, 0.15f));
        for (int c = 0; c < 3; ++c) {
            const Vec3 p{x + rng.range(-0.8f, 0.8f), height - 0.3f + rng.range(-0.6f, 0.8f), z + rng.range(-0.8f, 0.8f)};
            s.items.push_back(box(p, {crown, crown * 0.8f, crown}, 0.2f, rng.range(0.4f, 0.55f), 0.15f, sphere));
        }
        for (int c = 0; c < (clipLeaves ? 10 : 6); ++c) {  // leaf cards: 2 cm thin
            const Vec3 size = clipLeaves ? Vec3{1.4f, 0.02f, 1.0f} : Vec3{0.7f, 0.02f, 0.5f};
            DrawItem card = box({x + rng.range(-1.6f, 1.6f), height + rng.range(-1.5f, 0.5f), z + rng.range(-1.6f, 1.6f)}, size, 0.25f, 0.5f, 0.12f);
            card.instance.yaw = rng.range(0, 6.28f);
            card.instance.pitch = rng.range(-0.6f, 0.6f);
            card.material = clipLeaves;
            s.items.push_back(card);
        }
    }
    for (int i = 0; i < 4000; ++i) {  // undergrowth
        const float size = rng.range(0.3f, 1.0f);
        s.items.push_back(box({rng.range(-120, 120), -0.2f, rng.range(-120, 120)}, {size, size * 0.7f, size}, 0.25f, 0.45f, 0.15f, sphere));
    }
    return s;
}

// About 200 animated characters (GPU-skinned capsules with three bones, walking in circles) on a
// square between buildings lit by shadowed street lamps: what moving casters do to the cached
// local light shadows, and the cost of skinning.
Scene crowdScene(SceneRenderer& renderer) {
    Scene s;
    s.name = "crowd";
    camera(s.view, {0, 16, 22}, {0, 0, -3}, 1000.0f);
    gameLook(s.view.environment);
    s.view.environment.ambientOcclusion.intensity = 1.0f;
    s.view.lighting.sunIntensity = 30000.0f;
    MeshData body;
    builtinMesh(static_cast<uint64_t>(BuiltinMesh::Capsule), body);
    body.boneCount = 3;  // legs, body, head: weights by height (the capsule stands 0..2 m)
    body.skin.clear();
    for (const MeshVertex& v : body.vertices) {
        const float y = v.position[1];
        SkinVertex sv{};
        if (y < 0.8f) {
            sv.joints[0] = 0;
            sv.weights[0] = 65535;
        } else if (y < 1.5f) {
            const float t = std::clamp((y - 0.8f) / 0.7f, 0.0f, 1.0f);
            sv.joints[0] = 0;
            sv.joints[1] = 1;
            sv.weights[1] = static_cast<uint16_t>(t * 65535.0f);
            sv.weights[0] = static_cast<uint16_t>(65535 - sv.weights[1]);
        } else {
            sv.joints[0] = 2;
            sv.weights[0] = 65535;
        }
        body.skin.push_back(sv);
    }
    const MeshHandle character = renderer.addMesh(body);
    s.items.push_back(box({0, -0.1f, 0}, {160, 0.1f, 160}, 0.55f, 0.55f, 0.55f));
    Rng rng;
    for (int i = 0; i < 40; ++i) {  // buildings around the square
        const float a = static_cast<float>(i) / 40.0f * 6.28318f, r = rng.range(26, 40);
        s.items.push_back(box({std::cos(a) * r, 0, std::sin(a) * r}, {rng.range(4, 8), rng.range(5, 14), rng.range(4, 8)}, rng.range(0.5f, 0.8f), 0.6f,
                              rng.range(0.5f, 0.7f)));
    }
    constexpr int kCharacters = 200;
    const size_t first = s.items.size();
    for (int i = 0; i < kCharacters; ++i) {
        DrawItem it = box({0, 0, 0}, {0.45f, 0.9f, 0.45f}, rng.next(), rng.next(), rng.next(), character);
        it.entity = static_cast<uint32_t>(1000 + i);
        it.boneCount = 3;
        it.boundsMin = {-0.6f, 0, -0.6f};
        it.boundsMax = {0.6f, 2.0f, 0.6f};
        s.items.push_back(it);
    }
    s.palettes.assign(size_t{kCharacters} * 3 * 12, 0.0f);
    std::vector<float> radius(kCharacters), phase(kCharacters), speed(kCharacters);
    for (int i = 0; i < kCharacters; ++i) {
        radius[i] = rng.range(2, 22);
        phase[i] = rng.range(0, 6.28f);
        speed[i] = rng.range(0.6f, 1.6f) / radius[i] * (i % 2 ? 1.0f : -1.0f);
    }
    s.animate = [first, radius, phase, speed](Scene& sc, float t) {
        for (int i = 0; i < kCharacters; ++i) {
            DrawItem& it = sc.items[first + static_cast<size_t>(i)];
            const float a = phase[i] + speed[i] * t;
            it.instance.position[0] = std::cos(a) * radius[i];
            it.instance.position[2] = std::sin(a) * radius[i];
            it.instance.yaw = -a;
            // rows of 3x4 matrices: legs still, body and head sway (a walk's rocking)
            float* p = &sc.palettes[static_cast<size_t>(i) * 36];
            const float sway = 0.12f * std::sin(t * 7.0f + phase[i]);
            for (int b = 0; b < 3; ++b) {
                float* m = p + b * 12;
                std::fill(m, m + 12, 0.0f);
                m[0] = m[5] = m[10] = 1.0f;
                m[3] = sway * static_cast<float>(b);  // x offset grows towards the head
            }
            it.bones = p;
        }
    };
    constexpr float kLumens = 4.0f * 3.14159265f * 100000.0f;
    for (int i = 0; i < 12; ++i) {  // street lamps around the square, all shadowed
        const float a = static_cast<float>(i) / 12.0f * 6.28318f;
        SceneLight l;
        l.id = static_cast<uint64_t>(i + 1);
        l.type = i % 3 == 0 ? LightType::Spot : LightType::Point;
        l.position = {std::cos(a) * 16.0f, 4.5f, std::sin(a) * 16.0f};
        l.direction = {0, -1, 0};
        l.outerAngle = 0.9f;
        l.intensity = 3.0f * kLumens;
        l.range = 12.0f;
        l.castShadows = true;
        s.view.lighting.lights.push_back(l);
    }
    return s;
}

// The sun of a "moving sun" scene at time t: once around the sky per cycle.
Vec3 movingSun(float t, float cycle) {
    const float a = 6.28318f * t / cycle;
    const float elevation = (15.0f + 25.0f * (1.0f - std::cos(2.0f * a))) * 3.14159265f / 180.0f;  // 15..65 degrees, twice per cycle
    return normalize(Vec3{std::cos(a) * std::cos(elevation), std::sin(elevation), std::sin(a) * std::cos(elevation)});
}

struct Result {
    std::string scene;
    std::vector<double> cpuMs;
    std::map<std::string, std::vector<float>> gpu;  // pass -> per measured frame
    std::vector<double> gpuFrame;                   // all passes of a frame
    std::vector<std::string> order;
    uint32_t drawCalls = 0, instances = 0, passes = 0;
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
    for (int f = 0; f < warmup + frames; ++f) {
        s.view.time = static_cast<float>(f) * dt;
        s.view.deltaTime = dt;
        step(s.view.time);
        app.pollEvents({});
        app.beginUi();
        double cpu = 0;
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) {
            const auto t0 = std::chrono::steady_clock::now();
            renderer.render(cmd, frameIndex, s.view, s.items);
            cpu = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        });
        s.view.cut = false;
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
    const RenderStats& st = renderer.stats();
    r.drawCalls = st.drawCalls;
    r.instances = st.instances;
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
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { renderer.render(cmd, frameIndex, s.view, s.items); });
            s.view.cut = false;
        }
        writePpm(app.device(), renderer, outDir / (s.name + ".ppm"));
    }
    return r;
}

std::string gpuDescription(rhi::Device& device) {
    const rhi::Caps& c = device.caps();
    return c.adapterName + ", " + c.driver + ", " + c.apiVersion + " (" + rhi::backendName(c.backend) + " " + rhi::tierName(c.tier) + ")";
}

}  // namespace

int main(int argc, char** argv) {
    std::string which = "all", vfxDir, shaderDir = ME_SHADER_DIR;
    int frames = 300, warmup = 120, runs = 1;
    int cascadeOverride = 0;     // --cascades N: every scene with N sun cascades (cost per cascade)
    // shadows (docs/design/shadows-gi.md): --no-fit (cascades over the whole shadow distance), --staggered
    // (far cascades in turn), --contact (contact shadows), --sun-step <degrees>
    bool noFit = false, staggered = false, contact = false;
    // --crowd-static: the characters of "crowd" cast no shadows (atlas tiles stay cached); --no-shadow-cache:
    // every atlas tile every frame (with both: what the static casters of the tiles cost)
    bool crowdStatic = false, noShadowCache = false;
    bool everyFrame = false;  // --every-frame: every cascade every frame (the default is staggered)
    // --clip-leaves: the forest's leaf cards with an alpha-clipped material; --prepass-clip: alpha-clipped
    // shaders in the depth prepass (what screen-space GI turns on; docs/design/ssgi.md §2.2)
    bool clipLeaves = false, prepassClip = false;
    int ssgi = -1;  // --ssgi [1..3]: screen-space global illumination on in every scene at this quality (docs/design/ssgi.md)
    float sunStep = 0.0f;
    float sunCycle = 0.0f;       // --moving-sun [s]: also every scene with a moving sun (<name>_sun)
    bool validation = false, noImages = false;
    fs::path outDir, compareDir;
    ContextSettings graphics;  // --tier=compat: the Compat tier (its limits) on this card
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--scene") == 0 && i + 1 < argc) which = argv[++i];
        else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = std::max(1, std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) warmup = std::max(0, std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--runs") == 0 && i + 1 < argc) runs = std::max(1, std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--vfx") == 0 && i + 1 < argc) vfxDir = argv[++i];
        else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) outDir = argv[++i];
        else if (std::strcmp(argv[i], "--validation") == 0) validation = true;
        else if (std::strcmp(argv[i], "--no-images") == 0) noImages = true;
        else if (std::strcmp(argv[i], "--compare") == 0 && i + 1 < argc) compareDir = argv[++i];
        else if (std::strcmp(argv[i], "--shaders") == 0 && i + 1 < argc) shaderDir = argv[++i];
        else if (std::strcmp(argv[i], "--cascades") == 0 && i + 1 < argc) cascadeOverride = std::clamp(std::atoi(argv[++i]), 1, 4);
        else if (std::strcmp(argv[i], "--no-fit") == 0) noFit = true;
        else if (std::strcmp(argv[i], "--crowd-static") == 0) crowdStatic = true;
        else if (std::strcmp(argv[i], "--no-shadow-cache") == 0) noShadowCache = true;
        else if (std::strcmp(argv[i], "--staggered") == 0) staggered = true;
        else if (std::strcmp(argv[i], "--every-frame") == 0) everyFrame = true;
        else if (std::strcmp(argv[i], "--clip-leaves") == 0) clipLeaves = true;
        else if (std::strcmp(argv[i], "--prepass-clip") == 0) prepassClip = true;
        else if (std::strcmp(argv[i], "--ssgi") == 0) {
            ssgi = 3;
            if (i + 1 < argc && argv[i + 1][0] != '-') ssgi = std::clamp(std::atoi(argv[++i]), 0, 3);
        }
        else if (std::strcmp(argv[i], "--contact") == 0) contact = true;
        else if (std::strcmp(argv[i], "--sun-step") == 0 && i + 1 < argc) sunStep = static_cast<float>(std::atof(argv[++i]));
        else if (std::strcmp(argv[i], "--moving-sun") == 0) {
            sunCycle = 60.0f;
            if (i + 1 < argc && argv[i + 1][0] != '-') sunCycle = std::max(1.0f, static_cast<float>(std::atof(argv[++i])));
        }
        else if (std::string flagError; parseGraphicsFlag(argv[i], graphics, &flagError)) {
            if (!flagError.empty()) std::printf("%s\n", flagError.c_str());
        } else {
            std::printf("usage: render_bench [--scene simple|many|outdoor|vfx|interior|forest|crowd|base|new|all] [--frames N] [--warmup N] [--runs N] [--vfx <dir>] [--out <dir>] [--validation] [--cascades N] [--moving-sun [seconds]] [--tier=auto|full|compat] [--rhi=vulkan|webgpu|webgpu-d3d11|...]\n");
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
    SceneRenderer renderer;
    if (!renderer.init(app.device(), ws.shaderDirectory, &error)) {
        std::printf("renderer: %s\n", error.c_str());
        return 1;
    }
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
    renderer.setPrepassAlphaClip(prepassClip);
    if (want("forest", true)) scenes.push_back(forestScene(renderer, clipMaterial));
    if (want("crowd", true)) scenes.push_back(crowdScene(renderer));
    if (cascadeOverride > 0)
        for (Scene& s : scenes) s.shadows.cascadeCount = static_cast<uint32_t>(cascadeOverride);
    for (Scene& s : scenes) {
        if (noFit) s.shadows.fitToDepth = false;
        if (staggered) s.shadows.cascadeUpdate = CascadeUpdate::Staggered;
        if (everyFrame) s.shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
        if (contact) s.shadows.contact.enabled = true;
        s.shadows.sunDirectionStep = sunStep;
        if (noShadowCache) s.shadows.cacheLocalShadows = false;
        if (ssgi >= 0) {
            s.view.environment.ssgi.enabled = ssgi > 0 ? 1 : 0;
            s.quality.ssgiQuality = static_cast<uint32_t>(ssgi);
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
