// Tests of the light of worlds that are made while the game runs (docs/design/generated-light.md):
//   probefield_tests          a field of probes in a world that is dug and built in, and a prefab baked on its own put into it
//                             (needs a GPU; without one, or with ME_TEST_SKIP_GPU=1, nothing is tested)
//   probefield_tests --gpu [picture]   a missing GPU is a failure, and the valley is saved: <picture>_without.ppm, _with, _dug
//   --only=field|sky|prefab|drawn|turns  one of the parts; --only=bench: frame times, for a real graphics card
//   --tier=compat, --rhi=webgpu ...  as every program of the engine; --validation: with the API's validation
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>

#include "../render/LightProbeRendering.h"
#include "../render/PlaceLight.h"
#include "../render/ProbeField.h"
#include "me/assets/AssetManager.h"
#include "me/assets/Mesh.h"
#include "me/assets/RuntimeMeshes.h"
#include "me/core/Log.h"
#include "me/lightprobes/LightProbeComponents.h"
#include "me/lightprobes/ProbeFile.h"
#include "me/netcode/NetComponents.h"
#include "me/render/AppWindow.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#include "me/render/WorldView.h"
#ifdef ME_WEBGPU_BACKEND
#include "me/render/WebGpuBackend.h"
#endif
#include "me/rendering/RenderComponents.h"
#include "me/rendering/RenderingAssets.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

using namespace me;
using namespace me::lightprobes;
using namespace me::raytracing;
using namespace me::render;

namespace {

int g_apiErrors = 0;
void sink(LogLevel level, std::string_view text) {
    if (level >= LogLevel::Warn) std::printf("  log: %.*s\n", static_cast<int>(text.size()), text.data());
    if (level >= LogLevel::Error) ++g_apiErrors;
}
bool near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; }
float luminance(Vec3 c) { return c.x * 0.2126f + c.y * 0.7152f + c.z * 0.0722f; }
double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

EntityId box(World& w, WorldPosition at, Vec3 size, Quat turn = {}) {
    const EntityId e = w.create();
    auto* t = w.add<Transform>(e);
    t->position = at;
    t->rotation = turn;
    t->scale = size;
    auto* m = w.add<Model>(e);
    m->mesh = static_cast<uint64_t>(BuiltinMesh::Cube);
    m->tint = 0xFFBCBCBCu;  // half of the light is reflected
    w.add(w.registry().idOf(kStaticName), e);
    return e;
}

// A room of 6 x 4 x 6 m around `at` (its floor's middle), walls 0.5 m thick. Its parts; the last one is the wall towards +z.
std::vector<EntityId> room(World& w, const WorldPosition& at, Quat turn = {}) {
    const auto part = [&](Vec3 from, Vec3 size) { return box(w, at + rotate(turn, from), size, turn); };
    return {part({0, -0.5f, 0}, {7, 0.5f, 7}), part({0, 4, 0}, {7, 0.5f, 7}), part({-3.25f, 0, 0}, {0.5f, 4, 7}), part({3.25f, 0, 0}, {0.5f, 4, 7}),
            part({0, 0, -3.25f}, {6, 4, 0.5f}), part({0, 0, 3.25f}, {6, 4, 0.5f})};
}

DistantLight noon() {
    DistantLight d;
    d.up = d.horizon = {1, 1, 1};
    d.down = {0.2f, 0.2f, 0.2f};
    d.toSun = normalize(Vec3{0.3f, 1, 0.2f});
    d.sun = {4, 4, 4};
    return d;
}

struct Device {
    AppWindow& app;
    std::string shaders;
};

// Frames until everything around the camera is as the world is. The longest of them on this thread, in ms.
double settle(ProbeField& f, const World& w, const WorldPosition& camera, const ProbeFieldSettings& s, const DistantLight& day, double seconds = 60) {
    double longest = 0;
    int calm = 0;
    for (const double end = now() + seconds; now() < end && calm < 12;) {
        const double from = now();
        f.update(w, std::span(&camera, 1), s, day, 0.05f);
        longest = std::max(longest, (now() - from) * 1e3);
        const ProbeField::Stats state = f.stats();
        calm = state.missing || state.stale || state.baking ? 0 : calm + 1;
        if (calm) std::this_thread::sleep_for(std::chrono::milliseconds(10));  // (is the world the same still?)
    }
    CHECK(calm >= 12);
    return longest;
}
Vec3 lightAt(const ProbeField& f, const WorldPosition& p, Vec3 normal = {0, 1, 0}) {
    std::vector<ProbeVolume> v;
    f.collect(v);
    for (ProbeVolume& each : v) each.range = 0;
    const ProbeSample s = sampleProbes(v, p, normal);
    if (s.weight < 0.99f) std::printf("  only %.2f known\n", s.weight);
    // (in proportion: a bright ground is where ProbeSample::on() says more than there is)
    const Vec3 l = s.light + s.along[0] * normal.x + s.along[1] * normal.y + s.along[2] * normal.z;
    return {std::max(l.x, 0.0f), std::max(l.y, 0.0f), std::max(l.z, 0.0f)};
}

