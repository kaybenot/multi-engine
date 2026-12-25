// Tests of me.lightprobes.
//   lightprobes_tests                   files, packing and reading a grid, then the GPU part when there is a GPU (ME_TEST_SKIP_GPU=1: not)
//   lightprobes_tests --gpu             a missing GPU is a failure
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
#include <string>
#include <string_view>

#include "me/core/Log.h"
#include "me/lightprobes/ProbeBake.h"
#include "me/lightprobes/ProbeFile.h"
#include "me/render/AppWindow.h"
#ifdef ME_WEBGPU_BACKEND
#include "me/render/WebGpuBackend.h"
#endif
#include "me/testing/Check.h"

using namespace me;
using namespace me::lightprobes;
using namespace me::raytracing;
using render::ProbeGrid;
using render::ProbeSample;
using render::ProbeVolume;
using render::sampleProbes;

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
    CHECK(grid->valid() && grid->bricks.size() == 10 && grid->visibility.empty());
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
    CHECK(grid->scale > 1.0f && near(sampleProbes({v}, v.corner + Vec3{1.5f, 1.5f, 1.5f}, {}).light.x / 2e6f, 1.0f, 2e-3f));

    // half floats
    for (const float f : {0.0f, 1.0f, -2.5f, 6.1e-5f, 3e-6f, 65504.0f, 0.333251953125f}) CHECK(near(render::fromHalf(render::toHalf(f)), f, std::abs(f) * 1e-3f + 3e-8f));
    CHECK(render::fromHalf(render::toHalf(1e9f)) == 65504.0f);

    // probes only where some are wanted: the rest is unknown, and bricks without any are not there
    probes = openProbes(l);
    for (size_t i = 0; i < probes.size(); ++i) probes[i].wanted = i / (7 * 4) < 3;  // z = 0, 1, 2
    grid = packProbes(l, 1.0f, probes);
    v.grid = grid;
    CHECK(grid->bricks.size() == 2 && grid->visibility.size() == 2 * ProbeGrid::kVisibilityTexels);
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
    const std::string bytes = writeProbes(b);
    std::string error;
    const auto back = readProbes(bytes, &error);
    CHECK(back && back->corner.y == 2.0f && back->samples == 77 && back->grid->light == b.grid->light && back->grid->visibility == b.grid->visibility);
    CHECK(back && back->grid->bricks[0].guarded == b.grid->bricks[0].guarded && back->grid->bricks[0].guarded != 0);
    // cut short, and with every byte of its head changed: refused or read, never worse
    for (size_t n = 0; n < bytes.size(); n += n < 200 ? 1 : 997) CHECK(!readProbes(bytes.substr(0, n), &error));
    for (size_t i = 0; i < 180; ++i) {
        std::string bad = bytes;
        bad[i] = static_cast<char>(bad[i] ^ 0x7F);
        if (const auto p = readProbes(bad)) CHECK(p->grid->valid());
    }
    std::string newer = bytes;
    newer[8] = 9;
    CHECK(!readProbes(newer, &error) && error.find("newer") != std::string::npos);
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

