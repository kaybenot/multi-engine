// Tests of me.lightprobes.
//   lightprobes_tests                   files, packing and reading a grid, then the GPU part when there is a GPU (ME_TEST_SKIP_GPU=1: not)
//   lightprobes_tests --gpu [picture]   a missing GPU is a failure, and the house is saved as the path tracer, the probes and
//                                       probes without visibility light it: <picture>_*.ppm
//   lightprobes_tests --measure [WxH[xframes]]   no test: what probes cost on this card (64 houses: bake, frames with and without probes,
//                                       tiles loaded on the way, the sun moving), docs/design/adaptive-probes.md
//   --only=house|levels|day|curtain|points|drawn|woven   one GPU test alone
//   --tier=compat, --rhi=webgpu ...     as every program of the engine; --validation: with the API's validation
// The GPU part bakes a house with thin walls and compares what the probes say on its walls, floors and ceilings with what the
// path tracer finds there: rooms without a light must stay dark, however bright it is behind the wall.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <string_view>

#include "DeferredLighting.h"
#include "me/core/Log.h"
#include "me/lightprobes/LightProbeComponents.h"
#include "me/lightprobes/ProbeBake.h"
#include "me/lightprobes/ProbeFile.h"
#include "me/render/AppWindow.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#ifdef ME_WEBGPU_BACKEND
#include "me/render/WebGpuBackend.h"
#endif
#ifdef ME_TEST_GRAPHS
#include "CodeGen.h"
#include "Graph.h"
#include "SurfaceGraphs.h"
#endif
#include "me/testing/Check.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"
#include "../render/LightProbeRendering.h"

using namespace me;
using namespace me::lightprobes;
using namespace me::raytracing;
using render::ProbeGrid;
using render::ProbeSample;
using render::ProbeTile;
using render::ProbeVolume;
using render::sampleProbes;
using render::SceneLighting;

namespace {

int g_apiErrors = 0;
void sink(LogLevel level, std::string_view text) {
    if (level >= LogLevel::Warn) std::printf("  log: %.*s\n", static_cast<int>(text.size()), text.data());
    if (level >= LogLevel::Error) ++g_apiErrors;
}

bool near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; }
float luminance(Vec3 c) { return c.x * 0.2126f + c.y * 0.7152f + c.z * 0.0722f; }

// ================================================================================ without a GPU

DistanceResult openAir() {
    DistanceResult r{};
    for (float& n : r.nearness) n = 0.25f;
    r.free = (1u << 27) - 1;
    return r;
}

// A grid with every tile changed.
template <class F>
std::shared_ptr<ProbeGrid> changed(const ProbeGrid& grid, F&& change) {
    auto out = std::make_shared<ProbeGrid>(grid);
    for (auto& tile : out->tiles) {
        if (!tile) continue;
        auto copy = std::make_shared<ProbeTile>(*tile);
        change(*copy);
        tile = std::move(copy);
    }
    return out;
}
std::shared_ptr<ProbeGrid> withoutVisibility(const ProbeGrid& grid) {
    return changed(grid, [](ProbeTile& t) {
        for (auto& b : t.bricks) b.guarded = 0;
    });
}
// It can be drawn, tiles included.
bool sound(const ProbeGrid& grid) {
    if (!grid.valid()) return false;
    for (const auto& tile : grid.tiles)
        if (tile && !tile->valid(grid.tileBricks, grid.suns.size())) return false;
    return true;
}

// Light that depends on the place, so that every probe is told from its neighbours.
std::vector<ProbeBake::Probe> openProbes(const ProbeLayout& l) {
    std::vector<ProbeBake::Probe> probes(static_cast<size_t>(l.probes()));
    const uint32_t nx = l.bricks[0] * 3 + 1, ny = l.bricks[1] * 3 + 1;
    for (uint32_t i = 0; i < probes.size(); ++i) {
        ProbeBake::Probe& p = probes[i];
        p.wanted = true;
        p.around = openAir();
        const auto x = static_cast<float>(i % nx), y = static_cast<float>(i / nx % ny), z = static_cast<float>(i / nx / ny);
        p.l0 = {1.0f + x, 1.0f + y, 1.0f + z};
        p.l1[0] = {0.5f, 0.0f, 0.0f};
        p.l1[1] = {0.0f, 0.25f, 0.0f};
    }
    return probes;
}

void testGrid() {
    std::printf("grids\n");
    const ProbeLayout l = probeLayout({5.0f, 3.0f, 12.1f}, 1.0f);
    CHECK(l.bricks[0] == 2 && l.bricks[1] == 1 && l.bricks[2] == 5);
    CHECK(near(l.corner.x, -3.0f, 1e-5f) && near(l.size.z, 15.0f, 1e-5f));
    auto probes = openProbes(l);
    auto grid = packProbes(l, 1.0f, probes);
    CHECK(sound(*grid) && grid->tiles.size() == 1 && grid->brickCount() == 10 && grid->tiles[0]->visibility.empty());
    ProbeVolume v;
    v.grid = grid;
    v.corner = WorldPosition::at(1e6, 5, 0);
    const ProbeSample s = sampleProbes({v}, WorldPosition::at(1e6 + 2.25, 6.5, 7.75), {});
    CHECK(near(s.light.x, 3.25f, 2e-3f) && near(s.light.y, 2.5f, 2e-3f) && near(s.light.z, 8.75f, 4e-3f) && s.weight == 1.0f);
    CHECK(sampleProbes({v}, WorldPosition::at(1e6 - 0.1, 6, 1), {}).weight == 0.0f);
    // the light turns with the volume
    v.rotation = quatFromYawPitchRoll(1.5707963f);
    const ProbeSample turned = sampleProbes({v}, v.corner + rotate(v.rotation, Vec3{2, 1, 3}), {});
    const Vec3 x = rotate(v.rotation, Vec3{1, 0, 0});
    CHECK(near(turned.light.x, 3.0f, 2e-3f) && near(turned.along[2].x, 0.5f * x.z, 1e-3f) && near(turned.along[0].x, 0.0f, 1e-3f));
    CHECK(near(turned.along[1].y, 0.25f, 1e-3f));

    // the edge gives way to the next volume, and what no volume knows stays unknown
    v.rotation = {};
    v.blendDistance = 1.0f;
    CHECK(near(sampleProbes({v}, v.corner + Vec3{0.25f, 1.5f, 5}, {}).weight, 0.25f, 1e-3f));
    ProbeVolume wide = v;
    wide.blendDistance = 0.0f;
    wide.priority = -1;
    CHECK(near(sampleProbes({wide, v}, v.corner + Vec3{0.25f, 1.5f, 5}, {}).weight, 1.0f, 1e-3f));

    // strong light stays in range
    probes = openProbes(l);
    for (auto& p : probes) p.l0 = {2e6f, 1.0f, 0.0f};
    grid = packProbes(l, 1.0f, probes);
    v.grid = grid;
    v.blendDistance = 0;
    CHECK(grid->tiles[0]->scale > 1.0f && near(sampleProbes({v}, v.corner + Vec3{1.5f, 1.5f, 1.5f}, {}).light.x / 2e6f, 1.0f, 2e-3f));

    // half floats
    for (const float f : {0.0f, 1.0f, -2.5f, 6.1e-5f, 3e-6f, 65504.0f, 0.333251953125f}) CHECK(near(render::fromHalf(render::toHalf(f)), f, std::abs(f) * 1e-3f + 3e-8f));
    CHECK(render::fromHalf(render::toHalf(1e9f)) == 65504.0f);

    // probes only where some are wanted: the rest is unknown, and bricks without any are not there
    probes = openProbes(l);
    for (size_t i = 0; i < probes.size(); ++i) probes[i].wanted = i / (7 * 4) < 3;  // z = 0, 1, 2
    grid = packProbes(l, 1.0f, probes);
    v.grid = grid;
    CHECK(grid->brickCount() == 2 && grid->tiles[0]->corners.size() == 128 && !grid->tiles[0]->visibility.empty());
    CHECK(near(sampleProbes({v}, v.corner + Vec3{1.5f, 1.5f, 1.5f}, {}).weight, 1.0f, 1e-3f));
    CHECK(near(sampleProbes({v}, v.corner + Vec3{1.5f, 1.5f, 2.75f}, {}).weight, 0.25f, 1e-3f));
    CHECK(sampleProbes({v}, v.corner + Vec3{1.5f, 1.5f, 4}, {}).weight == 0.0f);
}

void testFiles() {
    std::printf("files\n");
    const ProbeLayout l = probeLayout({3, 3, 3}, 1.0f);
    auto probes = openProbes(l);
    probes[5].wanted = false;
    BakedProbes b;
    b.grid = packProbes(l, 1.0f, probes);
    b.corner = {1, 2, 3};
    b.samples = 77;
    b.probes = 99;
    const std::string bytes = writeProbes(b);
    std::string error;
    const auto back = readProbes(bytes, &error);
    CHECK(back && back->corner.y == 2.0f && back->samples == 77 && back->probes == 99 && back->grid->tiles[0]->light == b.grid->tiles[0]->light && back->grid->tiles[0]->visibility == b.grid->tiles[0]->visibility &&
          back->grid->tiles[0]->corners.size() == b.grid->tiles[0]->corners.size());
    CHECK(back && back->grid->tiles[0]->bricks[0].guarded == b.grid->tiles[0]->bricks[0].guarded && back->grid->tiles[0]->bricks[0].guarded != 0);
    // cut short, and with every byte of its head changed: refused or read, never worse
    for (size_t n = 0; n < bytes.size(); n += n < 200 ? 1 : 997) CHECK(!readProbes(bytes.substr(0, n), &error));
    for (size_t i = 0; i < 180; ++i) {
        std::string bad = bytes;
        bad[i] = static_cast<char>(bad[i] ^ 0x7F);
        if (const auto p = readProbes(bad)) CHECK(sound(*p->grid));
    }
    std::string newer = bytes;
    newer[8] = 9;
    CHECK(!readProbes(newer, &error) && error.find("newer") != std::string::npos);
}