void testField(Device& d, PathTracer::Choice choice, bool skyOnly) {
    std::printf("a field of probes, %s, %s\n", choice == PathTracer::Choice::Tree ? "its own tree" : "the card's way", skyOnly ? "sky only" : "full");
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    registerLightProbeComponents(reg);
    reg.finalize();
    World w(reg);
    const WorldPosition home = WorldPosition::at(1'000'000.0, 0, 48.0);
    box(w, home + Vec3{0, -4, 0}, {120, 3.5f, 120});  // the ground, up to -0.5
    const std::vector<EntityId> walls = room(w, home + Vec3{8, 0, 0});
    std::string error;
    const uint64_t compiled = d.app.device().pipelineStats().background;
    const double asked = now();
    auto f = ProbeField::create(d.app.device(), d.shaders, &error, choice);
    CHECK(f != nullptr);
    if (!f) return;
    std::printf("  made in %.1f ms\n", (now() - asked) * 1000);
    if (d.app.device().caps().backgroundPipelines) CHECK(d.app.device().pipelineStats().background > compiled);  // (no frame waits for its shaders)
    ProbeFieldSettings s;
    s.spacing = 1.0f;
    s.range = 14;
    s.height = 6;
    s.reach = 8;
    s.skyOnly = skyOnly;
    s.gpuMs = 200;
    const DistantLight day = noon();
    double from = now();
    const double hitch = settle(*f, w, home, s, day);
    ProbeField::Stats state = f->stats();
    std::printf("  %zu tiles in %.1f s, the longest frame %.1f ms, scene %.0f KB, probes %.0f KB\n", state.tiles, now() - from, hitch, static_cast<double>(state.sceneBytes) / 1024,
                static_cast<double>(state.probeBytes) / 1024);
    const Vec3 openAir = lightAt(*f, home + Vec3{-8, 2, 0}), closed = lightAt(*f, home + Vec3{8, 1, 0}), below = lightAt(*f, home + Vec3{-8, 0.5f, 0}, {0, -1, 0});
    std::printf("  under the sky %.3f, in the room %.4f, off the ground %.3f\n", luminance(openAir), luminance(closed), luminance(below));
    CHECK(near(luminance(openAir), 1, 0.12f) && luminance(closed) < 0.03f);
    if (skyOnly) CHECK(near(luminance(below), 0.5f, 0.1f));
    else CHECK(near(luminance(below), 2.4f, 0.3f));  // half of the sky and the sun

    // nothing happens: no work
    const uint64_t baked = state.baked;
    settle(*f, w, home, s, day);
    CHECK(f->stats().baked == baked);

    // a wall is torn down
    w.destroy(walls.back());
    from = now();
    settle(*f, w, home, s, day);
    state = f->stats();
    const Vec3 opened = lightAt(*f, home + Vec3{8, 1, 2}, {0, 0, 1});
    std::printf("  opened: %.3f, %llu of %zu tiles again in %.1f s\n", luminance(opened), static_cast<unsigned long long>(state.baked - baked), state.tiles, now() - from);
    CHECK(luminance(opened) > 0.5f && state.baked > baked && state.baked - baked < state.tiles);
    // and built up again
    box(w, home + Vec3{8, 0, 3.25f}, {6, 4, 0.5f});
    settle(*f, w, home, s, day);
    CHECK(luminance(lightAt(*f, home + Vec3{8, 1, 0})) < 0.03f);

    // the camera goes on: what is still near keeps its probes
    const uint64_t before = f->stats().baked;
    settle(*f, w, home + Vec3{12, 0, 0}, s, day);
    state = f->stats();
    std::printf("  12 m on: %llu tiles more of %zu\n", static_cast<unsigned long long>(state.baked - before), state.tiles);
    CHECK(state.baked > before && state.baked - before < state.tiles * 2 / 3);
    CHECK(near(luminance(lightAt(*f, home + Vec3{20, 2, 0})), 1, 0.12f));
    CHECK(f->error().empty());
    if (!f->error().empty()) std::printf("  error: %s\n", f->error().c_str());
}