RaySceneDesc house() {
    RaySceneDesc d;
    d.materials = {{.baseColor = {0.7f, 0.7f, 0.7f}}, {.baseColor = {0.35f, 0.4f, 0.25f}}};
    d.sky = {{0.8f, 1.0f, 1.3f}, {0.9f, 0.9f, 0.9f}, {0.3f, 0.3f, 0.3f}};
    d.lights.push_back({.type = RayLight::Type::Directional, .direction = normalize(Vec3{0.6f, -0.7f, 0.35f}), .color = {4.0f, 3.8f, 3.4f}, .size = 0.005f});
    d.lights.push_back({.type = RayLight::Type::Point, .position = {2, 4.4f, 3}, .color = {3.0f, 0.3f, 0.2f}, .range = 8, .size = 0.05f});
    addBox(d, {-30, -1, -30}, {38, 0, 36}, 1);  // the ground
    addBox(d, {0, -0.5f, 0}, {8, 0.05f, 6}, 0);
    addBox(d, {0, 2.6f, 0}, {8, 2.7f, 6}, 0);
    addBox(d, {0, 5.2f, 0}, {8, 5.3f, 6}, 0);
    addBox(d, {0, 0, 0}, {8, 5.3f, kWall}, 0);
    addBox(d, {0, 0, 6 - kWall}, {8, 5.3f, 6}, 0);
    addBox(d, {8 - kWall, 0, 0}, {8, 5.3f, 6}, 0);
    addBox(d, {4, 0, 0}, {4 + kInner, 5.3f, 6}, 0);
    // the left wall, with a window of 2 x 1.2 m downstairs
    addBox(d, {0, 2.6f, 0}, {kWall, 5.3f, 6}, 0);
    addBox(d, {0, 0, 0}, {kWall, 1.0f, 6}, 0);
    addBox(d, {0, 2.2f, 0}, {kWall, 2.7f, 6}, 0);
    addBox(d, {0, 0, 0}, {kWall, 2.7f, 2}, 0);
    addBox(d, {0, 0, 4}, {kWall, 2.7f, 6}, 0);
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
        CHECK(bake->grid() && bake->error().empty() && bake->grid()->valid());
        const ProbeBake::Stats& st = bake->stats();
        std::printf(" spacing %.1f, yaw %.1f: %u probes (%u in walls), %u bricks, %u of %u cells guarded, noise %.3f, %.1f s\n", c.spacing, c.yaw, st.probes, st.inWalls, st.bricks,
                    st.guardedCells, st.bricks * 27, st.noise, seconds);
        ProbeVolume v;
        v.grid = bake->grid();
        v.rotation = s.rotation;
        v.corner = WorldPosition(s.center + rotate(s.rotation, probeLayout(s.size, s.spacing).corner));
        // the same light read as plain probes do: only between the eight around, whatever stands there
        auto open = std::make_shared<ProbeGrid>(*bake->grid());
        for (auto& b : open->bricks) b.guarded = 0;
        ProbeVolume plain = v;
        plain.grid = open;
        for (int r = 0; r < 4; ++r) {
            const Fit f = compare(points[r], truth[r], v), p = compare(points[r], truth[r], plain);
            std::printf("  %-32s light %.4f, probes %.4f, off by %.4f (worst %.4f); without visibility %.4f, off by %.4f (worst %.4f)\n", kRooms[r].name, f.truth, f.mean, f.error,
                        f.worst, p.mean, p.error, p.worst);
            // (with a spacing of 1.5 m a room is one or two cells high: no more than a trace may get in there either)
            const bool dark = f.truth < 1e-3f;
            if (dark) CHECK(p.mean > 0.1f && f.mean < (c.spacing > 1.2f ? 0.02f : 0.01f) * p.mean + 1e-4f);
            else CHECK(f.error < p.error * 0.55f && near(f.mean, f.truth, f.truth * (c.spacing < 0.8f ? 0.08f : 0.25f)));
            const Seams line = seams(kRooms[r], v), usual = seams(kRooms[r], plain);
            std::printf("    largest step on 1 mm: %.4f of %.3f (without visibility %.4f)\n", line.step, line.light, usual.step);
        }
    }
}

int testGpu(render::ContextSettings context, bool must) {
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
    g_apiErrors = 0;
    {
        auto tracer = PathTracer::create(app.device(), ws.shaderDirectory, PathTracer::Choice::Auto, &error);
        auto distances = tracer ? DistanceTracer::create(app.device(), ws.shaderDirectory, tracer->method(), &error) : nullptr;
        if (!distances) std::printf("  %s\n", error.c_str());
        CHECK(distances != nullptr);
        if (distances) testHouse({app.device(), *tracer, *distances});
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
    bool gpu = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--gpu") gpu = true;
        else if (arg == "--validation") context.validation = true;
        else if (std::string flagError; render::parseGraphicsFlag(argv[i], context, &flagError) && !flagError.empty()) std::printf("%s\n", flagError.c_str());
    }
    testGrid();
    testFiles();
    const char* skip = std::getenv("ME_TEST_SKIP_GPU");
    if (gpu || !skip || !*skip || *skip == '0')
        if (testGpu(context, gpu) != 0) return 1;
    return me::testing::report("lightprobes_tests");
}