// A file whose tiles are read in the background as they are asked for.
void testStreaming() {
    std::printf("tiles from a file\n");
    const ProbeLayout l = probeLayout({30, 6, 30}, 1.0f);
    BakedProbes b;
    b.grid = packProbes(l, 1.0f, openProbes(l));
    const std::filesystem::path file = std::filesystem::temp_directory_path() / ("lightprobes_tiles_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".lightprobes");
    std::string error;
    CHECK(saveProbes(b, file, &error));
    const auto whole = lightprobes::openProbes(file, &error);  // (small files are read at once)
    CHECK(whole && !whole->grid->source && sound(*whole->grid) && whole->grid->brickCount() == b.grid->brickCount());
    const auto opened = lightprobes::openProbes(file, &error, 0);
    CHECK(opened && opened->grid->source && opened->grid->valid() && opened->grid->tileCount() == 4 && opened->tileBytes > 0);
    if (opened) {
        std::vector<std::shared_ptr<const ProbeTile>> held(opened->grid->tileCount());
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        for (size_t missing = held.size(); missing > 0 && std::chrono::steady_clock::now() < until;) {
            missing = 0;
            for (uint32_t i = 0; i < held.size(); ++i)
                if (!held[i] && !(held[i] = opened->grid->tile(i))) ++missing;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        for (uint32_t i = 0; i < held.size(); ++i) CHECK(held[i] && held[i]->light == b.grid->tiles[i]->light && opened->grid->tile(i) == held[i]);
        CHECK(!opened->grid->has(99) && !opened->grid->tile(99));
    }
    // the file is replaced while the game has it open: its tiles do not mix with those of before
    const auto old = lightprobes::openProbes(file, &error, 0);
    auto other = openProbes(l);
    for (auto& p : other) p.l0 = p.l0 * 3.0f;
    b.grid = packProbes(l, 1.0f, other);
    CHECK(saveProbes(b, file, &error));
    if (old) {
        for (int i = 0; i < 30000 && old->grid->has(0); ++i) {
            CHECK(old->grid->tile(0) == nullptr);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(!old->grid->has(0));
    }
    std::error_code ec;
    std::filesystem::remove(file, ec);
}

// A volume of a world as the renderer gets it: it goes where its entity goes (a prefab that is placed or driven around).
void testWorld() {
    std::printf("worlds\n");
    ComponentRegistry registry;
    registerBuiltins(registry);
    registerLightProbeComponents(registry);
    registry.finalize();
    CHECK(registry.get(registry.idOf(kLightProbeVolumeName)).alwaysRelevant);
    World world(registry);
    const EntityId e = world.create();
    Transform* t = world.add<Transform>(e);
    LightProbeVolume* v = world.add<LightProbeVolume>(e);
    render::registerLightProbeRendering();
    const auto shown = [&] {
        SceneLighting lighting;
        for (const render::ExtensionType& type : render::RendererExtensionRegistry::instance().types())
            if (std::string_view(type.id) == "me.lightprobes") {
                std::shared_ptr<void> none;
                type.collect(world, nullptr, lighting, none);
            }
        return lighting;
    };
    CHECK(shown().probes.empty() && !shown().baked);  // not baked yet

    const ProbeLayout l = probeLayout({3, 3, 3}, 1.0f);
    auto probes = openProbes(l);
    auto baked = std::make_shared<BakedProbes>();
    baked->grid = packProbes(l, 1.0f, probes);
    baked->corner = Vec3{0, 1.5f, 0} + l.corner;  // (the volume's center is 1.5 m above its entity)
    constexpr uint64_t kAsset = 0x7E57;
    putProbes(kAsset, baked);
    v->data = kAsset;
    v->intensity = 2.0f;
    t->position = WorldPosition::at(5e5, 3, 0);
    SceneLighting lighting = shown();
    CHECK(lighting.baked && lighting.probes.size() == 1);
    const Vec3 inside{0.25f, 2.0f, -0.5f};  // of the entity: probe (1.75, 2, 1)
    const auto light = [&](const SceneLighting& of) { return sampleProbes(of.probes, t->position + rotate(t->rotation, inside), {}); };
    CHECK(near(light(lighting).light.x, 2 * 2.75f, 5e-3f) && near(light(lighting).light.z, 2 * 2.0f, 5e-3f));
    t->position = WorldPosition::at(-2e6, 40, 1e6);
    t->rotation = quatFromYawPitchRoll(1.1f, 0.3f, -0.4f);
    t->scale = {3, 3, 3};  // (does not count)
    const Vec3 across = light(lighting).light;
    CHECK(across.x == 0.0f);  // nothing there before
    lighting = shown();
    CHECK(near(light(lighting).light.x, 2 * 2.75f, 1e-2f) && near(light(lighting).light.y, 2 * 3.0f, 1e-2f) && near(light(lighting).light.z, 2 * 2.0f, 1e-2f));
    v->intensity = 0.0f;  // dark, not gone: the sky does not come in
    lighting = shown();
    CHECK(light(lighting).light.x == 0.0f && light(lighting).weight > 0.999f);
    render::unregisterLightProbeRendering();
}

// A pillar in the sun: a probe stands in it, those around it see each other past it, and one side is lit while the other is not.
void testPillar() {
    std::printf("a pillar between light and shade\n");
    const ProbeLayout l = probeLayout({6, 3, 6}, 1.0f);
    auto probes = openProbes(l);
    const auto at = [&](size_t x, size_t y, size_t z) -> ProbeBake::Probe& { return probes[x + (l.bricks[0] * 3 + 1) * (y + (l.bricks[1] * 3 + 1) * z)]; };
    for (size_t z = 0; z < 7; ++z)
        for (size_t y = 0; y < 4; ++y)
            for (size_t x = 0; x < 7; ++x) {
                const float light = z < 3 ? 10.0f : z == 3 ? 1.0f : 0.1f;
                at(x, y, z).l0 = {light, light, light};
                at(x, y, z).l1[0] = at(x, y, z).l1[1] = {};
                at(x, y, z).inWall = x == 3 && z == 3;
            }
    ProbeVolume v;
    v.grid = packProbes(l, 1.0f, probes);
    // (0.2 m of the cell away from the pillar's middle nobody but the probes in the shade and beside it has a say)
    const float shaded = sampleProbes({v}, WorldPosition{3.1f, 1.5f, 3.6f}, {0, 0, 1}).light.x, sunny = sampleProbes({v}, WorldPosition{3.1f, 1.5f, 2.4f}, {0, 0, -1}).light.x;
    std::printf("  shaded side %.2f, sunny side %.2f\n", shaded, sunny);
    CHECK(shaded < 0.25f && sunny > 8.0f);
}

// What probes keep of the day must hold a dark corner's color beside a sunlit place, and the sun of the bake exactly.
void testDayNumbers() {
    std::printf("light of the day, stored\n");
    for (const float bright : {1.0f, 0.7f, 0.01f, 1e-4f, 3e-5f}) {
        uint8_t bytes[4];
        float back[3];
        render::packShare({bright, bright * 0.6f, bright * 0.2f}, bytes);
        render::unpackShare(bytes, back);
        CHECK(near(back[0] / bright, 1.0f, 0.01f) && near(back[1] / bright, 0.6f, 0.01f) && near(back[2] / bright, 0.2f, 0.01f));
    }
    uint8_t none[4];
    float zero[3];
    render::packShare({0, 0, 0}, none);
    render::unpackShare(none, zero);
    CHECK(zero[0] == 0.0f && zero[1] == 0.0f && zero[2] == 0.0f);

    const Vec3 now = normalize(Vec3{0.45f, 0.88f, -0.12f});
    const std::vector<Vec3> suns = render::spreadSuns(16, now);
    CHECK(suns.size() == 16);
    std::vector<float> weights;
    const auto most = [&] { return *std::max_element(weights.begin(), weights.end()); };
    render::sunWeights(suns, now, weights);
    CHECK(most() > 0.99f);
    render::sunWeights(render::spreadSuns(16), now, weights);
    CHECK(most() < 0.95f);  // (a mixture of places of the sun, each with its own sunlit spots)
    // it moves on without a jump
    std::vector<float> before;
    render::sunWeights(suns, now, before);
    for (int i = 1; i <= 2000; ++i) {
        const float a = static_cast<float>(i) * 0.0005f;
        render::sunWeights(suns, normalize(now * std::cos(a) + Vec3{0.1f, 0.1f, 0.9f} * std::sin(a)), weights);
        float step = 0.0f, sum = 0.0f;
        for (size_t k = 0; k < weights.size(); ++k) step = std::max(step, std::abs(weights[k] - before[k])), sum += weights[k];
        CHECK(step < 0.05f && near(sum, 1.0f, 1e-3f));
        before = weights;
    }
}

// A file of version 2 kept the day in 6 bytes a probe: it is still read.
void testOldFile() {
    std::printf("a file of an older engine\n");
    const ProbeLayout l = probeLayout({3, 3, 3}, 1.0f);
    BakedProbes b;
    b.followDay = 1;
    auto grid = changed(*packProbes(l, 1.0f, openProbes(l)), [](ProbeTile& t) {
        t.lamps = t.light;
        t.responseScale.assign(4, 8.0f);
        t.response.assign(size_t{4} * ProbeTile::kResponseBytes, 0);
    });
    grid->suns = {{0, 1, 0}};
    b.grid = grid;
    std::string bytes = writeProbes(b);
    constexpr uint32_t now = 4 * ProbeTile::kResponseBytes, then = 4 * 64 * 6;
    bytes.resize(bytes.size() - now);
    for (uint32_t i = 0; i < then / 6; ++i)
        for (const int v : {255, 128, 51, 255, 128, 1}) bytes.push_back(static_cast<char>(v));
    const auto word = [&](size_t at) { uint32_t v; std::memcpy(&v, &bytes[at], 4); return v; };
    const uint32_t two = 2, entry = word(12) - 16, shorter = word(entry + 4) - now + then;
    std::memcpy(&bytes[8], &two, 4);
    std::memcpy(&bytes[entry + 4], &shorter, 4);
    std::string error;
    const auto old = readProbes(bytes, &error);
    CHECK(old != nullptr);
    if (!old) return;
    const ProbeTile& t = *old->grid->tiles[0];
    float share[3];
    render::unpackShare(&t.response[7 * 65], share);
    CHECK(near(share[0], 1.0f, 0.01f) && near(share[1], 0.252f, 0.01f) && near(share[2], 0.04f, 0.005f));
    CHECK(t.response[7 * 65 + 4] == 255 && t.response[7 * 65 + 5] == 128 && t.response[7 * 65 + 6] == 1);
}

// ================================================================================ with a GPU

struct Tracing {
    rhi::Device& device;
    PathTracer& tracer;
    DistanceTracer& distances;
    std::shared_ptr<RayScene> scene(const RaySceneDesc& desc) const {
        RaySceneData data;
        std::string error;
        CHECK(buildRayScene(desc, {.trees = tracer.needsTrees()}, data, &error));
        auto s = tracer.createScene(std::move(data), &error);
        CHECK(s != nullptr);
        return s;
    }
};

void addBox(RaySceneDesc& desc, Vec3 lo, Vec3 hi, uint32_t material) {
    RayMesh m;
    const Vec3 d = hi - lo, x{d.x, 0, 0}, y{0, d.y, 0}, z{0, 0, d.z};
    const auto side = [&](Vec3 corner, Vec3 a, Vec3 b) {
        const auto first = static_cast<uint32_t>(m.positions.size());
        for (const Vec3 p : {corner, corner + a, corner + a + b, corner + b}) m.positions.push_back(p);
        for (const uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) m.indices.push_back(first + i);
    };
    side(lo, z, y);
    side(lo + x, y, z);
    side(lo, x, z);
    side(lo + y, z, x);
    side(lo, y, x);
    side(lo + z, x, y);
    desc.instances.push_back({static_cast<uint32_t>(desc.meshes.size()), Mat4::identity(), {material}});
    desc.meshes.push_back(std::move(m));
}

struct Room {
    const char* name;
    Vec3 lo, hi;
};
// 8 x 6 m, two floors, outer walls and floors 10 cm thick, the wall between the rooms 5 cm.
constexpr float kWall = 0.1f, kInner = 0.05f;
const Room kRooms[4] = {{"down left, a window to the sun", {kWall, 0.05f, kWall}, {4, 2.6f, 6 - kWall}},
                        {"down right, no light", {4 + kInner, 0.05f, kWall}, {8 - kWall, 2.6f, 6 - kWall}},
                        {"up left, a red lamp", {kWall, 2.7f, kWall}, {4, 5.2f, 6 - kWall}},
                        {"up right, no light", {4 + kInner, 2.7f, kWall}, {8 - kWall, 5.2f, 6 - kWall}}};

struct Box {
    Vec3 lo, hi;
    uint32_t material = 0;
};
constexpr size_t kFront = 5;  // the wall towards the viewer: left out to look inside
const std::vector<Box>& houseBoxes() {
    static const std::vector<Box> boxes = {
        {{-30, -1, -30}, {38, 0, 36}, 1},  // the ground
        {{0, -0.5f, 0}, {8, 0.05f, 6}},
        {{0, 2.6f, 0}, {8, 2.7f, 6}},
        {{0, 5.2f, 0}, {8, 5.3f, 6}},
        {{0, 0, 0}, {8, 5.3f, kWall}},
        {{0, 0, 6 - kWall}, {8, 5.3f, 6}},
        {{8 - kWall, 0, 0}, {8, 5.3f, 6}},
        {{4, 0, 0}, {4 + kInner, 5.3f, 6}},
        // the left wall, with a window of 2 x 1.2 m downstairs
        {{0, 2.6f, 0}, {kWall, 5.3f, 6}},
        {{0, 0, 0}, {kWall, 1.0f, 6}},
        {{0, 2.2f, 0}, {kWall, 2.7f, 6}},
        {{0, 0, 0}, {kWall, 2.7f, 2}},
        {{0, 0, 4}, {kWall, 2.7f, 6}},
    };
    return boxes;
}

RaySceneDesc house() {
    RaySceneDesc d;
    d.materials = {{.baseColor = {0.7f, 0.7f, 0.7f}}, {.baseColor = {0.35f, 0.4f, 0.25f}}};
    d.sky = {{0.8f, 1.0f, 1.3f}, {0.9f, 0.9f, 0.9f}, {0.3f, 0.3f, 0.3f}};
    d.lights.push_back({.type = RayLight::Type::Directional, .direction = normalize(Vec3{0.6f, -0.7f, 0.35f}), .color = {4.0f, 3.8f, 3.4f}, .size = 0.005f});
    d.lights.push_back({.type = RayLight::Type::Point, .position = {2, 4.4f, 3}, .color = {3.0f, 0.3f, 0.2f}, .range = 8, .size = 0.05f});
    for (const Box& b : houseBoxes()) addBox(d, b.lo, b.hi, b.material);
    return d;
}

// Points on the six sides of a room, a little inside it.
std::vector<Receiver> pointsOf(const Room& room, float step) {
    std::vector<Receiver> out;
    const Vec3 size = room.hi - room.lo;
    const float s[3] = {size.x, size.y, size.z}, lo[3] = {room.lo.x, room.lo.y, room.lo.z};
    for (int axis = 0; axis < 3; ++axis)
        for (const bool high : {false, true}) {
            const int u = (axis + 1) % 3, v = (axis + 2) % 3;
            const int nu = static_cast<int>(s[u] / step), nv = static_cast<int>(s[v] / step);
            for (int i = 0; i < nu; ++i)
                for (int j = 0; j < nv; ++j) {
                    float p[3], n[3] = {};
                    p[u] = lo[u] + (static_cast<float>(i) + 0.5f) / static_cast<float>(nu) * s[u];
                    p[v] = lo[v] + (static_cast<float>(j) + 0.5f) / static_cast<float>(nv) * s[v];
                    p[axis] = lo[axis] + (high ? s[axis] - 0.001f : 0.001f);
                    n[axis] = high ? -1.0f : 1.0f;
                    out.push_back({{p[0], p[1], p[2]}, Receiver::Kind::Surface, {n[0], n[1], n[2]}, static_cast<uint32_t>(out.size())});
                }
        }
    return out;
}

struct Fit {
    float truth = 0, mean = 0, error = 0, worst = 0;  // luminance: averages, the average and the largest difference
};
Fit compare(const std::vector<Receiver>& at, const std::vector<TraceResult>& truth, const ProbeVolume& volume) {
    Fit f;
    for (size_t i = 0; i < at.size(); ++i) {
        const ProbeSample s = sampleProbes({volume}, WorldPosition(at[i].position), at[i].direction);
        const float a = luminance(truth[i].light), b = luminance(s.on(at[i].direction)), n = static_cast<float>(at.size());
        f.truth += a / n;
        f.mean += b / n;
        f.error += std::abs(a - b) / n;
        f.worst = std::max(f.worst, std::abs(a - b));
    }
    return f;
}

// Walks along the floor and a wall of a room in steps of a millimetre: what the light changes by in one step at most, and how
// much of it there is. Where cells of the two kinds meet there must be no line.
struct Seams {
    float light = 0.0f, step = 0.0f;
};
Seams seams(const Room& room, const ProbeVolume& volume) {
    Seams out;
    const std::vector<ProbeVolume> volumes{volume};
    const auto walk = [&](Vec3 from, Vec3 along, float length, Vec3 normal) {
        float last = -1.0f;
        const int steps = static_cast<int>(length / 0.001f);
        for (int i = 0; i < steps; ++i) {
            const float v = luminance(sampleProbes(volumes, WorldPosition(from + along * (static_cast<float>(i) * 0.001f)), normal).on(normal));
            if (last >= 0.0f) out.step = std::max(out.step, std::abs(v - last));
            last = v;
            out.light = std::max(out.light, v);
        }
    };
    const Vec3 size = room.hi - room.lo;
    for (const float share : {0.13f, 0.52f, 0.87f}) {
        walk(room.lo + Vec3{0.01f, 0.001f, size.z * share}, {1, 0, 0}, size.x - 0.02f, {0, 1, 0});
        walk(room.lo + Vec3{size.x * share, 0.001f, 0.01f}, {0, 0, 1}, size.z - 0.02f, {0, 1, 0});
        walk(room.lo + Vec3{0.001f, size.y * share, 0.01f}, {0, 0, 1}, size.z - 0.02f, {1, 0, 0});
        walk(room.lo + Vec3{size.x * share, 0.01f, 0.001f}, {0, 1, 0}, size.y - 0.02f, {0, 0, 1});
    }
    return out;
}

void testHouse(const Tracing& t) {
    std::printf("a house with thin walls\n");
    const auto scene = t.scene(house());
    std::string error;
    std::vector<Receiver> points[4];
    std::vector<TraceResult> truth[4];
    for (int r = 0; r < 4; ++r) {
        points[r] = pointsOf(kRooms[r], 0.23f);
        auto job = t.tracer.createJob(scene, points[r], {.samples = 256, .bounces = 6, .portionMs = 100}, &error);
        CHECK(job != nullptr);
        job->finish();
        truth[r] = job->results();
    }
    struct Case {
        float spacing, yaw;
        Vec3 shift;
    };
    for (const Case& c : {Case{1.0f, 0.0f, {0.13f, 0.21f, 0.07f}}, Case{1.0f, 0.5f, {0, 0, 0}}, Case{0.6f, 0.0f, {0, 0, 0}}, Case{1.5f, 0.0f, {0, 0, 0}}}) {
        ProbeBakeSettings s;
        s.center = Vec3{4, 2.65f, 3} + c.shift;
        s.rotation = quatFromYawPitchRoll(c.yaw);
        s.size = {11, 6, 11};
        s.spacing = c.spacing;
        s.samples = 256;
        s.bounces = 6;
        s.portionMs = 100;
        auto bake = ProbeBake::create(t.tracer, t.distances, scene, s, &error);
        CHECK(bake != nullptr);
        if (!bake) return;
        const auto start = std::chrono::steady_clock::now();
        bake->finish();
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        CHECK(bake->grid() && bake->error().empty() && sound(*bake->grid()));
        const ProbeBake::Stats& st = bake->stats();
        std::printf(" spacing %.1f, yaw %.1f: %u probes (%u in walls), %u bricks, %u of %u cells guarded, %.0f KB, noise %.3f, %.1f s\n", c.spacing, c.yaw, st.probes, st.inWalls, st.bricks,
                    st.guardedCells, st.bricks * 27, static_cast<double>(bake->grid()->bytes()) / 1024, st.noise, seconds);
        ProbeVolume v;
        v.grid = bake->grid();
        v.rotation = s.rotation;
        v.corner = WorldPosition(s.center + rotate(s.rotation, probeLayout(s.size, s.spacing).corner));
        // the same light read as plain probes do: only between the eight around, whatever stands there
        ProbeVolume plain = v;
        plain.grid = withoutVisibility(*bake->grid());
        for (int r = 0; r < 4; ++r) {
            const Fit f = compare(points[r], truth[r], v), p = compare(points[r], truth[r], plain);
            std::printf("  %-32s light %.4f, probes %.4f, off by %.4f (worst %.4f); without visibility %.4f, off by %.4f (worst %.4f)\n", kRooms[r].name, f.truth, f.mean, f.error,
                        f.worst, p.mean, p.error, p.worst);
            // (with a spacing of 1.5 m a room is one or two cells high: no more than a trace may get in there either)
            const bool dark = f.truth < 1e-3f;
            if (dark) CHECK(p.mean > 0.1f && f.mean < (c.spacing > 1.2f ? 0.02f : 0.01f) * p.mean + 1e-4f);
            else CHECK(f.error < p.error * 0.55f && near(f.mean, f.truth, f.truth * (c.spacing < 0.8f ? 0.1f : 0.28f)));
            const Seams line = seams(kRooms[r], v), usual = seams(kRooms[r], plain);
            std::printf("    largest step on 1 mm: %.4f of %.3f (without visibility %.4f)\n", line.step, line.light, usual.step);
        }
    }
}

uint32_t bricksOf(const ProbeGrid& grid, uint32_t level) {
    uint32_t n = 0;
    for (const auto& t : grid.tiles)
        if (t)
            for (const auto& b : t->bricks) n += b.level == level;
    return n;
}

// Closer probes at the house, wide ones over the meadow: far fewer, and as good as close ones everywhere.
void testLevels(const Tracing& t) {
    std::printf("probes that stand closer where they are needed\n");
    const auto scene = t.scene(house());
    std::string error;
    ProbeBakeSettings s;
    s.center = {4.13f, 11.86f, 3.07f};
    s.size = {48, 24, 48};
    s.samples = 256;
    s.bounces = 6;
    s.portionMs = 100;
    std::vector<Receiver> points[4], ground, air;
    for (int r = 0; r < 4; ++r) points[r] = pointsOf(kRooms[r], 0.4f);
    for (int i = 0; i < 400; ++i) {
        const float x = -18.0f + static_cast<float>(i % 20) * 2.2f, z = -18.0f + static_cast<float>(i / 20) * 2.2f;
        const bool inside = x > -0.4f && x < 8.4f && z > -0.4f && z < 6.4f;
        if (!inside) ground.push_back({{x, 0.001f, z}, Receiver::Kind::Surface, {0, 1, 0}, static_cast<uint32_t>(i)});
        air.push_back({{x, 6.5f + static_cast<float>(i * 7 % 16), z}, Receiver::Kind::Surface, normalize(Vec3{0.3f, static_cast<float>(i % 3) - 1.0f, 0.5f}), static_cast<uint32_t>(i)});
    }
    const auto traced = [&](const std::vector<Receiver>& at) {
        auto job = t.tracer.createJob(scene, at, {.samples = 512, .bounces = 6, .portionMs = 100}, &error);
        CHECK(job != nullptr);
        job->finish();
        return job->results();
    };
    std::vector<TraceResult> truth[4];
    for (int r = 0; r < 4; ++r) truth[r] = traced(points[r]);
    const auto onGround = traced(ground), inAir = traced(air);
    uint32_t probes[2] = {};
    Fit fits[2][6];
    for (int k = 0; k < 2; ++k) {
        s.widest = k ? 8.0f : 0.0f;
        const auto start = std::chrono::steady_clock::now();
        auto bake = ProbeBake::create(t.tracer, t.distances, scene, s, &error);
        CHECK(bake != nullptr);
        if (!bake) return;
        bake->finish();
        CHECK(bake->error().empty() && bake->grid() && sound(*bake->grid()));
        if (!bake->grid()) return;
        const ProbeBake::Stats& st = bake->stats();
        probes[k] = st.probes;
        std::printf(" widest %.0f m: %u probes, bricks of 1, 2, 4, 8 m: %u %u %u %u, %.0f KB, %.1f s\n", static_cast<double>(std::max(s.widest, s.spacing)), st.probes, st.levels[0], st.levels[1],
                    st.levels[2], st.levels[3], static_cast<double>(bake->grid()->bytes()) / 1024, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
        ProbeVolume v;
        v.grid = bake->grid();
        v.corner = WorldPosition(s.center + probeLayout(s.size, s.spacing).corner);
        for (int r = 0; r < 4; ++r) fits[k][r] = compare(points[r], truth[r], v);
        fits[k][4] = compare(ground, onGround, v);
        fits[k][5] = compare(air, inAir, v);
        for (int i = 0; i < 6; ++i)
            std::printf("  %-32s light %.4f, probes %.4f, off by %.4f (worst %.4f)\n", i < 4 ? kRooms[i].name : i == 4 ? "the meadow" : "the air", fits[k][i].truth, fits[k][i].mean, fits[k][i].error,
                        fits[k][i].worst);
        if (k == 0) continue;
        CHECK(bricksOf(*v.grid, 0) > 0 && bricksOf(*v.grid, 1) > 0 && st.levels[2] > 0);
        // where bricks of two sizes meet there is no line: walks over the meadow and through the air, past the house
        float light = 0.0f, step = 0.0f;
        for (int w = 0; w < 24; ++w) {
            const bool ground2 = w < 8;
            const float at = -17.0f + static_cast<float>(w % 8) * 5.1f, high = ground2 ? 0.001f : w < 16 ? 5.9f : 9.3f;
            for (const bool alongX : {true, false}) {
                float last = -1.0f;
                for (int i = 0; i < 8000; ++i) {
                    const float along = -17.0f + static_cast<float>(i) * 0.005f;
                    const Vec3 p = alongX ? Vec3{along, high, at} : Vec3{at, high, along};
                    if (p.x > -1.3f && p.x < 9.3f && p.z > -1.3f && p.z < 7.3f && p.y < 5.5f) {
                        last = -1.0f;
                        continue;
                    }
                    const float now = luminance(sampleProbes({v}, WorldPosition(p), {0, 1, 0}).on({0, 1, 0}));
                    if (last >= 0.0f) step = std::max(step, std::abs(now - last));
                    last = now;
                    light = std::max(light, now);
                }
            }
        }
        std::printf("  largest step on 5 mm outside: %.4f of %.3f\n", static_cast<double>(step), static_cast<double>(light));
        CHECK(step < light * 0.02f);
    }
    CHECK(probes[1] * 5 < probes[0]);
    for (int i = 0; i < 6; ++i) CHECK(fits[1][i].error < fits[0][i].error * 1.15f + fits[0][i].truth * 0.02f + 1e-4f);
}

// The light of another hour, worked out from one bake, against a bake at that hour.
void testDay(const Tracing& t) {
    std::printf("the time of day\n");
    std::string error;
    RaySceneDesc desc = house();
    const RayLight sun = desc.lights[0];
    const RaySky noon = desc.sky;
    desc.lights.erase(desc.lights.begin());
    const auto scene = t.scene(desc);
    ProbeBakeSettings s;
    s.center = {4.13f, 2.86f, 3.07f};
    s.size = {11, 6, 11};
    s.samples = 512;
    s.bounces = 6;
    s.portionMs = 100;
    s.followDay = true;
    s.suns = render::spreadSuns(16);
    s.daySamples = 256;
    s.day = {noon.up, noon.horizon, noon.down, sun.direction * -1.0f, sun.color};
    const auto start = std::chrono::steady_clock::now();
    auto bake = ProbeBake::create(t.tracer, t.distances, scene, s, &error);
    CHECK(bake != nullptr);
    if (!bake) return;
    bake->finish();
    CHECK(bake->error().empty() && bake->grid() && sound(*bake->grid()) && bake->grid()->suns.size() == 16);
    if (!bake->grid()) return;
    std::printf("  %.0f KB, %.1f s\n", static_cast<double>(bake->grid()->bytes()) / 1024, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    struct Hour {
        const char* name;
        render::DistantLight light;
    };
    const Hour hours[] = {{"as it was baked", s.day},
                          {"evening", {{0.2f, 0.25f, 0.5f}, {0.9f, 0.5f, 0.3f}, {0.1f, 0.1f, 0.1f}, normalize(Vec3{-0.8f, 0.35f, 0.2f}), {3.0f, 1.8f, 0.9f}}},
                          {"night", {{0.01f, 0.012f, 0.03f}, {0.01f, 0.01f, 0.02f}, {0.003f, 0.003f, 0.003f}, normalize(Vec3{0.3f, -0.8f, 0.1f}), {4, 4, 4}}}};
    for (const Hour& h : hours) {
        ProbeVolume v;
        v.corner = WorldPosition(s.center + probeLayout(s.size, s.spacing).corner);
        v.grid = changed(*bake->grid(), [&](ProbeTile& tile) {
            render::RelitTile lit = render::relight(*bake->grid(), tile, h.light);
            tile.light = std::move(lit.light);
            tile.scale = lit.scale;
        });
        // the same hour, baked: the sun adds only what surfaces reflect of it
        RaySceneDesc then = desc;
        then.sky = {h.light.up, h.light.horizon, h.light.down};
        if (h.light.toSun.y > 0.0f)
            then.lights.push_back({.type = RayLight::Type::Directional, .direction = h.light.toSun * -1.0f, .color = h.light.sun, .size = 0.005f, .direct = false});
        ProbeBakeSettings fixed = s;
        fixed.followDay = false;
        auto baked = ProbeBake::create(t.tracer, t.distances, t.scene(then), fixed, &error);
        baked->finish();
        ProbeVolume want = v;
        want.grid = baked->grid();
        double sum = 0.0, off = 0.0;
        for (int i = 0; i < 4000; ++i) {
            const Vec3 at{-1.0f + static_cast<float>(i % 20) * 0.5f, 0.1f + static_cast<float>(i / 20 % 10) * 0.53f, -1.5f + static_cast<float>(i / 200) * 0.45f};
            for (const Vec3 n : {Vec3{0, 1, 0}, Vec3{0, -1, 0}, Vec3{1, 0, 0}, Vec3{0, 0, -1}}) {
                const double a = static_cast<double>(luminance(sampleProbes({want}, WorldPosition(at), n).on(n))), b = static_cast<double>(luminance(sampleProbes({v}, WorldPosition(at), n).on(n)));
                sum += a;
                off += std::abs(a - b);
            }
        }
        std::printf("  %-16s light %.4f, off by %.1f %%\n", h.name, sum / 16000, 100 * off / sum);
        CHECK(off < sum * 0.12);
        const auto file = writeProbes([&] {
            BakedProbes b;
            b.grid = v.grid;
            return b;
        }());
        const auto back = readProbes(file, &error);
        CHECK(back && back->grid->suns.size() == 16 && back->grid->tiles[0]->response == v.grid->tiles[0]->response && back->grid->tiles[0]->lamps == v.grid->tiles[0]->lamps);
    }
}

// A corridor with a pleated curtain to a sunny yard and a dark end, and its probes.
Vec3 fold(float x) { return {x, 0, 0.16f + 0.1f * std::sin(x * 12.566f)}; }
struct Corridor {
    RaySceneDesc desc;
    ProbeBakeSettings settings;
    ProbeVolume probes;  // no grid: the bake failed
};
Corridor corridor(const Tracing& t) {
    std::string error;
    Corridor c;
    RaySceneDesc& desc = c.desc;
    desc.sky = {{0.14f, 0.23f, 0.34f}, {0.15f, 0.23f, 0.31f}, {0.06f, 0.06f, 0.06f}};
    desc.materials = {{.baseColor = {0.6f, 0.57f, 0.52f}}, {.baseColor = {0.5f, 0.1f, 0.05f}, .twoSided = true}, {.baseColor = {0.1f, 0.4f, 0.08f}}};
    const struct { Vec3 lo, hi; uint32_t material; } boxes[] = {
        {{-1, -0.3f, -9}, {13, 0, 3}, 0}, {{-1, 3, -0.3f}, {13, 3.3f, 3}, 0}, {{-1, 0, 2.5f}, {13, 3, 2.8f}, 0}, {{-0.3f, 0, -0.3f}, {0, 3, 2.5f}, 0}, {{12, 0, -0.3f}, {12.3f, 3, 2.5f}, 0},
        {{0, 0, -0.3f}, {1, 3, 0}, 0}, {{4, 0, -0.3f}, {12, 3, 0}, 0}, {{7, 0, 0}, {7.2f, 3, 1.4f}, 0}, {{-1, 0, -5}, {5, 3, -4.7f}, 2}};
    for (const auto& b : boxes) addBox(desc, b.lo, b.hi, b.material);
    RayMesh cloth;
    constexpr uint32_t kFolds = 340;
    for (uint32_t i = 0; i <= kFolds; ++i)
        for (const float y : {0.0f, 2.8f}) cloth.positions.push_back(fold(0.8f + static_cast<float>(i) * 0.01f) + Vec3{0, y, 0});
    for (uint32_t i = 0; i < kFolds; ++i)
        for (const uint32_t k : {0u, 2u, 1u, 1u, 2u, 3u}) cloth.indices.push_back(i * 2 + k);
    desc.instances.push_back({static_cast<uint32_t>(desc.meshes.size()), Mat4::identity(), {1}});
    desc.meshes.push_back(std::move(cloth));

    ProbeBakeSettings& s = c.settings;
    s.center = {6, 1.6f, 0.65f};
    s.size = {15, 6, 9};
    s.samples = 1;
    s.portionMs = 100;
    s.followDay = true;
    s.daySamples = 256;
    s.mostTimes = 16;
    s.day = {desc.sky.up, desc.sky.horizon, desc.sky.down, normalize(Vec3{-0.25f, 0.8f, -0.55f}), {3.5f, 3.3f, 3.0f}};
    s.suns = render::spreadSuns(4, s.day.toSun);
    auto bake = ProbeBake::create(t.tracer, t.distances, t.scene(desc), s, &error);
    CHECK(bake != nullptr);
    if (!bake) return c;
    bake->finish();
    CHECK(bake->grid() && sound(*bake->grid()));
    if (!bake->grid()) return c;
    ProbeVolume& v = c.probes;
    v.corner = WorldPosition(s.center + probeLayout(s.size, s.spacing).corner);
    v.grid = changed(*bake->grid(), [&](ProbeTile& tile) {
        render::RelitTile lit = render::relight(*bake->grid(), tile, s.day);
        tile.light = std::move(lit.light);
        tile.scale = lit.scale;
    });
    return c;
}

// The house without its front wall, lit by nothing but probes, as the renderer draws it: every pixel must be what reading the
// grid on the CPU says, near the origin, far from it and turned, forward and deferred.
// A corridor beside a sunlit court, with a pleated curtain in its arch and a dark end around the corner. No spot of the curtain's
// shaded side may show the court's light, and the dark end must be even: neither blotches nor black holes, however few paths found
// their way into it.
void testCurtain(const Tracing& t) {
    std::printf("a curtain between sun and shade\n");
    std::string error;
    Corridor made = corridor(t);
    RaySceneDesc& desc = made.desc;
    const ProbeBakeSettings& s = made.settings;
    const ProbeVolume& v = made.probes;
    if (!v.grid) return;
    desc.lights.push_back({.type = RayLight::Type::Directional, .direction = s.day.toSun * -1.0f, .color = s.day.sun, .size = 0.005f, .direct = false});
    RaySceneData cast;
    CHECK(buildRayScene(desc, {}, cast, &error));
    // Spots of eight places each, that the eye sees.
    const Vec3 eye{2.5f, 1.6f, 2.3f}, inside{11.0f, 1.5f, 2.2f};
    std::vector<Receiver> places;
    std::vector<Vec3> eyes;
    std::vector<uint32_t> spots;
    const auto spot = [&](Vec3 from, auto&& place) {
        const size_t first = places.size();
        for (int k = 0; k < 8; ++k) {
            Receiver r = place(k);
            const Vec3 to = r.position - from;
            const float far = std::sqrt(lengthSq(to));
            if (dot(r.direction, to) > 0.0f) r.direction = r.direction * -1.0f;
            r.position = r.position + r.direction * 0.002f;
            r.seed = static_cast<uint32_t>(places.size());
            const RayHit hit = traceNearest(cast, from, to * (1.0f / far));
            if (dot(r.direction, to) < -0.05f * far && hit.t > far - 0.02f) places.push_back(r), eyes.push_back(from);
        }
        if (places.size() - first < 5) places.resize(first), eyes.resize(first);
        else spots.push_back(static_cast<uint32_t>(first));
    };
    for (int i = 0; i < 100; ++i)
        for (const float y : {0.7f, 1.3f, 1.9f})
            spot(eye, [&](int k) {
                const float x = 1.05f + static_cast<float>(i) * 0.029f;
                const Vec3 along = fold(x + 0.005f) - fold(x - 0.005f);
                return Receiver{fold(x) + Vec3{0, y + static_cast<float>(k) * 0.03f, 0}, Receiver::Kind::Surface, normalize(Vec3{-along.z, 0, along.x}), 0};
            });
    const size_t folds = spots.size();
    const size_t curtain = places.size();
    for (int i = 0; i < 14; ++i)
        for (int j = 0; j < 9; ++j) {
            const float a = 7.5f + static_cast<float>(i) * 0.31f, b = 0.2f + static_cast<float>(j) * 0.29f;
            spot(inside, [&](int k) { return Receiver{{a + static_cast<float>(k % 4) * 0.05f, b + static_cast<float>(k / 4) * 0.1f, 0}, Receiver::Kind::Surface, {0, 0, 1}, 0}; });
        }
    spots.push_back(static_cast<uint32_t>(places.size()));
    // what shines through the curtain: the light on its other side, asked for from there
    const size_t front = places.size();
    for (size_t i = 0; i < curtain; ++i) {
        Receiver r = places[i];
        r.position = r.position - r.direction * 0.004f;
        r.direction = r.direction * -1.0f;
        r.seed = static_cast<uint32_t>(places.size());
        places.push_back(r);
    }
    auto job = t.tracer.createJob(t.scene(desc), places, {.samples = 16384, .bounces = 8, .portionMs = 100}, &error);
    CHECK(job != nullptr);
    if (!job) return;
    job->finish();
    const auto truth = job->results();
    std::vector<float> off[2];
    float tinted = 0.0f;
    for (size_t i = 0; i + 1 < spots.size(); ++i) {
        Vec3 want, got;
        for (uint32_t k = spots[i]; k < spots[i + 1]; ++k) {
            want = want + truth[k].light;
            got = got + sampleProbes({v}, WorldPosition(places[k].position), places[k].direction, (eyes[k] - places[k].position) * 0.5f).on(places[k].direction);
        }
        off[i < folds ? 0 : 1].push_back(std::log2((luminance(got) + 1e-7f) / (luminance(want) + 1e-7f)));
        if (i >= folds) tinted = std::max(tinted, std::abs(std::log2(got.x / std::max(got.y, 1e-9f)) - std::log2(want.x / want.y)));
    }
    std::vector<float> through;
    for (size_t i = 0; i < folds; ++i) {
        Vec3 want, got;
        for (uint32_t k = spots[i]; k < spots[i + 1]; ++k) {
            const Receiver& r = places[front + k];
            want = want + truth[front + k].light;
            got = got + sampleProbes({v}, WorldPosition(r.position), r.direction, (eyes[k] - r.position) * -0.5f).on(r.direction);
        }
        through.push_back(std::log2((luminance(got) + 1e-7f) / (luminance(want) + 1e-7f)));
    }
    std::sort(through.begin(), through.end());
    if (!through.empty()) {
        std::printf("  the curtain's other side: %.2f, darkest %.2f, brightest %.2f\n", static_cast<double>(through[through.size() / 2]), static_cast<double>(through.front()), static_cast<double>(through.back()));
        CHECK(std::abs(through[through.size() / 2]) < 0.7f && through.front() > -1.5f && through.back() < 1.8f);
    }
    for (auto& o : off) std::sort(o.begin(), o.end());
    CHECK(off[0].size() > 100 && off[1].size() > 60);
    if (off[0].empty() || off[1].empty()) return;
    std::printf("  stops from the truth: curtain %.2f, brightest %.2f (%zu spots); dark end %.2f to %.2f, tint %.2f (%zu)\n", static_cast<double>(off[0][off[0].size() / 2]),
                static_cast<double>(off[0].back()), off[0].size(), static_cast<double>(off[1].front()), static_cast<double>(off[1].back()), static_cast<double>(tinted), off[1].size());
    CHECK(std::abs(off[0][off[0].size() / 2]) < 0.5f && off[0].back() < 1.8f);
    CHECK(off[1].front() > -1.0f && off[1].back() < 1.0f && tinted < 0.8f);
}

// Probes placed by hand: light around them, nothing elsewhere, and no light from the next room either.
void testPoints(const Tracing& t) {
    std::printf("probes placed by hand\n");
    const auto scene = t.scene(house());
    ProbeBakeSettings s;
    s.center = {4, 2.7f, 3};
    s.size = {12, 6, 12};
    s.spacing = 0.7f;
    s.samples = 64;
    s.portionMs = 100;
    std::string error;
    auto all = ProbeBake::create(t.tracer, t.distances, scene, s, &error);
    s.everywhere = false;
    s.points = {{{2, 4, 3}, 0.8f}, {{6, 1.3f, 3}, 0.0f}};  // under the lamp, and one in the dark
    auto some = ProbeBake::create(t.tracer, t.distances, scene, s, &error);
    CHECK(all && some);
    if (!all || !some) return;
    all->finish();
    some->finish();
    CHECK(some->error().empty() && some->grid() && sound(*some->grid()));
    if (!some->grid()) return;
    CHECK(some->stats().probes < all->stats().probes / 10 && some->grid()->brickCount() < all->grid()->brickCount());
    ProbeVolume a, b;
    a.grid = all->grid();
    b.grid = some->grid();
    a.corner = b.corner = WorldPosition{} + (s.center + probeLayout(s.size, s.spacing).corner);
    const auto at = [&](const ProbeVolume& v, Vec3 p) { return sampleProbes({v}, WorldPosition{} + p, {}); };
    const ProbeSample whole = at(a, {2, 4, 3}), lamp = at(b, {2, 4, 3}), dark = at(b, {6, 1.3f, 3}), far = at(b, {2, 1.3f, 3});
    std::printf("  %u probes instead of %u; under the lamp %.3f (all of them %.3f), in the dark %.4f\n", some->stats().probes, all->stats().probes,
                static_cast<double>(lamp.light.x), static_cast<double>(whole.light.x), static_cast<double>(dark.light.x));
    CHECK(lamp.weight > 0.999f && near(lamp.light.x / whole.light.x, 1.0f, 0.15f));
    CHECK(dark.weight > 0.999f && luminance(dark.light) < 1e-3f);
    CHECK(far.weight == 0.0f);
}

void testDrawn(render::AppWindow& app, const Tracing& t, const std::string& picture) {
    std::printf("the house, drawn\n");
    std::string error;
    const RaySceneDesc desc = house();
    const auto scene = t.scene(desc);
    // what a pixel sees
    RaySceneDesc open;
    open.materials = desc.materials;
    for (size_t i = 0; i < houseBoxes().size(); ++i)
        if (i != kFront) addBox(open, houseBoxes()[i].lo, houseBoxes()[i].hi, houseBoxes()[i].material);
    RaySceneData seen;
    CHECK(buildRayScene(open, {}, seen, &error));

    render::SceneRenderer renderer;
    if (!renderer.init(app.device(), ME_SHADER_DIR, &error)) {
        std::printf("  renderer: %s\n", error.c_str());
        CHECK(false);
        return;
    }
    renderer.leanPipelines().setMode(render::LeanPipelines::Mode::Always);  // (without the code of what these views have none of)
    const uint32_t W = picture.empty() ? 320 : 960, H = picture.empty() ? 180 : 540;
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    constexpr float kUnit = 10000.0f / 3.14159265f;  // nits the light 1 of the bake is shown with
    struct Case {
        const char* name;
        WorldPosition at;
        float yaw;
        RenderPath path;
        bool levels = false;  // probes up to 8 m apart, loaded from a file as the camera needs them
    };
    const Case cases[] = {{"forward", {}, 0.0f, RenderPath::ClusteredForward},
                          {"far away, turned", WorldPosition::at(3e6 + 0.37, 12.5, -7e5), 0.7f, RenderPath::ClusteredForward},
                          {"deferred", {}, 0.0f, RenderPath::Deferred},
                          {"levels, from a file", WorldPosition::at(-4e5, 3, 8e5), -0.4f, RenderPath::ClusteredForward, true}};
    ProbeBakeSettings s;
    s.center = {4.13f, 2.86f, 3.07f};
    s.size = {11, 6, 11};
    s.samples = 256;
    s.portionMs = 100;
    auto bake = ProbeBake::create(t.tracer, t.distances, scene, s, &error);
    bake->finish();
    ProbeBakeSettings wide = s;
    wide.size = {50, 20, 50};
    wide.widest = 8.0f;
    wide.tileBricks = 4;
    auto levels = ProbeBake::create(t.tracer, t.distances, scene, wide, &error);
    CHECK(levels != nullptr);
    levels->finish();
    RaySceneDesc live = desc;  // the same with a sun that is not in the probes, only what surfaces reflect of it, and no lamp
    live.lights.resize(1);
    live.lights[0].direct = false;
    auto bounced = ProbeBake::create(t.tracer, t.distances, t.scene(live), s, &error);
    CHECK(bounced != nullptr);
    bounced->finish();
    BakedProbes kept;
    kept.grid = levels->grid();
    const std::filesystem::path file = std::filesystem::temp_directory_path() / ("lightprobes_tests_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".lightprobes");
    CHECK(saveProbes(kept, file, &error));
    for (const Case& c : cases) {
        const ProbeBakeSettings& baked = c.levels ? wide : s;
        const std::shared_ptr<const ProbeGrid> grid = c.levels ? levels->grid() : bake->grid();
        const Vec3 corner = baked.center + probeLayout(baked.size, baked.spacing).corner;
        const Quat turn = quatFromYawPitchRoll(c.yaw);
        const auto world = [&](Vec3 p) { return c.at + rotate(turn, p); };
        render::SceneView view;
        const Vec3 eye{4, 2.8f, 14.5f};
        view.cameraPosition = world(eye);
        const Vec3 at = view.cameraPosition;
        view.view = lookAt({}, rotate(turn, {0, 0, -1}), {0, 1, 0});  // (the place apart: floats cannot hold both far away)
        for (int r = 0; r < 3; ++r) view.view.m[3][r] = -(view.view.m[0][r] * at.x + view.view.m[1][r] * at.y + view.view.m[2][r] * at.z);
        view.fovY = 0.75f;
        view.farPlane = 300.0f;
        const float aspect = static_cast<float>(W) / static_cast<float>(H);
        view.projection = perspective(view.fovY, aspect, view.nearPlane, view.farPlane);
        view.drawGrid = false;
        view.lighting.sunIntensity = 0.0f;
        view.environment.exposure.mode = 0;
        view.environment.exposure.fixedEV = 12.0f;
        view.environment.bloom.intensity = 0.0f;
        std::vector<render::DrawItem> items;
        for (size_t i = 0; i < houseBoxes().size(); ++i) {
            if (i == kFront) continue;
            const Box& b = houseBoxes()[i];
            render::DrawItem item;
            const WorldPosition p = world(Vec3{(b.lo.x + b.hi.x) * 0.5f, b.lo.y, (b.lo.z + b.hi.z) * 0.5f});  // (the built-in cube stands on its position)
            const Vec3 size = b.hi - b.lo;
            const float position[3] = {p.x, p.y, p.z}, scale[3] = {size.x, size.y, size.z};
            std::copy(position, position + 3, item.instance.position);
            std::copy(scale, scale + 3, item.instance.scale);
            item.instance.yaw = c.yaw;
            item.positionRest = p.rest;
            item.instance.tint = render::packTint(0.7f, 0.7f, 0.7f);
            items.push_back(item);
        }
        const auto draw = [&] {
            const auto target = renderer.createTarget();
            renderer.setTarget(target);
            renderer.ensureTarget(W, H);
            renderer.setQuality(quality);
            renderer.setRenderPath(c.path);
            for (int f = 0; f < 2; ++f) {
                view.cut = f == 0;
                app.device().immediate([&](rhi::CommandList& cmd) { renderer.render(cmd, 0, view, items); });
            }
            auto pixels = rhi::readTexture(app.device(), renderer.colorImage(), W, H);
            app.device().waitIdle();
            renderer.setTarget(0);
            renderer.destroyTarget(target);
            return pixels;
        };
        const auto save = [&](const char* what, const std::vector<uint8_t>& rgba) {
            if (picture.empty()) return;
            std::ofstream out(picture + "_" + what + ".ppm", std::ios::binary);
            out << "P6\n" << W << " " << H << "\n255\n";
            for (size_t i = 0; i + 3 < rgba.size(); i += 4) out.write(reinterpret_cast<const char*>(&rgba[i]), 3);
        };
        // Light 1 from everywhere, out of probes: what the light 1 looks like. The same as a white sky, reflections included.
        view.lighting.ambientIntensity = 10000.0f;
        for (int k = 0; k < 3; ++k) view.lighting.ambientSky[k] = view.lighting.ambientEquator[k] = view.lighting.ambientGround[k] = 1.0f;
        const auto sky = draw();
        view.lighting.ambientIntensity = 0.0f;
        ProbeVolume v;
        v.corner = world(corner);
        v.rotation = turn;
        v.strength = kUnit;
        v.grid = changed(*grid, [](ProbeTile& t) {
            t.scale = 1.0f;
            for (size_t i = 0; i < t.light.size(); ++i) t.light[i] = render::toHalf(i % ProbeGrid::kLightValues < 256 && i % 4 < 3 ? 1.0f : 0.0f);
        });
        view.lighting.probes = {v};
        const auto white = draw();
        double ofSky = 0.0, ofProbes = 0.0;
        v.grid = grid;
        view.lighting.probes = {v};
        if (c.levels) {
            const auto opened = lightprobes::openProbes(file, &error, 0);
            CHECK(opened && opened->grid->source && opened->grid->tiles.empty() && opened->tileBytes > 0);
            if (!opened) continue;
            view.lighting.probes[0].grid = opened->grid;
            view.lighting.probes[0].id = 7;
            const auto first = draw();
            // real frames: tiles come in the background, then show over some frames
            const auto target = renderer.createTarget();
            renderer.setTarget(target);
            renderer.ensureTarget(W, H);
            int frames = 0, still = 0;
            for (; frames < 2000 && still < 40; ++frames) {
                app.pollEvents({});
                app.beginUi();
                app.endFrame([&](rhi::CommandList& cmd, uint32_t frame) { renderer.render(cmd, frame, view, items); });
                still = renderer.probeTiles().waiting == 0 ? still + 1 : 0;
            }
            renderer.setTarget(0);
            renderer.destroyTarget(target);
            uint32_t there = 0;
            for (const auto& tile : levels->grid()->tiles) there += tile != nullptr;
            std::printf("  %d frames until all %u tiles were loaded\n", frames, there);
            CHECK(still == 40);
            CHECK(draw() != first);
        }
        const auto lit = draw();
        // the picture compared below is that of probes asked once for the screen; screen-space GI asks them in passes of its own
        const auto asksOnce = [&](bool ssgi) {
            render::SceneView seen = view;
            seen.environment.ssgi.enabled = ssgi ? 1 : 0;
            const auto target = renderer.createTarget();
            renderer.setTarget(target);
            renderer.ensureTarget(W, H);
            for (int f = 0; f < 3; ++f) {  // (real frames: the graph tells about the last complete one)
                app.pollEvents({});
                app.beginUi();
                app.endFrame([&](rhi::CommandList& cmd, uint32_t frame) { renderer.render(cmd, frame, seen, items); });
            }
            const auto graphs = renderer.graph().lastFrame();
            const bool asked =
                !graphs.empty() && std::ranges::any_of(graphs.back().passes, [](const auto& pass) { return pass.name == "Light Probes" && !pass.culled; });
            app.device().waitIdle();
            renderer.setTarget(0);
            renderer.destroyTarget(target);
            return asked;
        };
        CHECK(asksOnce(false) == (app.device().caps().tier == rhi::Tier::Full));
        CHECK(!asksOnce(true));
        if (c.levels) {
            // no farther than told
            view.lighting.probes[0].range = 8.0f;
            const auto close = draw();
            size_t less = 0;
            for (size_t i = 0; i < lit.size(); i += 4) less += lit[i] > close[i] + 8;
            CHECK(less > lit.size() / 40);
            view.lighting.probes[0].range = 0.0f;
        }
        if (c.yaw == 0.0f && !c.levels) {
            // Screen-space GI beside probes that hold what a game's have, the sky and what surfaces reflect of a sun that shines live: it takes
            // what the picture shows from the picture and the rest from them, so the light stays what it is with the probes alone, at rest
            // and at the end of a turn that brought the house into the picture.
            render::SceneView sunny = view;
            sunny.lighting.probes[0].grid = bounced->grid();
            sunny.lighting.sunDirection = desc.lights[0].direction * -1.0f;
            const Vec3 sun = desc.lights[0].color;
            sunny.lighting.sunColor[0] = sun.x, sunny.lighting.sunColor[1] = sun.y, sunny.lighting.sunColor[2] = sun.z;
            sunny.lighting.sunIntensity = 10000.0f;
            sunny.lighting.sunCastShadows = true;
            renderer.setShadowSettings(ShadowSettings{});
            sunny.environment.exposure.fixedEV = 13.0f;
            const auto beside = [&](bool ssgi, int frames, float turned) {
                render::SceneView moving = sunny;
                moving.environment.ssgi.enabled = ssgi ? 1 : 0;
                const auto target = renderer.createTarget();
                renderer.setTarget(target);
                renderer.ensureTarget(W, H);
                renderer.setQuality(quality);
                renderer.setRenderPath(c.path);
                for (int f = 0; f < frames; ++f) {
                    const float yaw = turned * (1.0f - static_cast<float>(f) / static_cast<float>(frames - 1));
                    moving.view = lookAt(eye, eye + Vec3{std::sin(yaw), 0, -std::cos(yaw)}, {0, 1, 0});
                    moving.cut = f == 0;
                    app.device().immediate([&](rhi::CommandList& cmd) { renderer.render(cmd, 0, moving, items); });
                }
                auto pixels = rhi::readTexture(app.device(), renderer.colorImage(), W, H);
                app.device().waitIdle();
                renderer.setTarget(0);
                renderer.destroyTarget(target);
                return pixels;
            };
            // the room with the window, seen from the front: the light on its surfaces, and what the path tracer finds there
            std::vector<Receiver> places;
            for (uint32_t y = H * 54 / 100; y < H * 88 / 100; y += H / 90)
                for (uint32_t x = W * 20 / 100; x < W * 48 / 100; x += W / 160) {
                    const float ty = std::tan(view.fovY * 0.5f);
                    const Vec3 d = normalize(Vec3{((static_cast<float>(x) + 0.5f) / static_cast<float>(W) * 2 - 1) * ty * aspect, (1 - (static_cast<float>(y) + 0.5f) / static_cast<float>(H) * 2) * ty, -1});
                    const RayHit hit = traceNearest(seen, eye, d);
                    const Vec3 p = eye + d * hit.t;
                    if (hit.t < 0.0f || p.x < 0.11f || p.x > 3.99f || p.y > 2.59f || p.z > 5.8f) continue;
                    const Vec3 n = p.z < 0.11f ? Vec3{0, 0, 1} : p.y < 0.06f ? Vec3{0, 1, 0} : p.x < 0.11f ? Vec3{1, 0, 0} : p.x > 3.98f ? Vec3{-1, 0, 0} : Vec3{0, -1, 0};
                    places.push_back({p + n * 0.001f, Receiver::Kind::Surface, n, y * W + x});
                }
            RaySceneDesc whole = live;
            whole.lights[0].direct = true;
            auto job = t.tracer.createJob(t.scene(whole), places, {.samples = 256, .bounces = 6, .portionMs = 100}, &error);
            job->finish();
            double truth = 0.0;
            for (const TraceResult& r : job->results()) truth += r.light.y / static_cast<double>(places.size());
            const auto light = [&](const std::vector<uint8_t>& rgba) {  // (one stop darker than the white picture)
                double sum = 0.0;
                for (const Receiver& r : places) sum += 2.0 * srgbToLinear(static_cast<float>(rgba[size_t{r.seed} * 4 + 1]) / 255.0f) / srgbToLinear(static_cast<float>(white[size_t{r.seed} * 4 + 1]) / 255.0f);
                return sum / static_cast<double>(places.size());
            };
            const auto without = beside(false, 2, 0.0f), rest = beside(true, 40, 0.0f), turned = beside(true, 24, 1.4f);
            save("sun", without);
            save("sun_ssgi", rest);
            save("sun_ssgi_turned", turned);
            std::printf("  %-18s the sunny room at %zu places: truth %.4f, probes %.4f, with screen-space GI %.4f, after a turn %.4f\n", c.name, places.size(), truth, light(without), light(rest),
                        light(turned));
            CHECK(places.size() > 500 && std::abs(light(rest) / truth - 1.0) < 0.2 && std::abs(light(turned) / truth - 1.0) < 0.2);
        }
        if (c.yaw == 0.0f && c.path == RenderPath::ClusteredForward) {
            save("probes", lit);
            view.lighting.probes[0].grid = withoutVisibility(*grid);
            const auto leaking = draw();
            save("without_visibility", leaking);

            // fog takes its light where it is: red in the room with the lamp, dark in the room beside it
            render::SceneView outside = view;
            view.lighting.probes[0].grid = bake->grid();
            view.environment.fog.enabled = view.environment.fog.volumetric = 1;
            view.environment.fog.meanFreePath = 3.0f;
            view.environment.fog.temporalBlend = 0.0f;
            view.environment.fog.maxHeight = 1000.0f;
            const auto average = [&](Vec3 from) {
                view.cameraPosition = world(from);
                view.view = lookAt(from, from + Vec3{0, 0, -1}, {0, 1, 0});
                view.environment.fog.enabled = 0;
                const auto without = draw();
                view.environment.fog.enabled = 1;
                Vec3 most;  // of several frames: each looks at other places within the fog's cells
                for (int frame = 0; frame < 6; ++frame) {
                    const auto with = draw();
                    Vec3 more;
                    for (size_t i = 0; i < with.size(); i += 4) {
                        const auto change = [&](size_t k) { return srgbToLinear(static_cast<float>(with[i + k]) / 255.0f) - srgbToLinear(static_cast<float>(without[i + k]) / 255.0f); };
                        more = more + Vec3{change(0), change(1), change(2)} * (4.0f / static_cast<float>(with.size()));
                    }
                    if (more.x > most.x) most = more;
                }
                return most;
            };
            // (the boxes are open to the front: from a little inside)
            const Vec3 inLight = average({2.0f, 3.9f, 5.7f}), inDark = average({6.0f, 1.4f, 5.7f});
            std::printf("  fog adds %.3f %.3f %.3f beside the lamp, %.4f %.4f %.4f in the dark room\n", static_cast<double>(inLight.x), static_cast<double>(inLight.y), static_cast<double>(inLight.z),
                        static_cast<double>(inDark.x), static_cast<double>(inDark.y), static_cast<double>(inDark.z));
            CHECK(std::abs(inDark.x) < 2e-3f && std::abs(inDark.y) < 2e-3f && std::abs(inLight.x) + std::abs(inLight.y) > 0.01f);
            // under a white sky the dark room does not even reflect it (without the probes everything in it does)
            view.environment.fog.enabled = 0;
            view.lighting.ambientIntensity = 10000.0f;
            const auto brightness = [&] {
                const auto rgba = draw();
                double sum = 0.0;
                for (size_t i = 0; i < rgba.size(); i += 4) sum += srgbToLinear(static_cast<float>(rgba[i + 1]) / 255.0f);
                return sum * 4 / static_cast<double>(rgba.size());
            };
            const auto probes = std::exchange(view.lighting.probes, {});
            const double open = brightness();
            view.lighting.probes = probes;
            const double closed = brightness();
            std::printf("  the dark room under a white sky: %.4f, without probes %.4f\n", closed, open);
            CHECK(open > 0.3 && closed < 0.002);
            view = outside;
        }
        // the same on the CPU
        uint32_t checked = 0, off = 0;
        double difference = 0.0;
        std::vector<Receiver> receivers;
        std::vector<uint32_t> pixelOf;
        const float ty = std::tan(view.fovY * 0.5f), tx = ty * aspect;
        const auto linear = [](uint8_t value) { return srgbToLinear(static_cast<float>(value) / 255.0f); };
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x) {
                const Vec3 d = normalize(Vec3{((static_cast<float>(x) + 0.5f) / static_cast<float>(W) * 2 - 1) * tx, (1 - (static_cast<float>(y) + 0.5f) / static_cast<float>(H) * 2) * ty, -1});
                const RayHit hit = traceNearest(seen, eye, d);
                if (hit.t < 0.0f) continue;
                const Vec3 p = eye + d * hit.t;
                const RayMesh& mesh = open.meshes[seen.instanceMesh[hit.instance]];
                // (the sides of a box: the normal is the axis along which the place is on its surface)
                Vec3 n;
                const Vec3 lo = mesh.positions[0];
                Vec3 hi = lo;
                for (const Vec3 q : mesh.positions) hi = {std::max(hi.x, q.x), std::max(hi.y, q.y), std::max(hi.z, q.z)};
                float best = 1e30f;
                const auto side = [&](float distance, Vec3 normal) {
                    if (dot(normal, d) < 0.0f && std::abs(distance) < best) best = std::abs(distance), n = normal;
                };
                side(p.x - lo.x, {-1, 0, 0});
                side(p.x - hi.x, {1, 0, 0});
                side(p.y - lo.y, {0, -1, 0});
                side(p.y - hi.y, {0, 1, 0});
                side(p.z - lo.z, {0, 0, -1});
                side(p.z - hi.z, {0, 0, 1});
                const uint32_t pixel = y * W + x;
                if (!picture.empty()) {
                    receivers.push_back({p + n * 0.001f, Receiver::Kind::Surface, n, pixel});
                    pixelOf.push_back(pixel);
                }
                const ProbeSample sample = sampleProbes({v}, world(p), rotate(turn, n), rotate(turn, eye - p) * 0.5f);
                // (a white, rough surface: 6 % of what it shows are reflections, of the light from where they point)
                const Vec3 mirrored = rotate(turn, d - n * (2.0f * dot(d, n)));
                Vec3 from = sample.light + (sample.along[0] * mirrored.x + sample.along[1] * mirrored.y + sample.along[2] * mirrored.z) * 1.5f;
                from = {std::max(from.x, 0.0f), std::max(from.y, 0.0f), std::max(from.z, 0.0f)};
                const Vec3 want = (sample.on(rotate(turn, n)) * 0.94f + from * 0.06f) * (1.0f / kUnit);
                const float rgb[3] = {want.x, want.y, want.z};
                bool different = false;
                for (uint32_t k = 0; k < 3; ++k) {
                    const float one = linear(white[size_t{pixel} * 4 + k]), expected = std::min(one * rgb[k], 1.0f);
                    const float is = static_cast<float>(lit[size_t{pixel} * 4 + k]) / 255.0f, be = linearToSrgb(expected);
                    difference += std::abs(is - be);
                    different |= std::abs(is - be) > 0.04f;
                }
                if (sample.weight > 0.99f) ofSky += linear(sky[size_t{pixel} * 4]), ofProbes += linear(white[size_t{pixel} * 4]);
                ++checked;
                off += different;
            }
        std::printf("  %-18s %u pixels, off by %.4f on average, %.2f %% by more than 0.04; light 1 is %.3f of a white sky\n", c.name, checked, difference / checked / 3,
                    100.0 * off / checked, ofProbes / ofSky);
        CHECK(std::abs(ofProbes / ofSky - 1.0) < 0.01);
        CHECK(checked > W * H / 3 && difference / checked / 3 < 0.007 && off < checked / 200);
        if (!picture.empty() && c.yaw == 0.0f && c.path == RenderPath::ClusteredForward) {
            auto job = t.tracer.createJob(scene, receivers, {.samples = 64, .bounces = 6, .portionMs = 100}, &error);
            job->finish();
            const auto truth = job->results();
            auto image = lit;
            for (size_t i = 0; i < truth.size(); ++i) {
                const float rgb[3] = {truth[i].light.x, truth[i].light.y, truth[i].light.z};
                for (uint32_t k = 0; k < 3; ++k) {
                    const size_t at2 = size_t{pixelOf[i]} * 4 + k;
                    image[at2] = static_cast<uint8_t>(std::clamp(linearToSrgb(std::min(linear(white[at2]) * rgb[k], 1.0f)), 0.0f, 1.0f) * 255.0f + 0.5f);
                }
            }
            save("path_traced", image);
        }
    }
    app.device().waitIdle();
    renderer.shutdown();
    std::error_code ec;
    std::filesystem::remove(file, ec);
}

// What probes cost on this card: 64 houses on a meadow, 1 m between probes, up to 8 m where nothing is near.
void measure(render::AppWindow& app, const Tracing& t, std::array<uint32_t, 3> size) {
    const uint32_t W = size[0], H = size[1];
    const int kFrames = static_cast<int>(size[2]), kWarmUp = std::min(kFrames, 120);
    std::printf("measuring at %u x %u, %d frames\n", W, H, kFrames);
    std::string error;
    const int kSide = kFrames < 20 ? 2 : 8;  // (few frames: only to try the program, on a software driver)
    constexpr float kApart = 20.0f;
    const float kHalf = kApart * static_cast<float>(kSide) * 0.5f;
    std::vector<Box> boxes = {{{-kHalf - 20, -1, -kHalf - 20}, {kHalf + 20, 0, kHalf + 20}, 1}};
    RaySceneDesc desc = house();
    desc.meshes.clear();
    desc.instances.clear();
    desc.lights.resize(1);  // the sun; a lamp for each house
    for (int i = 0; i < kSide * kSide; ++i) {
        const Vec3 at{-kHalf + 6 + kApart * static_cast<float>(i % kSide), 0, -kHalf + 7 + kApart * static_cast<float>(i / kSide)};
        for (size_t b = 1; b < houseBoxes().size(); ++b) boxes.push_back({houseBoxes()[b].lo + at, houseBoxes()[b].hi + at, 0});
        desc.lights.push_back({.type = RayLight::Type::Point, .position = at + Vec3{2, 4.4f, 3}, .color = {3.0f, 0.3f, 0.2f}, .range = 8, .size = 0.05f});
    }
    for (const Box& b : boxes) addBox(desc, b.lo, b.hi, b.material);
    const auto scene = t.scene(desc);
    const RayLight sun = desc.lights[0];

    using Clock = std::chrono::steady_clock;
    const auto since = [](Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); };
    ProbeBakeSettings s;
    s.center = {0, 11.86f, 0};
    s.size = {2 * kHalf + 8, 24, 2 * kHalf + 8};
    s.portionMs = 100;
    s.widest = 8.0f;
    const auto bake = [&](const char* name, bool day) -> std::filesystem::path {
        s.followDay = day;
        std::shared_ptr<RayScene> lit = scene;
        if (day) {
            RaySceneDesc without = desc;
            without.lights.erase(without.lights.begin());
            lit = t.scene(without);
            s.suns = render::spreadSuns(16);
            s.day = {desc.sky.up, desc.sky.horizon, desc.sky.down, sun.direction * -1.0f, sun.color};
        }
        const auto start = Clock::now();
        auto b = ProbeBake::create(t.tracer, t.distances, lit, s, &error);
        if (b) b->finish();
        if (!b || !b->grid()) {
            std::printf("  bake: %s\n", error.c_str());
            CHECK(false);
            return {};
        }
        std::printf("  bake %-10s %u probes, %u samples: %.1f s, %.1f MB\n", name, b->stats().probes, s.samples, since(start) / 1000, static_cast<double>(b->grid()->bytes()) / (1 << 20));
        BakedProbes kept;
        kept.grid = b->grid();
        const auto file = std::filesystem::temp_directory_path() / ("lightprobes_measure_" + std::string(name) + ".lightprobes");
        CHECK(saveProbes(kept, file, &error));
        return file;
    };
    const auto fixed = bake("fixed", false), day = bake("day", true);
    if (fixed.empty() || day.empty()) return;

    render::SceneRenderer renderer;
    if (!renderer.init(app.device(), ME_SHADER_DIR, &error)) {
        std::printf("  renderer: %s\n", error.c_str());
        CHECK(false);
        return;
    }
    renderer.ensureTarget(W, H);
    std::vector<render::DrawItem> items;
    for (const Box& b : boxes) {
        render::DrawItem item;
        const float position[3] = {(b.lo.x + b.hi.x) * 0.5f, b.lo.y, (b.lo.z + b.hi.z) * 0.5f}, scale[3] = {b.hi.x - b.lo.x, b.hi.y - b.lo.y, b.hi.z - b.lo.z};
        std::copy(position, position + 3, item.instance.position);
        std::copy(scale, scale + 3, item.instance.scale);
        item.instance.tint = render::packTint(0.7f, 0.7f, 0.7f);
        items.push_back(item);
    }
    struct Case {
        const char* name;
        const std::filesystem::path* file;  // null: no probes
        bool move = false, turnSun = false;
        float range = 0.0f;
    };
    const Case cases[] = {{"no probes", nullptr},           {"probes", &fixed},
                          {"no probes, on the way", nullptr, true}, {"probes, on the way", &fixed, true, false, 60.0f},
                          {"no probes, sun moves", nullptr, false, true}, {"day, sun stands", &day}, {"day, sun moves", &day, false, true}};
    std::printf("  %-10s %-24s %9s %9s %9s %9s %9s %6s\n", "path", "case", "GPU ms", "GPU p95", "CPU ms", "CPU p99", "CPU worst", "waits");
    for (const RenderPath path : {RenderPath::ClusteredForward, RenderPath::Deferred})
        for (int round = 0; round < 3; ++round)
            for (const Case& c : cases) {
                renderer.setRenderPath(path);
                render::SceneView view;
                view.fovY = 1.0f;
                view.farPlane = 500.0f;
                view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
                view.drawGrid = false;
                view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
                view.lighting.sunMode = LightMode::Mixed;
                std::shared_ptr<BakedProbes> opened;
                if (c.file) {
                    opened = lightprobes::openProbes(*c.file, &error, 0);  // (read tile by tile, however small)
                    CHECK(opened != nullptr);
                    if (!opened) return;
                    ProbeVolume v;
                    v.grid = opened->grid;
                    v.corner = WorldPosition(s.center + probeLayout(s.size, s.spacing).corner);
                    v.strength = 10000.0f / 3.14159265f;
                    v.range = c.range;
                    v.id = 1;
                    view.lighting.probes = {v};
                }
                std::vector<double> cpu, gpu;
                int waits = 0;
                for (int f = 0; f < kWarmUp + kFrames; ++f) {
                    const float seconds = static_cast<float>(std::max(f - kWarmUp, 0)) / 60.0f;
                    // between the houses, 20 m/s when it moves
                    const Vec3 eye{0.0f, 3.0f, kHalf - 5.0f - (c.move ? 20.0f * seconds : kHalf - 20.0f)};
                    view.cameraPosition = WorldPosition(eye);
                    view.view = lookAt(eye, eye + Vec3{0.25f, -0.05f, -1}, {0, 1, 0});
                    if (c.turnSun) view.lighting.sunDirection = normalize(Vec3{std::cos(0.5f + 0.1f * seconds), std::sin(0.5f + 0.1f * seconds), 0.3f});
                    view.cut = f == 0;
                    view.time = static_cast<float>(f) / 60.0f;
                    view.deltaTime = 1.0f / 60.0f;
                    app.pollEvents({});
                    app.beginUi();
                    double record = 0.0;
                    app.endFrame([&](rhi::CommandList& cmd, uint32_t frame) {
                        const auto start = Clock::now();
                        renderer.render(cmd, frame, view, items);
                        record = since(start);
                    });
                    if (f < kWarmUp) continue;
                    cpu.push_back(record + app.device().lastTranslateMs());
                    waits += renderer.probeTiles().waiting > 0;
                    double sum = 0.0;
                    bool timed = false;
                    for (const auto& pass : renderer.graph().passInfo())
                        if (!pass.culled && pass.gpuMs >= 0) sum += static_cast<double>(pass.gpuMs), timed = true;
                    if (timed) gpu.push_back(sum);
                }
                const auto at = [](std::vector<double>& v, double share) {
                    if (v.empty()) return -1.0;
                    std::sort(v.begin(), v.end());
                    return v[std::min(static_cast<size_t>(share * static_cast<double>(v.size())), v.size() - 1)];
                };
                std::printf("  %-10s %-24s %9.3f %9.3f %9.3f %9.3f %9.3f %6d\n", path == RenderPath::Deferred ? "deferred" : "forward", c.name, at(gpu, 0.5), at(gpu, 0.95), at(cpu, 0.5), at(cpu, 0.99),
                            at(cpu, 1.0), waits);
            }
    app.device().waitIdle();
    renderer.shutdown();
    std::error_code ec;
    std::filesystem::remove(fixed, ec);
    std::filesystem::remove(day, ec);
}

// While the day passes every tile wants new light in every frame, and only some are lit at once: they take turns. One that had to wait until
// the sun stood still would shine as at noon in the middle of the night.
void testPassingDay(render::AppWindow& app) {
    std::printf("a day that passes, over many tiles\n");
    std::string error;
    render::SceneRenderer renderer;
    if (!renderer.init(app.device(), ME_SHADER_DIR, &error)) {
        std::printf("  renderer: %s\n", error.c_str());
        CHECK(false);
        return;
    }
    constexpr uint32_t W = 160, H = 160;
    constexpr float kSide = 192.0f;
    const ProbeLayout l = probeLayout({kSide, 3, kSide}, 1.0f);
    auto grid = changed(*packProbes(l, 1.0f, openProbes(l)), [](ProbeTile& t) {  // under the open sky, nothing else
        t.lamps.assign(t.light.size(), 0);
        t.responseScale.assign(t.bricks.size() * 3, 1.0f);
        t.response.assign(t.bricks.size() * 3 * ProbeTile::kResponseBytes, 0);
        for (size_t i = 0; i < t.response.size(); i += 7) {
            render::packShare({0.33f, 0.33f, 0.33f}, &t.response[i]);
            t.response[i + 4] = t.response[i + 5] = t.response[i + 6] = 128;
        }
    });
    CHECK(sound(*grid) && grid->tileCount() >= 49);
    render::SceneView view;
    view.cameraPosition = Vec3{0, 150, 0};
    view.view = lookAt({0, 150, 0}, {0, 0, 0}, {0, 0, -1});
    view.fovY = 1.05f;
    view.farPlane = 300.0f;
    view.projection = perspective(view.fovY, 1.0f, view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 0.0f;
    for (int k = 0; k < 3; ++k) view.lighting.ambientSky[k] = view.lighting.ambientEquator[k] = view.lighting.ambientGround[k] = 1.0f;
    view.environment.exposure.mode = 0;
    view.environment.exposure.fixedEV = 7.0f;
    view.environment.bloom.intensity = 0.0f;
    ProbeVolume v;
    v.corner = WorldPosition(l.corner + Vec3{0, 1.5f, 0});
    v.grid = grid;
    v.id = 9;
    view.lighting.probes = {v};
    std::vector<render::DrawItem> items(1);
    const float scale[3] = {kSide, 1, kSide};
    items[0].instance.position[1] = -0.5f;
    std::copy(scale, scale + 3, items[0].instance.scale);
    items[0].instance.tint = render::packTint(0.7f, 0.7f, 0.7f);
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    const auto target = renderer.createTarget();
    renderer.setTarget(target);
    renderer.ensureTarget(W, H);
    renderer.setQuality(quality);
    const int turns = static_cast<int>(grid->tileCount());
    for (int f = 0; f < 10 + turns; ++f) {  // noon, then an evening that still changes a little in every frame
        view.lighting.ambientIntensity = f < 10 ? 100000.0f : f % 2 ? 100.0f : 104.0f;
        view.cut = f == 0;
        app.pollEvents({});
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frame) { renderer.render(cmd, frame, view, items); });
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto pixels = rhi::readTexture(app.device(), renderer.colorImage(), W, H);
    int least = 255, most = 0;
    for (uint32_t y = H / 16; y < H - H / 16; ++y)
        for (uint32_t x = W / 16; x < W - W / 16; ++x) {
            const int green = pixels[(size_t{y} * W + x) * 4 + 1];
            least = std::min(least, green), most = std::max(most, green);
        }
    std::printf("  %u tiles, %d frames after noon: the ground is %d to %d of 255 bright\n", grid->tileCount(), turns, least, most);
    CHECK(least > 20 && most - least < 12 && most < 230);
    app.device().waitIdle();
    renderer.setTarget(0);
    renderer.destroyTarget(target);
    renderer.shutdown();
}

#ifdef ME_TEST_GRAPHS  // not in Web builds
#include "compile_graph.inl"

// The curtain with the threads of a normal map (here in its vertices): they must not decide whose light it takes, the yard's or the
// corridor's. Dot by dot of both looks like torn foil.
void testWoven(render::AppWindow& app, const Tracing& t, const std::string& picture) {
    std::printf("a woven curtain, drawn\n");
    const Corridor made = corridor(t);
    if (!made.probes.grid) return;
    std::string error;
    render::SceneRenderer renderer;
    if (!renderer.init(app.device(), ME_SHADER_DIR, &error)) {
        std::printf("  renderer: %s\n", error.c_str());
        CHECK(false);
        return;
    }
    constexpr uint32_t W = 480, H = 480;
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    const auto cloth = [](float bend) {  // threads of 1 cm, each looking another way
        MeshData m;
        uint32_t random = 1;
        const auto next = [&] { return static_cast<float>((random = random * 1664525u + 1013904223u) >> 16) / 65535.0f * 2.0f - 1.0f; };
        for (uint32_t i = 0; i < 340; ++i)
            for (uint32_t k = 0; k < 280; ++k) {
                const float x = 0.8f + static_cast<float>(i) * 0.01f, y = static_cast<float>(k) * 0.01f;
                const Vec3 a = fold(x), b = fold(x + 0.01f), along = b - a;
                Vec3 n = normalize(Vec3{-along.z, 0, along.x});
                const float u = next(), v = next();
                n = normalize(n + (normalize(along) * u + Vec3{0, v, 0}) * bend);
                const uint32_t first = static_cast<uint32_t>(m.vertices.size());
                for (const Vec3 at : {a + Vec3{0, y, 0}, b + Vec3{0, y, 0}, a + Vec3{0, y + 0.01f, 0}, b + Vec3{0, y + 0.01f, 0}}) {
                    MeshVertex vertex{};
                    vertex.color = 0xFFFFFFFFu;
                    vertex.position[0] = at.x, vertex.position[1] = at.y, vertex.position[2] = at.z;
                    vertex.normal[0] = n.x, vertex.normal[1] = n.y, vertex.normal[2] = n.z;
                    m.vertices.push_back(vertex);
                }
                for (const uint32_t q : {0u, 1u, 2u, 2u, 1u, 3u}) m.indices.push_back(first + q);
            }
        m.boundsMin = {0.8f, 0, 0};
        m.boundsMax = {4.2f, 2.8f, 0.3f};
        return m;
    };
    // light shines through the cloth, as in the photorealistic demo: most of what the shaded side shows comes from the yard behind it
    me::shadergraph::Graph graph;
    CHECK(me::shadergraph::fromJson(me::editor::surfaceGraph(SurfaceType::Leaves), graph, &error));
    const render::ShaderHandle shader = renderer.createShader(compileGraph(app.device().caps(), graph, "woven_curtain"), &error);
    CHECK(shader != 0);
    MaterialFile values;
    values.values = {{"_BaseColor", {0.6f, 0.6f, 0.6f, 1}}, {"_Smoothness", {0, 0, 0, 0}}, {"_Translucency", {0.35f, 0, 0, 0}}, {"_Cutoff", {0, 0, 0, 0}}};
    const render::MaterialHandle fabric = renderer.createMaterial(shader, values);
    CHECK(fabric != 0);
    const render::MeshHandle smooth = renderer.addMesh(cloth(0.0f)), woven = renderer.addMesh(cloth(0.5f));
    for (const RenderPath path : {RenderPath::ClusteredForward, RenderPath::Deferred}) {
        const char* name = path == RenderPath::Deferred ? "deferred" : "forward";
        render::SceneView view;
        const Vec3 eye{2.5f, 1.5f, 2.3f};
        view.cameraPosition = WorldPosition(eye);
        view.view = lookAt(eye, eye + Vec3{0, 0, -1}, {0, 1, 0});
        view.fovY = 0.9f;
        view.projection = perspective(view.fovY, 1.0f, view.nearPlane, view.farPlane);
        view.drawGrid = false;
        view.lighting.sunIntensity = 0.0f;
        view.lighting.ambientIntensity = 0.0f;
        view.lighting.probes = {made.probes};
        view.lighting.probes[0].grid = changed(*made.probes.grid, [](ProbeTile& tile) {  // (its light as it is: the renderer has no day here)
            tile.lamps.clear();
            tile.response.clear();
            tile.responseScale.clear();
        });
        view.lighting.probes[0].strength = 10000.0f / 3.14159265f;
        view.environment.exposure.mode = 0;
        view.environment.exposure.fixedEV = 8.5f;
        view.environment.bloom.intensity = 0.0f;
        const auto draw = [&](render::MeshHandle mesh) {
            render::DrawItem item;
            item.mesh = mesh;
            item.instance.scale[0] = item.instance.scale[1] = item.instance.scale[2] = 1.0f;
            item.material = fabric;
            item.instance.tint = 0xFFFFFFFFu;
            const std::vector<render::DrawItem> items = {item};
            const auto target = renderer.createTarget();
            renderer.setTarget(target);
            renderer.ensureTarget(W, H);
            renderer.setQuality(quality);
            renderer.setRenderPath(path);
            for (int f = 0; f < 2; ++f) {
                view.cut = f == 0;
                app.device().immediate([&](rhi::CommandList& cmd) { renderer.render(cmd, 0, view, items); });
            }
            auto pixels = rhi::readTexture(app.device(), renderer.colorImage(), W, H);
            app.device().waitIdle();
            renderer.setTarget(0);
            renderer.destroyTarget(target);
            return pixels;
        };
        const auto flat = draw(smooth), threads = draw(woven);
        if (!picture.empty())
            for (const auto* rgba : {&flat, &threads}) {
                std::ofstream out(picture + "_" + name + (rgba == &flat ? "_smooth" : "_woven") + ".ppm", std::ios::binary);
                out << "P6\n" << W << " " << H << "\n255\n";
                for (size_t i = 0; i + 3 < rgba->size(); i += 4) out.write(reinterpret_cast<const char*>(&(*rgba)[i]), 3);
            }
        std::vector<float> change, light;
        for (uint32_t y = H / 8; y < H * 7 / 8; ++y)
            for (uint32_t x = W / 8; x < W * 7 / 8; ++x) {
                const auto of = [&](const std::vector<uint8_t>& rgba) { return srgbToLinear(static_cast<float>(rgba[(size_t{y} * W + x) * 4 + 1]) / 255.0f); };
                light.push_back(of(flat));
                change.push_back(std::log2((of(threads) + 1e-3f) / (of(flat) + 1e-3f)));
            }
        std::sort(change.begin(), change.end());
        std::sort(light.begin(), light.end());
        const auto share = [&](const std::vector<float>& v, double at) { return static_cast<double>(v[static_cast<size_t>(at * static_cast<double>(v.size() - 1))]); };
        std::printf("  %-10s light %.3f %.3f %.3f; threads change it by %.2f %.2f %.2f %.2f %.2f stops (0.5, 5, 50, 95, 99.5 %%)\n", name, share(light, 0.05), share(light, 0.5), share(light, 0.95), share(change, 0.005),
                    share(change, 0.05), share(change, 0.5), share(change, 0.95), share(change, 0.995));
        // the folds themselves: neighbours along the curtain, without threads
        float step = 0.0f;
        for (uint32_t y = H / 8; y < H * 7 / 8; y += 8)
            for (uint32_t x = W / 8; x < W * 7 / 8; ++x) {
                const auto of = [&](uint32_t at) { return srgbToLinear(static_cast<float>(flat[(size_t{y} * W + at) * 4 + 1]) / 255.0f) + 1e-3f; };
                step = std::max(step, std::abs(std::log2(of(x + 2) / of(x))));
            }
        std::printf("  %-10s largest step from fold to fold %.2f stops in 2 pixels\n", name, static_cast<double>(step));
        CHECK(share(light, 0.5) > 0.1 && share(light, 0.95) < 0.9);
        CHECK(share(change, 0.005) > -1.0 && share(change, 0.995) < 1.0 && step < 0.3f);

    }
    renderer.shutdown();
}
#endif

int testGpu(render::ContextSettings context, const std::string& picture, const std::string& only, bool must, std::array<uint32_t, 3> measured) {
    std::printf("gpu\n");
    setLogSink(sink);
    render::AppWindowSettings ws;
    ws.title = "lightprobes_tests";
    ws.width = 320;
    ws.height = 200;
    ws.context = context;
    ws.context.vsync = false;
    ws.shaderDirectory = ME_SHADER_DIR;
    ws.errorDialogs = false;
    render::AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("  no GPU test: %s\n", error.c_str());
        return must ? 1 : 0;
    }
    render::deferred::registerDeferredLighting();
    g_apiErrors = 0;
    {
        auto tracer = PathTracer::create(app.device(), ws.shaderDirectory, PathTracer::Choice::Auto, &error);
        auto distances = tracer ? DistanceTracer::create(app.device(), ws.shaderDirectory, tracer->method(), &error) : nullptr;
        if (!distances) std::printf("  %s\n", error.c_str());
        CHECK(distances != nullptr);
        if (distances && measured[0]) measure(app, {app.device(), *tracer, *distances}, measured);
        else if (distances) {
            const auto wanted = [&](std::string_view name) { return only.empty() || only == name; };
            if (wanted("house")) testHouse({app.device(), *tracer, *distances});
            if (wanted("levels")) testLevels({app.device(), *tracer, *distances});
            if (wanted("day")) testDay({app.device(), *tracer, *distances});
            if (wanted("curtain")) testCurtain({app.device(), *tracer, *distances});
            if (wanted("points")) testPoints({app.device(), *tracer, *distances});
            if (wanted("passing")) testPassingDay(app);
            if (wanted("drawn")) testDrawn(app, {app.device(), *tracer, *distances}, picture);
#ifdef ME_TEST_GRAPHS
            if (wanted("woven")) testWoven(app, {app.device(), *tracer, *distances}, picture);
#endif
        }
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
    render::registerWebGpuBackend();
#endif
    render::ContextSettings context;
    std::string picture, only;
    bool gpu = false;
    std::array<uint32_t, 3> measured = {};
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--gpu") {
            gpu = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') picture = argv[++i];
        }
        else if (arg == "--measure") {
            gpu = true;
            measured = {1920, 1080, 400};
            if (i + 1 < argc && argv[i + 1][0] != '-' && (std::sscanf(argv[++i], "%ux%ux%u", &measured[0], &measured[1], &measured[2]) < 2 || measured[0] < 16 || measured[1] < 16 || measured[2] < 1)) {
                std::printf("--measure <width>x<height>[x<frames>]\n");
                return 2;
            }
        }
        else if (arg.starts_with("--only=")) only = arg.substr(7);  // one of the GPU tests: house, levels, day, curtain, points, passing, drawn, woven
        else if (arg == "--validation") context.validation = true;
        else if (std::string flagError; render::parseGraphicsFlag(argv[i], context, &flagError) && !flagError.empty()) std::printf("%s\n", flagError.c_str());
    }
    if (!measured[0]) {
        testGrid();
        testPillar();
        testDayNumbers();
        testFiles();
        testOldFile();
        testStreaming();
        testWorld();
    }
#ifdef __EMSCRIPTEN__
    const char* skip = "1";  // Web builds run their tests in Node.js, which has neither a window nor WebGPU
#else
    const char* skip = std::getenv("ME_TEST_SKIP_GPU");
#endif
    if (gpu || !skip || !*skip || *skip == '0')
        if (testGpu(context, picture, only, gpu, measured) != 0) return 1;
    return me::testing::report("lightprobes_tests");
}