// A room without its wall, baked alone, then turned and put under the sky and into a dark hall; what its probes say must be what
// a bake of that world finds there.
void testPrefab(Device& d) {
    std::printf("a prefab with its own bake\n");
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    registerLightProbeComponents(reg);
    reg.finalize();
    std::string error;
    auto tracer = PathTracer::create(d.app.device(), d.shaders, PathTracer::Choice::Auto, &error);
    auto distances = tracer ? DistanceTracer::create(d.app.device(), d.shaders, tracer->method(), &error) : nullptr;
    CHECK(tracer && distances);
    if (!tracer || !distances) return;
    const DistantLight day = noon();
    const Vec3 size{7.5f, 5, 7.5f}, middle{0, 1.75f, 0};
    const auto bake = [&](const World& w, const lightbaking::BakeSceneSettings& settings, ProbeBakeSettings b) {
        lightbaking::BakeScene seen;
        CHECK(lightbaking::collectBakeScene(w, settings, seen, &error));
        RaySceneData data;
        CHECK(buildRayScene(seen.desc, {.trees = tracer->needsTrees()}, data, &error));
        auto job = ProbeBake::create(*tracer, *distances, tracer->createScene(std::move(data), &error), b, &error);
        CHECK(job != nullptr);
        if (!job) return std::shared_ptr<const ProbeGrid>();
        job->finish();
        return job->grid();
    };
    ProbeBakeSettings b;
    b.size = size;
    b.spacing = 0.5f;
    b.samples = 1;
    b.bounces = 6;
    b.followDay = true;
    b.suns = spreadSuns(16);
    b.daySamples = 256;
    b.day = day;
    World workshop(reg);
    const std::vector<EntityId> parts = room(workshop, {});
    workshop.destroy(parts.back());
    const auto prefab = bake(workshop, {.origin = WorldPosition(middle), .sky = RaySky{}}, b);
    CHECK(prefab && prefab->tileCount() > 0);
    if (!prefab) return;

    struct Case {
        const char* name;
        bool hall;
        float yaw;
    };
    for (const auto& [name, hall, yaw] : {Case{"under the sky", false, 2.0f}, Case{"in a hall, towards its open side", true, 0.3f}, Case{"in a hall, away from it", true, 2.6f}}) {
        World w(reg);
        const WorldPosition at(100, 0, 40);
        const Quat turn = quatFromYawPitchRoll(yaw, 0, 0);
        // the world without the prefab, for the field; later with it, for the truth
        box(w, at + Vec3{0, -4, 0}, {80, 3.4f, 80});
        if (hall) {  // open to one side
            box(w, at + Vec3{0, 12, 0}, {42, 1, 42});
            box(w, at + Vec3{-20.5f, -0.6f, 0}, {1, 12.6f, 42});
            box(w, at + Vec3{20.5f, -0.6f, 0}, {1, 12.6f, 42});
            box(w, at + Vec3{0, -0.6f, -20.5f}, {42, 12.6f, 1});
        }
        ProbeFieldSettings s;
        s.range = 16;
        s.height = 8;
        s.gpuMs = 200;
        s.samples = 256;
        auto f = ProbeField::create(d.app.device(), d.shaders, &error);
        CHECK(f != nullptr);
        if (!f) return;
        settle(*f, w, at, s, day);
        std::vector<ProbeVolume> field;
        f->collect(field);
        ProbeVolume v;
        v.grid = prefab;
        v.rotation = turn;
        v.corner = at + rotate(turn, middle - prefab->size() * 0.5f);
        const double from = now();
        const PlaceLight place(field, day, at + middle, 7, turn);
        v.grid = lightPrefab(v, place);
        const double took = (now() - from) * 1e3;
        CHECK(place.any() && v.grid);
        if (!v.grid) return;

        for (const EntityId e : room(w, at, turn))
            if (lengthSq(w.get<Transform>(e)->position - (at + rotate(turn, Vec3{0, 0, 3.25f}))) < 0.01f) {
                w.destroy(e);
                break;
            }
        ProbeBakeSettings truth = b;
        truth.center = middle;
        truth.rotation = turn;
        truth.suns = {day.toSun};
        const auto all = bake(w, {.origin = at, .sky = RaySky{}}, truth);
        if (!all) return;
        ProbeVolume right = v;
        right.grid = all;
        ProbeVolume bare = v;  // as the renderer lights it without a field
        bare.grid = prefab;
        bare.grid = lightPrefab(bare, PlaceLight({}, day, at + middle, 7, turn));
        double off = 0, sum = 0, without = 0;
        int n = 0;
        for (float x = -2.5f; x <= 2.5f; x += 1)
            for (float y = 0.5f; y <= 3.5f; y += 1)
                for (float z = -2.5f; z <= 2.5f; z += 1)
                    for (const Vec3 normal : {Vec3{0, 1, 0}, Vec3{0, 0, 1}, Vec3{0, 0, -1}}) {
                        const WorldPosition p = at + rotate(turn, Vec3{x, y, z});
                        const float got = luminance(sampleProbes({v}, p, {}).on(rotate(turn, normal))), want = luminance(sampleProbes({right}, p, {}).on(rotate(turn, normal)));
                        off += std::abs(got - want);
                        without += std::abs(luminance(sampleProbes({bare}, p, {}).on(rotate(turn, normal))) - want);
                        sum += want;
                        ++n;
                    }
        std::printf("  %s: light %.3f, off by %.3f (without the field by %.3f); worked out in %.1f ms\n", name, sum / n, off / n, without / n, took);
        // (a dark place is told from the sky, but how the light in it is spread is known only roughly)
        if (hall) CHECK(off < without * (yaw < 1.0f ? 0.5 : 0.15));
        else CHECK(off < sum * 0.2);
    }
}

// A generated valley with a cave as a game shows it, through the package's renderer extension: without the field the cave is lit by
// the sky, with it it is dark at the back, and light when a hole is dug into its roof.
void testDrawn(Device& d, const std::string& picture) {
    std::printf("a generated valley, drawn\n");
    registerRenderingAssetLoaders();
    registerLightProbeRendering();
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    registerLightProbeComponents(reg);
    reg.finalize();
    World w(reg);
    auto hills = std::make_shared<MeshData>();
    constexpr int n = 96;
    const auto height = [](float x, float z) {
        const float valley = std::min(std::abs(x) * 0.35f, 9.0f);
        return valley + 0.5f * std::sin(x * 0.31f + z * 0.17f) + 0.35f * std::sin(z * 0.43f) - 0.6f;
    };
    for (int z = 0; z <= n; ++z)
        for (int x = 0; x <= n; ++x) {
            const float px = static_cast<float>(x - n / 2), pz = static_cast<float>(z - n / 2);
            MeshVertex v{};
            v.position[0] = px, v.position[1] = height(px, pz), v.position[2] = pz;
            const Vec3 normal = normalize(Vec3{height(px - 0.5f, pz) - height(px + 0.5f, pz), 1, height(px, pz - 0.5f) - height(px, pz + 0.5f)});
            v.normal[0] = normal.x, v.normal[1] = normal.y, v.normal[2] = normal.z;
            v.color = 0xFF4E8A6Au;
            hills->vertices.push_back(v);
        }
    for (int z = 0; z < n; ++z)
        for (int x = 0; x < n; ++x) {
            const auto a = static_cast<uint32_t>(z * (n + 1) + x), b = a + 1, c = a + n + 1, e = c + 1;
            for (const uint32_t i : {a, c, b, b, c, e}) hills->indices.push_back(i);
        }
    computeBounds(*hills);
    std::string error;
    const uint64_t mesh = setRuntimeMesh(RuntimeMeshes::newOwner(), "valley", *hills, true, false, &error);  // as RuntimeMeshes.Set does
    CHECK(mesh != 0);
    const EntityId ground = w.create();
    w.add<Transform>(ground);
    w.add<Model>(ground)->mesh = mesh;
    w.add(reg.idOf(kStaticName), ground);
    // the cave: rock over the valley, 8 m wide, 5 m high and 20 m deep, closed at the back
    const auto rock = [&](Vec3 at, Vec3 size) {
        const EntityId e = box(w, at, size);
        w.get<Model>(e)->tint = 0xFF7C94A8u;
        return e;
    };
    rock({-6, -2, -10}, {4, 9, 20});
    rock({6, -2, -10}, {4, 9, 20});
    rock({0, -2, -21}, {16, 9, 2});
    rock({0, 5, -3}, {8, 2, 6});
    const EntityId roof = rock({0, 5, -9}, {8, 2, 6});
    rock({0, 5, -16}, {8, 2, 8});
    rock({1.5f, -1, -13}, {1.2f, 2.6f, 1.2f});
    const EntityId sun = w.create();
    w.add<Transform>(sun)->rotation = quatFromYawPitchRoll(0.5f, -0.9f, 0);
    auto* l = w.add<DirectionalLight>(sun);
    *l = {};
    l->intensity = 100000;
    l->mode = static_cast<uint32_t>(LightMode::Mixed);

    SceneRenderer first, second;  // (the second one only comes when all light is there)
    if (!first.init(d.app.device(), d.shaders, &error) || !second.init(d.app.device(), d.shaders, &error)) {
        std::printf("  renderer: %s\n", error.c_str());
        CHECK(false);
        return;
    }
    const auto meshes = [](uint64_t id, MeshData& out) { return readMesh(RuntimeMeshes::file(id, ".mesh"), out); };
    SceneRenderer* drawnBy = &first;
    CHECK(d.app.setOffscreen(true, 64, 64));  // (whole frames: what arrives does so over some of them)
    for (SceneRenderer* r : {&first, &second}) {
        r->setMeshLoader(meshes);
        r->setShadowSettings({});  // (without any there are no shadows)
    }
    const Vec3 eye{-1.5f, 1.6f, 1.5f}, to{0.5f, 1.4f, -12};
    SceneView view;
    view.cameraPosition = eye;
    view.view = lookAt(eye, to, {0, 1, 0});
    view.fovY = 1.2f;
    view.drawGrid = false;
    collectEnvironment(w, kInvalidEntity, eye, 0, view.environment);
    view.environment.exposure.mode = 0;
    view.environment.exposure.fixedEV = 13.0f;
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    // the average of a part of the picture, 0..1
    const auto part = [](const std::vector<uint8_t>& p, uint32_t width, uint32_t rows, float x0, float y0, float x1, float y1) {
        double sum = 0;
        size_t count = 0;
        for (auto y = static_cast<uint32_t>(y0 * static_cast<float>(rows)); y < static_cast<uint32_t>(y1 * static_cast<float>(rows)); ++y)
            for (auto x = static_cast<uint32_t>(x0 * static_cast<float>(width)); x < static_cast<uint32_t>(x1 * static_cast<float>(width)); ++x, ++count) {
                const uint8_t* c = &p[(size_t{y} * width + x) * 4];
                sum += srgbToLinear(static_cast<float>(c[1]) / 255.0f);
            }
        return sum / static_cast<double>(std::max<size_t>(count, 1));
    };
    const auto back = [&](const std::vector<uint8_t>& p, uint32_t width, uint32_t rows) { return part(p, width, rows, 0.47f, 0.4f, 0.5f, 0.48f); };  // of the cave
    double brightest = 0;  // that it was in a frame of the last draw()
    const auto draw = [&](uint32_t width, uint32_t rows, double seconds, int least) {
        SceneRenderer& renderer = *drawnBy;
        brightest = 0;
        // (`seconds`: the most it takes; done when the field waited for light and has all of it)
        bool waited = false;
        std::ptrdiff_t waits = -1;
        const auto target = renderer.createTarget();
        renderer.setTarget(target);
        renderer.ensureTarget(width, rows);
        renderer.setQuality(quality);
        view.projection = perspective(view.fovY, static_cast<float>(width) / static_cast<float>(rows), view.nearPlane, view.farPlane);
        uint32_t frame = 0;
        for (const double end = now() + seconds; (now() < end && !(waited && waits == 0)) || static_cast<int>(frame) < least; ++frame) {
            view.cut = frame == 0;
            view.lighting = {};
            collectLighting(w, view.lighting);
            waits = lightProbeFieldWaits(w);
            waited |= waits > 0;
            std::vector<DrawItem> items;
            collectDrawItems(w, renderer, nullptr, items);
            collectExtensionItems(w, renderer, {{eye, view.farPlane, 1.0f}}, items);
            d.app.pollEvents({});
            d.app.beginUi();
            d.app.endFrame([&](rhi::CommandList& cmd, uint32_t index) { renderer.render(cmd, index, view, items); });
            if (seconds > 0) brightest = std::max(brightest, back(rhi::readTexture(d.app.device(), renderer.colorImage(), width, rows), width, rows));
        }
        auto pixels = rhi::readTexture(d.app.device(), renderer.colorImage(), width, rows);
        d.app.device().waitIdle();
        renderer.setTarget(0);
        renderer.destroyTarget(target);
        return pixels;
    };
    const auto shown = [&](const char* name) {
        if (!picture.empty()) {
            const auto rgba = draw(960, 540, 0, 8);
            std::ofstream out(picture + "_" + name + ".ppm", std::ios::binary);
            out << "P6\n960 540\n255\n";
            for (size_t i = 0; i + 3 < rgba.size(); i += 4) out.write(reinterpret_cast<const char*>(&rgba[i]), 3);
        }
        return back(draw(160, 90, 0, 6), 160, 90);
    };
    const double without = shown("without");
    const EntityId field = w.create();
    auto* f = w.add<LightProbeField>(field);
    *f = {};
    f->spacing = 2.0f;
    f->range = 32;
    f->height = 6;
    f->samples = 32;
    f->bounces = 3;
    f->gpuTime = 100;
    f->quality = static_cast<uint32_t>(ProbeFieldQuality::Full);
    const double began = now();
    draw(48, 27, 120, 60);
    std::printf("  full in %.1f s\n", now() - began);
    CHECK(lightProbeFieldWaits(w) == 0);
    draw(48, 27, 0, 40);
    const double with = shown("with");
    w.destroy(roof);
    draw(48, 27, 120, 60);
    CHECK(lightProbeFieldWaits(w) == 0);
    const double between = brightest;  // (a place whose light is worked out again keeps what it had until then)
    draw(48, 27, 0, 40);  // (the renderer lights the last tiles in the background)
    const double dug = shown("dug");
    std::printf("  the back of the cave: %.3f without the field, %.3f with it, %.3f with a hole in the roof (%.3f at most meanwhile)\n", without, with, dug, between);
    CHECK(with < without * 0.6 && dug > with * 1.3);
    CHECK(between < without * 0.5);
    // The renderer that was there while the field filled made its textures larger several times and copied the light into them:
    // it draws what one that starts with all of it draws.
    const auto grown = draw(160, 90, 0, 40);
    drawnBy = &second;
    const auto fresh = draw(160, 90, 0, 40);
    size_t apart = 0;
    for (size_t i = 0; i < grown.size() && i < fresh.size(); ++i) apart += std::abs(int{grown[i]} - int{fresh[i]}) > 3;
    std::printf("  another renderer that starts now: %zu of %zu values differ\n", apart, fresh.size());
    CHECK(grown.size() == fresh.size() && apart * 500 < fresh.size());
    d.app.device().waitIdle();
    first.shutdown();
    second.shutdown();
    unregisterLightProbeRendering();
    unregisterRenderingAssetLoaders();
}

// Prefabs whose light is worked out for their place take turns: two that move in every frame leave the others theirs when the day goes on.
void testTurns(Device& d) {
    std::printf("prefabs that move beside others that stand\n");
    registerRenderingAssetLoaders();
    registerLightProbeRendering();
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    registerLightProbeComponents(reg);
    reg.finalize();
    std::string error;
    const Vec3 size{7.5f, 5, 7.5f}, middle{0, 1.75f, 0};
    constexpr uint64_t kBaked = 0x7E57000000000011ull;
    {
        auto tracer = PathTracer::create(d.app.device(), d.shaders, PathTracer::Choice::Auto, &error);
        auto distances = tracer ? DistanceTracer::create(d.app.device(), d.shaders, tracer->method(), &error) : nullptr;
        CHECK(tracer && distances);
        if (!tracer || !distances) return;
        World workshop(reg);
        workshop.destroy(room(workshop, {}).back());
        lightbaking::BakeScene seen;
        CHECK(lightbaking::collectBakeScene(workshop, {.origin = WorldPosition(middle), .sky = RaySky{}}, seen, &error));
        RaySceneData data;
        CHECK(buildRayScene(seen.desc, {.trees = tracer->needsTrees()}, data, &error));
        ProbeBakeSettings b;
        b.size = size;
        b.spacing = 1.5f;
        b.samples = 1;
        b.bounces = 2;
        b.followDay = true;
        b.suns = spreadSuns(4);
        b.daySamples = 16;
        b.day = noon();
        auto job = ProbeBake::create(*tracer, *distances, tracer->createScene(std::move(data), &error), b, &error);
        CHECK(job != nullptr);
        if (!job) return;
        job->finish();
        auto baked = std::make_shared<BakedProbes>();
        baked->grid = job->grid();
        baked->corner = middle - job->grid()->size() * 0.5f;
        baked->size = size;
        baked->center = middle;
        baked->followDay = 1;
        putProbes(kBaked, std::move(baked));
    }
    World w(reg);
    box(w, {0, -4, 0}, {80, 3.4f, 80});
    const EntityId sun = w.create();
    w.add<Transform>(sun)->rotation = quatFromYawPitchRoll(0.5f, -0.9f, 0);
    auto* l = w.add<DirectionalLight>(sun);
    *l = {};
    l->intensity = 100000;
    l->mode = static_cast<uint32_t>(LightMode::Mixed);
    auto* f = w.add<LightProbeField>(w.create());
    *f = {};
    f->spacing = 4;
    f->range = 24;
    f->height = 6;
    f->samples = 16;
    f->bounces = 2;
    f->gpuTime = 100;
    f->quality = static_cast<uint32_t>(ProbeFieldQuality::Full);
    std::vector<EntityId> all;
    for (int i = 0; i < 8; ++i) {  // the first two drive
        const EntityId e = w.create();
        w.add<Transform>(e)->position = {static_cast<float>(i % 4) * 10.0f - 15.0f, 0, static_cast<float>(i / 4) * 12.0f - 6.0f};
        auto* v = w.add<LightProbeVolume>(e);
        *v = {};
        v->data = kBaked;
        v->size = size;
        v->center = middle;
        v->followDay = 1;
        v->loadDistance = 0;
        v->scope = static_cast<uint32_t>(ProbeScope::Prefab);
        all.push_back(e);
    }
    SceneRenderer renderer;
    if (!renderer.init(d.app.device(), d.shaders, &error)) {
        std::printf("  renderer: %s\n", error.c_str());
        CHECK(false);
        return;
    }
    CHECK(d.app.setOffscreen(true, 64, 64));
    const Vec3 eye{0, 2, 16};
    SceneView view;
    view.cameraPosition = eye;
    view.view = lookAt(eye, {0, 1, 0}, {0, 1, 0});
    view.projection = perspective(view.fovY, 1.0f, view.nearPlane, view.farPlane);
    view.drawGrid = false;
    collectEnvironment(w, kInvalidEntity, eye, 0, view.environment);
    const auto target = renderer.createTarget();
    renderer.setTarget(target);
    renderer.ensureTarget(32, 32);
    std::vector<const ProbeGrid*> lit(all.size());
    std::vector<int> times(all.size());
    int frames = 0;
    const auto frame = [&] {
        ++frames;
        for (int i = 0; i < 2; ++i) w.get<Transform>(all[static_cast<size_t>(i)])->position.x += frames % 40 < 20 ? 0.2f : -0.2f;
        view.lighting = {};
        collectLighting(w, view.lighting);
        for (size_t i = 0; i < all.size(); ++i)
            for (const ProbeVolume& v : view.lighting.probes)
                if (lengthSq(v.corner + v.grid->size() * 0.5f - (w.get<Transform>(all[i])->position + middle)) < 0.01f && v.grid.get() != lit[i]) {
                    lit[i] = v.grid.get();
                    ++times[i];
                }
        std::vector<DrawItem> items;
        collectDrawItems(w, renderer, nullptr, items);
        collectExtensionItems(w, renderer, {{eye, view.farPlane, 1.0f}}, items);
        d.app.pollEvents({});
        d.app.beginUi();
        d.app.endFrame([&](rhi::CommandList& cmd, uint32_t index) { renderer.render(cmd, index, view, items); });
    };
    for (const double end = now() + 60; now() < end && (frames < 10 || lightProbeFieldWaits(w) != 0);) frame();
    CHECK(lightProbeFieldWaits(w) == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(3300));  // a game that stood still (minimized) has its light when it goes on
    for (int i = 0; i < 3; ++i) frame();
    CHECK(lightProbeFieldWaits(w) == 0);
    for (const double end = now() + 3; now() < end;) frame();
    std::fill(times.begin(), times.end(), 0);
    w.get<Transform>(sun)->rotation = quatFromYawPitchRoll(0.8f, -0.7f, 0);
    const auto least = [&] { return *std::min_element(times.begin(), times.end()); };
    for (const double end = now() + 20; now() < end && least() == 0;) frame();
    std::printf("  after the sun moved: new light %d and %d times for the two that move, at least %d times for the others\n", times[0], times[1], *std::min_element(times.begin() + 2, times.end()));
    CHECK(least() > 0);
    CHECK(std::max(times[0], times[1]) < 10);  // in turns: those that move do not go first again and again
    // One that leaves the field while it waits gives its turn back: it wants nothing any more, and must not keep the others waiting.
    w.get<Transform>(sun)->rotation = quatFromYawPitchRoll(1.1f, -0.9f, 0);
    const std::vector<const ProbeGrid*> before = lit;
    const auto waiting = [&] {
        size_t n = 0;
        for (size_t i = 2; i < all.size(); ++i) n += lit[i] == before[i];
        return n;
    };
    for (int i = 0; i < 4; ++i) frame();  // (until the day is known)
    for (const double end = now() + 5; now() < end && waiting() == all.size() - 2;) frame();
    int left = 0;
    for (size_t i = 2; i < all.size(); ++i)
        if (lit[i] == before[i]) w.get<Transform>(all[i])->position.x += 500, ++left;
    std::fill(times.begin(), times.end(), 0);
    for (const double end = now() + 5; now() < end && std::min(times[0], times[1]) < 3;) frame();
    std::printf("  after %d that waited had left: new light %d and %d times for the two that move\n", left, times[0], times[1]);
    CHECK(left > 0 && std::min(times[0], times[1]) >= 3);
    d.app.device().waitIdle();
    renderer.setTarget(0);
    renderer.destroyTarget(target);
    renderer.shutdown();
    unregisterLightProbeRendering();
    unregisterRenderingAssetLoaders();
}

// Frame times of a generated world, by hand on a graphics card (--only=bench): 1920 x 1080, ground from meshes made in code, 4 000 still
// boxes, the settings a new field has. While the field fills, when it is there, and while a piece of the ground is dug every second.
void bench(Device& d) {
    std::printf("a generated world, frame times (ms: median / 99th percentile / longest)\n");
    registerRenderingAssetLoaders();
    registerLightProbeRendering();
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    registerLightProbeComponents(reg);
    reg.finalize();
    World w(reg);
    constexpr int kSide = 10, kCells = 32;  // pieces, 32 m each
    const uint64_t owner = RuntimeMeshes::newOwner();
    const auto high = [](float x, float z) { return 5.0f * std::sin(x * 0.045f) * std::cos(z * 0.06f) + 0.7f * std::sin(x * 0.31f + z * 0.17f); };
    const auto piece = [&](int px, int pz, float dug) {  // `dug`: m deep in its middle
        MeshData m;
        const auto at = [&](float x, float z) {
            const float dx = x - 16, dz = z - 16;
            return high(static_cast<float>(px * kCells) + x, static_cast<float>(pz * kCells) + z) - dug * std::max(0.0f, 1.0f - (dx * dx + dz * dz) / 25.0f);
        };
        for (int z = 0; z <= kCells; ++z)
            for (int x = 0; x <= kCells; ++x) {
                const auto fx = static_cast<float>(x), fz = static_cast<float>(z);
                MeshVertex v{};
                v.position[0] = fx, v.position[1] = at(fx, fz), v.position[2] = fz;
                const Vec3 normal = normalize(Vec3{at(fx - 0.5f, fz) - at(fx + 0.5f, fz), 1, at(fx, fz - 0.5f) - at(fx, fz + 0.5f)});
                v.normal[0] = normal.x, v.normal[1] = normal.y, v.normal[2] = normal.z;
                v.color = 0xFF4E8A6Au;
                m.vertices.push_back(v);
            }
        for (int z = 0; z < kCells; ++z)
            for (int x = 0; x < kCells; ++x) {
                const auto a = static_cast<uint32_t>(z * (kCells + 1) + x), b = a + 1, c = a + kCells + 1, e = c + 1;
                for (const uint32_t i : {a, c, b, b, c, e}) m.indices.push_back(i);
            }
        computeBounds(m);
        return setRuntimeMesh(owner, "ground" + std::to_string(pz * kSide + px), m, true, false);
    };
    for (int z = 0; z < kSide; ++z)
        for (int x = 0; x < kSide; ++x) {
            const EntityId e = w.create();
            w.add<Transform>(e)->position = WorldPosition{} + Vec3{static_cast<float>(x * kCells), 0, static_cast<float>(z * kCells)};
            w.add<Model>(e)->mesh = piece(x, z, 0);
            w.add(reg.idOf(kStaticName), e);
        }
    uint32_t random = 7;
    const auto next = [&] { return static_cast<float>((random = random * 1664525u + 1013904223u) >> 8) / 16777216.0f; };
    for (int i = 0; i < 4000; ++i) {
        const float x = next() * 320, z = next() * 320;
        box(w, WorldPosition{} + Vec3{x, high(x, z) - 0.3f, z}, {1 + next() * 3, 1 + next() * 4, 1 + next() * 3}, quatFromYawPitchRoll(next() * 6, 0, 0));
    }
    const EntityId sun = w.create();
    w.add<Transform>(sun)->rotation = quatFromYawPitchRoll(0.5f, -0.9f, 0);
    auto* l = w.add<DirectionalLight>(sun);
    *l = {};
    l->mode = static_cast<uint32_t>(LightMode::Mixed);

    CHECK(d.app.setOffscreen(true, 64, 64));
    const Vec3 eye{160, high(160, 160) + 3, 160};
    struct Case {
        const char* name;
        bool field;
        ProbeFieldQuality quality;
        float gpuTime;
        bool steady = false;  // 60 frames a second, as a game with a limit
    };
    for (const Case& c : {Case{"without a field", false, ProbeFieldQuality::Auto, 0}, Case{"full, as a new field has it", true, ProbeFieldQuality::Full, 1.5f},
                          Case{"full, 4 ms of the card", true, ProbeFieldQuality::Full, 4}, Case{"sky only", true, ProbeFieldQuality::Sky, 1.5f},
                          Case{"full, 60 frames a second", true, ProbeFieldQuality::Full, 1.5f, true}}) {
        SceneRenderer renderer;
        std::string error;
        if (!renderer.init(d.app.device(), d.shaders, &error)) {
            CHECK(false);
            break;
        }
        renderer.setMeshLoader([](uint64_t id, MeshData& out) { return readMesh(RuntimeMeshes::file(id, ".mesh"), out); });
        renderer.setShadowSettings({});
        renderer.ensureTarget(1920, 1080);
        SceneView view;
        view.cameraPosition = eye;
        view.view = lookAt(eye, eye + Vec3{1, -0.15f, 0.6f}, {0, 1, 0});
        view.fovY = 1.1f;
        view.drawGrid = false;
        view.projection = perspective(view.fovY, 1920.0f / 1080.0f, view.nearPlane, view.farPlane);
        collectEnvironment(w, kInvalidEntity, eye, 0, view.environment);
        struct Times {
            std::vector<double> frame, work, scene;
            struct Long {
                double all, collect, work, draw, at;
            };
            std::vector<Long> frames;
            double began = now();
            void print(const char* what, double seconds) {
                const auto of = [](std::vector<double>& v) {
                    std::sort(v.begin(), v.end());
                    return v.empty() ? std::string("-") : std::format("{:.2f} / {:.2f} / {:.2f}", v[v.size() / 2], v[v.size() * 99 / 100], v.back());
                };
                std::printf("  %-28s %5.1f s  frame %-24s  field on the main thread %-22s  scene on the card %s\n", what, seconds, of(frame).c_str(), of(work).c_str(), of(scene).c_str());
                const size_t most = std::min<size_t>(frames.size(), 4);
                std::partial_sort(frames.begin(), frames.begin() + static_cast<std::ptrdiff_t>(most), frames.end(), [](const Long& a, const Long& b) { return a.all > b.all; });
                for (size_t i = 0; i < most; ++i)
                    std::printf("      long frame at %5.2f s: %.2f = %.2f collecting + %.2f field + %.2f drawing\n", frames[i].at, frames[i].all, frames[i].collect, frames[i].work, frames[i].draw);
            }
        };
        const auto frame = [&](Times* t) {
            const double began = now();
            view.lighting = {};
            collectLighting(w, view.lighting);
            std::vector<DrawItem> items;
            collectDrawItems(w, renderer, nullptr, items);
            const double before = now();
            collectExtensionItems(w, renderer, {{eye, view.farPlane, 1.0f}}, items);
            const double after = now();
            d.app.pollEvents({});
            d.app.beginUi();
            d.app.endFrame([&](rhi::CommandList& cmd, uint32_t index) { renderer.render(cmd, index, view, items); });
            if (!t) return;
            const double done = now();
            t->frame.push_back((done - began) * 1000);
            t->work.push_back((after - before) * 1000);
            t->frames.push_back({(done - began) * 1000, (before - began) * 1000, (after - before) * 1000, (done - after) * 1000, began - t->began});
            if (c.steady) std::this_thread::sleep_for(std::chrono::duration<double>(1.0 / 60 - (done - began)));
            if (renderer.stats().gpuMs >= 0) t->scene.push_back(renderer.stats().gpuMs);
        };
        const auto run = [&](const char* what, double most, auto&& until, auto&& each) {
            Times t;
            const double began = now();
            while (now() - began < most && !until()) {
                each(now() - began);
                frame(&t);
            }
            t.print(what, now() - began);
        };
        const auto never = [] { return false; };
        const auto nothing = [](double) {};
        std::printf(" %s\n", c.name);
        for (const double end = now() + 3; now() < end;) frame(nullptr);  // meshes, pipelines
        EntityId field = kInvalidEntity;
        if (c.field) {
            field = w.create();
            auto* f = w.add<LightProbeField>(field);
            *f = {};
            f->quality = static_cast<uint32_t>(c.quality);
            f->gpuTime = c.gpuTime;
            bool waited = false;
            run("while it fills", 60, [&] {
                const auto waits = lightProbeFieldWaits(w);
                waited |= waits > 0;
                return waited && waits == 0;
            }, nothing);
            std::printf("  work left: %lld\n", static_cast<long long>(lightProbeFieldWaits(w)));
        }
        run("nothing changes", 5, never, nothing);
        int dug = 0;
        run("a hole every second", 10, never, [&](double t) {
            if (t < dug) return;
            ++dug;
            piece(5, 5, 0.4f * static_cast<float>(dug));
        });
        if (c.field) {
            const double began = now();
            while (now() - began < 30 && lightProbeFieldWaits(w) != 0) frame(nullptr);
            std::printf("  the last hole's light after %.1f s\n", now() - began);
            w.destroy(field);
        }
        piece(5, 5, 0);
        d.app.device().waitIdle();
        renderer.shutdown();
    }
    RuntimeMeshes::instance().removeAll(owner);
    unregisterLightProbeRendering();
    unregisterRenderingAssetLoaders();
}

int testGpu(ContextSettings context, const std::string& picture, const std::string& only, bool must) {
    AppWindowSettings ws;
    ws.title = "probefield_tests";
    ws.width = 320;
    ws.height = 200;
    ws.context = std::move(context);
    ws.context.vsync = false;
    ws.shaderDirectory = ME_SHADER_DIR;
    ws.errorDialogs = false;
    AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("  no GPU test: %s\n", error.c_str());
        return must ? 1 : 0;
    }
    setLogSink(sink);
    g_apiErrors = 0;
    {
        Device d{app, ws.shaderDirectory};
        if (only.empty() || only == "field") testField(d, PathTracer::Choice::Auto, false);
        if (only.empty() || only == "sky") testField(d, PathTracer::Choice::Tree, true);
        if (only.empty() || only == "prefab") testPrefab(d);
        if (only.empty() || only == "drawn") testDrawn(d, picture);
        if (only.empty() || only == "turns") testTurns(d);
        if (only == "bench") bench(d);
        app.device().waitIdle();
    }
    CHECK(g_apiErrors == 0);
    app.shutdown();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 1024);
#ifdef ME_WEBGPU_BACKEND
    registerWebGpuBackend();
#endif
    bool gpu = false;
    std::string picture, only;
    ContextSettings context;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--gpu") == 0) {
            gpu = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') picture = argv[++i];
        }
        else if (std::strcmp(argv[i], "--validation") == 0) context.validation = true;
        else if (std::strncmp(argv[i], "--only=", 7) == 0) only = argv[i] + 7;
        else if (std::string flagError; parseGraphicsFlag(argv[i], context, &flagError) && !flagError.empty()) std::printf("%s\n", flagError.c_str());
    }
#ifdef __EMSCRIPTEN__
    const char* skip = "1";  // Web builds run their tests in Node.js, which has neither a window nor WebGPU
#else
    const char* skip = std::getenv("ME_TEST_SKIP_GPU");
#endif
    if (gpu || !skip || !*skip || *skip == '0')
        if (testGpu(std::move(context), picture, only, gpu) != 0) return 1;
    return me::testing::report("probefield_tests");
}
