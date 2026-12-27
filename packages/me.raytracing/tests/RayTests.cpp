// Tests of me.raytracing.
//   raytracing_tests                        trees and scene data, then the GPU part when there is a GPU (ME_TEST_SKIP_GPU=1: not)
//   raytracing_tests --gpu <picture>        a missing GPU is a failure, and the test room is saved: <picture>_<method>.ppm
//   --tier=compat, --rhi=webgpu ...         as every program of the engine; --validation: with the API's validation
// The GPU part traces scenes whose light is known on paper, with the scene tree and, where there is some, the ray tracing
// hardware.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <numbers>
#include <random>
#include <string>
#include <string_view>

#include "me/core/Log.h"
#include "me/raytracing/DistanceTracer.h"
#include "me/raytracing/RayTracer.h"
#include "me/render/AppWindow.h"
#ifdef ME_WEBGPU_BACKEND
#include "me/render/WebGpuBackend.h"
#endif
#include "me/testing/Check.h"

using namespace me;
using namespace me::raytracing;

namespace {

int g_apiErrors = 0;
void sink(LogLevel level, std::string_view text) {
    if (level >= LogLevel::Warn) std::printf("  log: %.*s\n", static_cast<int>(text.size()), text.data());
    if (level >= LogLevel::Error) ++g_apiErrors;
}

bool near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; }
bool near(Vec3 a, Vec3 b, float tolerance) { return near(a.x, b.x, tolerance) && near(a.y, b.y, tolerance) && near(a.z, b.z, tolerance); }

Mat4 place(Vec3 at, Vec3 scale = {1, 1, 1}) {
    Mat4 m;
    m.m[0][0] = scale.x;
    m.m[1][1] = scale.y;
    m.m[2][2] = scale.z;
    m.m[3][0] = at.x;
    m.m[3][1] = at.y;
    m.m[3][2] = at.z;
    m.m[3][3] = 1;
    return m;
}

// A rectangle from `corner` along two sides; its front is where cross(a, b) points.
void addQuad(RayMesh& m, Vec3 corner, Vec3 a, Vec3 b, uint32_t slot = 0, float uv = 1.0f) {
    const auto first = static_cast<uint32_t>(m.positions.size());
    const Vec3 n = normalize(cross(a, b));
    for (const Vec3 p : {corner, corner + a, corner + a + b, corner + b}) {
        m.positions.push_back(p);
        m.normals.push_back(n);
    }
    for (const float v : {0.0f, 0.0f, uv, 0.0f, uv, uv, 0.0f, uv}) m.uvs.push_back(v);
    for (const uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) m.indices.push_back(first + i);
    m.materialSlots.push_back(slot);
    m.materialSlots.push_back(slot);
}

// The sides of a box: seen from outside, or a room seen from inside.
RayMesh box(Vec3 lo, Vec3 hi, bool inside) {
    RayMesh m;
    const Vec3 d = hi - lo, x{d.x, 0, 0}, y{0, d.y, 0}, z{0, 0, d.z};
    const auto side = [&](Vec3 corner, Vec3 a, Vec3 b) { inside ? addQuad(m, corner, b, a) : addQuad(m, corner, a, b); };
    side(lo, z, y);      // -x
    side(lo + x, y, z);  // +x
    side(lo, x, z);      // -y
    side(lo + y, z, x);  // +y
    side(lo, y, x);      // -z
    side(lo + z, x, y);  // +z
    return m;
}

RayMesh plane(float half, float uv = 1.0f) {  // at y = 0, seen from above
    RayMesh m;
    addQuad(m, {-half, 0, -half}, {0, 0, 2 * half}, {2 * half, 0, 0}, 0, uv);
    return m;
}

// Triangles thrown about: nothing for a tree to be clever with.
RayMesh soup(std::mt19937& rng, uint32_t triangles, float extent, float size) {
    std::uniform_real_distribution<float> at(-extent, extent), off(-size, size);
    RayMesh m;
    for (uint32_t i = 0; i < triangles; ++i) {
        const Vec3 c{at(rng), at(rng), at(rng)};
        for (int k = 0; k < 3; ++k) {
            m.positions.push_back(c + Vec3{off(rng), off(rng), off(rng)});
            m.indices.push_back(i * 3 + static_cast<uint32_t>(k));
        }
    }
    return m;
}

Vec3 randomDirection(std::mt19937& rng) {
    std::normal_distribution<float> n;
    return normalize(Vec3{n(rng), n(rng), n(rng)});
}

// ================================================================================ without a GPU

// Every triangle of every instance: what the trees must agree with.
float bruteForce(const RaySceneDesc& desc, Vec3 o, Vec3 d) {
    float best = 1e30f;
    for (const RayInstance& in : desc.instances) {
        const RayMesh& m = desc.meshes[in.mesh];
        const auto world = [&](Vec3 p) {
            const auto& t = in.objectToWorld.m;
            return Vec3{t[0][0] * p.x + t[1][0] * p.y + t[2][0] * p.z + t[3][0], t[0][1] * p.x + t[1][1] * p.y + t[2][1] * p.z + t[3][1],
                        t[0][2] * p.x + t[1][2] * p.y + t[2][2] * p.z + t[3][2]};
        };
        for (size_t i = 0; i < m.indices.size(); i += 3) {
            const Vec3 a = world(m.positions[m.indices[i]]), e1 = world(m.positions[m.indices[i + 1]]) - a, e2 = world(m.positions[m.indices[i + 2]]) - a;
            const Vec3 p = cross(d, e2);
            const float det = dot(e1, p);
            if (std::abs(det) < 1e-12f) continue;
            const Vec3 s = o - a, q = cross(s, e1);
            const float u = dot(s, p) / det, v = dot(d, q) / det, t = dot(e2, q) / det;
            if (u >= 0 && v >= 0 && u + v <= 1 && t > 0) best = std::min(best, t);
        }
    }
    return best;
}

RaySceneDesc soupScene(std::mt19937& rng) {
    RaySceneDesc desc;
    desc.materials.push_back({.baseColor = {0.7f, 0.7f, 0.7f}, .twoSided = true});
    desc.meshes.push_back(soup(rng, 700, 1.0f, 0.15f));
    desc.meshes.push_back(soup(rng, 1, 0.5f, 1.0f));
    desc.meshes.push_back(box({-1, -1, -1}, {1, 1, 1}, false));
    std::uniform_real_distribution<float> at(-8, 8), scale(0.3f, 2.0f);
    for (uint32_t i = 0; i < 60; ++i) {
        const float turn = at(rng);
        Mat4 r = Mat4::identity();
        r.m[0][0] = r.m[2][2] = std::cos(turn);
        r.m[0][2] = -std::sin(turn);
        r.m[2][0] = std::sin(turn);
        const float mirror = i % 5 == 0 ? -1.0f : 1.0f;
        desc.instances.push_back({i % 3, place({at(rng), at(rng), at(rng)}, {scale(rng) * mirror, scale(rng), scale(rng)}) * r, {0}});
    }
    return desc;
}

void testTrees() {
    std::printf("trees\n");
    std::mt19937 rng(7);
    const RaySceneDesc desc = soupScene(rng);
    RaySceneData data;
    std::string error;
    CHECK(buildRayScene(desc, {}, data, &error));
    CHECK(data.instances.size() == 60 && data.triangles.size() == 700 + 1 + 12);
    std::uniform_real_distribution<float> at(-10, 10);
    uint32_t hits = 0, wrong = 0;
    for (int i = 0; i < 3000; ++i) {
        const Vec3 o{at(rng), at(rng), at(rng)}, d = randomDirection(rng);
        const float expected = bruteForce(desc, o, d);
        const RayHit hit = traceNearest(data, o, d);
        const bool met = expected < 1e29f;
        hits += met;
        if (met != (hit.t >= 0) || (met && std::abs(hit.t - expected) > 1e-3f * std::max(1.0f, expected))) ++wrong;
    }
    std::printf("  %u of 3000 rays meet something, %u differ from testing every triangle\n", hits, wrong);
    CHECK(hits > 500);
    CHECK(wrong <= 1);  // (a ray along an edge may round either way)

    // everything in one place, and a row that halves again and again: no tree gets deeper than a walk's stack
    std::vector<Bounds> same(5000), row(4000);
    for (Bounds& b : same) b.add(Vec3{1, 2, 3});
    for (size_t i = 0; i < row.size(); ++i) row[i].add(Vec3{std::pow(0.97f, static_cast<float>(i)), 0, 0});
    for (const auto* items : {&same, &row}) {
        const WideBvh tree = buildWideBvh(*items, 3);
        CHECK(tree.depth > 0 && tree.depth <= kMaxDepth / 2);
        std::vector<uint32_t> order = tree.order;
        std::sort(order.begin(), order.end());
        bool all = order.size() == items->size();
        for (uint32_t i = 0; all && i < order.size(); ++i) all = order[i] == i;
        CHECK(all);
    }
    CHECK(buildWideBvh({}, 3).nodes.size() == 1);
}

void testSceneData() {
    std::printf("scene data\n");
    std::string error;
    RaySceneData data;
    CHECK(buildRayScene({}, {}, data, &error));  // nothing at all: sky only
    CHECK(data.instances.empty() && data.trees);
    CHECK(traceNearest(data, {0, 0, 0}, {0, 0, 1}).t < 0);

    const auto refused = [&](const char* what, auto&& spoil) {
        RaySceneDesc desc;
        desc.meshes.push_back(plane(1));
        desc.materials.push_back({});
        desc.instances.push_back({0, Mat4::identity(), {0}});
        spoil(desc);
        RaySceneData out;
        std::string why;
        const bool ok = buildRayScene(desc, {}, out, &why);
        std::printf("  %s: %s\n", what, why.c_str());
        CHECK(!ok && !why.empty());
    };
    refused("index", [](RaySceneDesc& d) { d.meshes[0].indices[4] = 99; });
    refused("position", [](RaySceneDesc& d) { d.meshes[0].positions[1].y = std::nanf(""); });
    refused("mesh", [](RaySceneDesc& d) { d.instances[0].mesh = 3; });
    refused("material", [](RaySceneDesc& d) { d.instances[0].materials = {5}; });
    refused("texture", [](RaySceneDesc& d) { d.materials[0].baseTexture = 2; });

    // flattened instances and empty meshes are left out, the rest stays
    RaySceneDesc desc;
    desc.meshes.push_back(plane(1));
    desc.meshes.push_back({});
    desc.instances.push_back({0, place({0, 0, 0}, {1, 1, 0}), {}});
    desc.instances.push_back({1, Mat4::identity(), {}});
    desc.instances.push_back({0, place({0, 5, 0}), {}});
    CHECK(buildRayScene(desc, {}, data, &error));
    CHECK(data.instances.size() == 1 && data.instanceSource[0] == 2);
    CHECK(near(traceNearest(data, {0.2f, 9, 0.1f}, {0, -1, 0}).t, 4.0f, 1e-4f));
    CHECK(buildRayScene(desc, {.trees = false}, data, &error));
    CHECK(data.nodes.empty() && !data.trees);
}

// The table glowing triangles are picked from: each as often as the light it gives off.
void testEmitters() {
    std::printf("glowing triangles\n");
    RaySceneDesc desc;
    desc.meshes.push_back({});
    addQuad(desc.meshes[0], {0, 0, 0}, {1, 0, 0}, {0, 1, 0}, 0);
    addQuad(desc.meshes[0], {0, 0, 1}, {3, 0, 0}, {0, 1, 0}, 1);
    addQuad(desc.meshes[0], {0, 0, 2}, {5, 0, 0}, {0, 1, 0}, 2);  // does not glow
    desc.textures.push_back({2, 1, {255, 255, 255, 255, 0, 0, 0, 255}});
    desc.materials = {{.emission = {1, 1, 1}}, {.emission = {4, 4, 4}, .emissionTexture = 0}, {}};
    desc.instances = {{0, Mat4::identity(), {0, 1, 2}}, {0, place({9, 0, 0}, {2, 1, 1}), {1, 0, 2}}};
    RaySceneData data;
    CHECK(buildRayScene(desc, {.textureSize = 2}, data));
    CHECK(data.emitters.size() == 8);
    // 1 + 3 * 2 and 2 * 2 + 6: brightness times area, 17 in all
    std::vector<double> share(data.emitters.size(), 0.0);
    for (size_t i = 0; i < share.size(); ++i) {
        share[i] += data.emitters[i].keep / 8.0;
        share[data.emitters[i].other] += (1.0 - data.emitters[i].keep) / 8.0;
    }
    double sum = 0;
    for (size_t i = 0; i < share.size(); ++i) {
        const GpuEmitter& e = data.emitters[i];
        const GpuInstance& in = data.instances[e.instance];
        const uint32_t slot = data.triangles[e.triangle].slot;
        const double area = (slot == 0 ? 0.5 : 1.5) * in.objectToWorld[0];
        CHECK(near(static_cast<float>(share[i]), static_cast<float>(area * data.materials[in.firstMaterial + slot].glowDensity), 1e-5f));
        sum += share[i];
    }
    CHECK(near(static_cast<float>(sum), 1.0f, 1e-5f));
    CHECK(near(data.materials[data.instances[0].firstMaterial].glowDensity * 17, data.instances[0].objectToWorld[0] > 1.5f ? 2.0f : 1.0f, 1e-3f));
    desc.materials = {{}, {}, {}};
    CHECK(buildRayScene(desc, {}, data) && data.emitters.empty());
}

// ================================================================================ with a GPU

struct Tracing {
    rhi::Device& device;
    PathTracer& tracer;

    std::vector<TraceResult> run(const RaySceneDesc& desc, const std::vector<Receiver>& receivers, const TraceSettings& settings,
                                 TraceJob::Stats* stats = nullptr, uint32_t textureSize = 64) const {
        std::string error;
        RaySceneData data;
        if (!buildRayScene(desc, {.trees = tracer.needsTrees(), .textureSize = textureSize}, data, &error)) std::printf("  scene: %s\n", error.c_str());
        auto scene = tracer.createScene(std::move(data), &error);
        if (!scene) std::printf("  scene on the GPU: %s\n", error.c_str());
        auto job = tracer.createJob(scene, receivers, settings, &error);
        CHECK(job != nullptr);
        if (!job) {
            std::printf("  job: %s\n", error.c_str());
            return std::vector<TraceResult>(receivers.size());
        }
        job->finish();
        CHECK(job->done() && job->progress() == 1.0f);
        if (stats) *stats = job->stats();
        std::vector<TraceResult> results = job->results();
        CHECK(results.size() == receivers.size());
        results.resize(receivers.size());
        for (const TraceResult& r : results) CHECK(r.samples == static_cast<float>(settings.samples));
        return results;
    }
};

void show(const char* what, const TraceResult& r, float expected) {
    std::printf("  %-34s %.4f %.4f %.4f, on paper %.4f (noise %.4f, sky %.2f, back %.2f)\n", what, r.light.x, r.light.y, r.light.z, expected, r.noise,
                r.sky, r.back);
}

void testKnownLight(const Tracing& t) {
    // A closed room whose walls glow with 1 and reflect half: after n surfaces 1 + 1/2 + 1/4 ... of light everywhere.
    // A mirrored room is still seen from inside.
    for (const float mirror : {1.0f, -1.0f}) {
        RaySceneDesc desc;
        desc.meshes.push_back(box({-2, 0, -3}, {2, 3, 3}, true));
        desc.materials.push_back({.baseColor = {0.5f, 0.5f, 0.5f}, .emission = {1, 1, 1}});
        desc.instances.push_back({0, place({100, 0, 0}, {mirror, 1, 1}), {0}});
        desc.sky = {{50, 50, 50}, {50, 50, 50}, {50, 50, 50}};  // must not get in
        const std::vector<Receiver> receivers = {{{100.5f, 0, 0.3f}, Receiver::Kind::Surface, {0, 1, 0}, 1},
                                                 {{101.99f, 2.99f, 2.99f}, Receiver::Kind::Probe, {}, 2},
                                                 {{100, 1, 0}, Receiver::Kind::Ray, normalize(Vec3{1, 0.2f, 0.3f}), 3},
                                                 {{102.05f, 1, 0}, Receiver::Kind::Probe, {}, 4}};
        const auto r = t.run(desc, receivers, {.samples = 2048, .bounces = 24});
        show(mirror > 0 ? "closed glowing room, floor" : "the same, mirrored", r[0], 2.0f);
        for (int i = 0; i < 3; ++i) {
            CHECK(near(r[i].light, {2, 2, 2}, 0.05f));
            CHECK(r[i].sky == 0.0f && r[i].back == 0.0f);
        }
        CHECK(near(r[1].along[0], {0, 0, 0}, 0.05f));  // from everywhere alike
        CHECK(r[3].back > 0.4f && r[3].back < 0.6f);  // just outside a wall: that half of what it sees is backs
        const auto one = t.run(desc, {receivers[0]}, {.samples = 64, .bounces = 1, .glowCandidates = 0});
        CHECK(near(one[0].light.x, 1.0f, 1e-3f));  // the glow alone
        CHECK(near(t.run(desc, {receivers[0]}, {.samples = 1024, .bounces = 1})[0].light.x, 1.0f, 0.03f));
    }

    // The sky: brighter upwards. Over the half sphere of a floor the height is 2/3 on average, weighted with the cosine.
    {
        RaySceneDesc desc;
        desc.sky = {{1, 2, 4}, {0.5f, 0.5f, 0.5f}, {0, 0, 0}};
        const auto r = t.run(desc, {{{0, 0, 0}, Receiver::Kind::Surface, {0, 1, 0}, 1}, {{0, 0, 0}, Receiver::Kind::Probe, {}, 2}}, {.samples = 4096});
        show("open sky, floor", r[0], 0.5f + 0.5f * 2 / 3);
        CHECK(near(r[0].light, {0.5f + 0.5f * 2 / 3, 0.5f + 1.5f * 2 / 3, 0.5f + 3.5f * 2 / 3}, 0.01f));
        CHECK(r[0].sky == 1.0f);
        // half the sphere: horizon to up averages 0.75 in red, horizon to down 0.25
        CHECK(near(r[1].light.x, 0.5f, 0.01f));
        CHECK(r[1].along[1].x > 0.1f && near(r[1].along[0], {0, 0, 0}, 0.05f));
    }

    // Lamps: the falloff the renderer gives them, a shadow, and a light the game adds itself (direct = false).
    {
        RaySceneDesc desc;
        desc.meshes.push_back(box({-0.5f, 0, -0.5f}, {0.5f, 0.2f, 0.5f}, false));
        desc.materials.push_back({.baseColor = {0, 0, 0}});
        desc.instances.push_back({0, place({5, 1, 0}), {0}});
        desc.lights.push_back({.type = RayLight::Type::Point, .position = {0, 2, 0}, .color = {3, 3, 3}, .range = 8});
        const std::vector<Receiver> receivers = {{{0, 0, 0}, Receiver::Kind::Surface, {0, 1, 0}, 1}, {{0, 0, 0}, Receiver::Kind::Probe, {}, 2}};
        auto r = t.run(desc, receivers, {.samples = 16});
        const float window = 1 - (4.0f / 64) * (4.0f / 64), expected = 3 * window * window / 4;
        show("point light, floor", r[0], expected);
        CHECK(near(r[0].light.x, expected, 1e-3f));
        CHECK(near(r[1].light.x, expected / 4, 1e-3f) && near(r[1].along[1].x, expected / 4, 1e-3f));
        desc.instances[0].objectToWorld = place({0, 1, 0});
        r = t.run(desc, receivers, {.samples = 16});
        CHECK(r[0].light.x == 0.0f);
        // one that casts no shadow lets the lamp through, but is still there
        desc.instances[0].castsShadows = false;
        r = t.run(desc, {receivers[0], receivers[1], {{0, 0.5f, 0}, Receiver::Kind::Ray, {0, 1, 0}, 3}}, {.samples = 16});
        show("the same behind a box without shadow", r[0], expected);
        CHECK(near(r[0].light.x, expected, 1e-3f) && near(r[1].light.x, expected / 4, 1e-3f));
        CHECK(r[0].sky < 1.0f && r[2].sky == 0.0f);
        desc.instances[0].castsShadows = true;
        desc.instances[0].objectToWorld = place({5, 1, 0});
        desc.lights[0].direct = false;
        r = t.run(desc, receivers, {.samples = 16});
        CHECK(r[0].light.x == 0.0f && r[1].light.x == 0.0f);

        // many lights, a few of them looked at per sample: all of their light on average
        desc.lights.clear();
        for (int i = 0; i < 300; ++i)
            desc.lights.push_back({.type = RayLight::Type::Directional, .direction = {0, -1, 0}, .color = Vec3{0.02f, 0.01f, 0} * (i % 3 == 0 ? 2.0f : 0.5f)});
        r = t.run(desc, receivers, {.samples = 4096, .lightCandidates = 8});
        show("300 lights, 8 candidates", r[0], 6.0f);
        CHECK(near(r[0].light, {6, 3, 0}, 0.12f));
    }

    // Visibility alone: a lamp behind a box, one half behind it, one in the open; a channel without a light is all visible.
    {
        RaySceneDesc desc;
        desc.meshes.push_back(box({-0.5f, 0, -0.5f}, {0.5f, 0.2f, 0.5f}, false));
        desc.materials.push_back({.baseColor = {0, 0, 0}});
        desc.instances.push_back({0, place({0, 1, 0}), {0}});    // over the receiver
        desc.instances.push_back({0, place({20.5f, 1, 0}), {0}});  // its edge over the other one
        desc.lights.push_back({.type = RayLight::Type::Point, .position = {0, 2, 0}, .color = {3, 3, 3}, .range = 8, .channel = 0});
        desc.lights.push_back({.type = RayLight::Type::Directional, .direction = {0, -1, 0}, .color = {1, 1, 1}, .size = 0.02f, .channel = 2});
        desc.lights.push_back({.type = RayLight::Type::Point, .position = {3, 1, 0}, .color = {3, 3, 3}, .range = 8, .direct = false, .channel = 3});
        const std::vector<Receiver> receivers = {{{0, 0, 0}, Receiver::Kind::Surface, {0, 1, 0}, 1}, {{20, 0, 0}, Receiver::Kind::Surface, {0, 1, 0}, 2}};
        std::string error;
        RaySceneData data;
        CHECK(buildRayScene(desc, {.trees = t.tracer.needsTrees()}, data, &error));
        auto job = t.tracer.createJob(t.tracer.createScene(std::move(data), &error), receivers, {.samples = 1024, .visibility = true}, &error);
        CHECK(job != nullptr);
        if (job) {
            job->finish();
            const auto v = job->visibility();
            CHECK(v.size() == 2);
            if (v.size() == 2) {
                std::printf("  visibility: %.3f %.3f %.3f %.3f, at the edge %.3f\n", v[0][0], v[0][1], v[0][2], v[0][3], v[1][2]);
                CHECK(v[0][0] == 0.0f && v[0][1] == 1.0f && v[0][2] == 0.0f && v[0][3] == 1.0f);
                CHECK(v[1][0] == 1.0f);  // out of the lamp's range
                CHECK(near(v[1][2], 0.5f, 0.05f));
            }
        }
    }

    // The sun on a white floor that reflects 0.8 of it into a black sky: a surface facing down receives 0.8.
    {
        RaySceneDesc desc;
        desc.meshes.push_back(plane(2000));
        desc.materials.push_back({.baseColor = {0.8f, 0.4f, 0.2f}});
        desc.instances.push_back({0, Mat4::identity(), {0}});
        desc.lights.push_back({.type = RayLight::Type::Directional, .direction = {0, -1, 0}, .color = {1, 1, 1}, .size = 0.005f});
        const auto r = t.run(desc, {{{0, 1, 0}, Receiver::Kind::Surface, {0, -1, 0}, 1}}, {.samples = 1024});
        show("light off a sunny floor", r[0], 0.8f);
        CHECK(near(r[0].light, {0.8f, 0.4f, 0.2f}, 0.01f));
    }

    // Black leaves under a sky of 1: cut out where the texture is empty, or stopping a share of the light.
    {
        RaySceneDesc desc;
        RayTexture holes{8, 8, {}};
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x) holes.rgba.insert(holes.rgba.end(), {0, 0, 0, static_cast<uint8_t>(x < 6 ? 255 : 0)});
        desc.textures.push_back(holes);
        desc.materials.push_back({.baseColor = {0, 0, 0}, .baseTexture = 0, .alpha = RayMaterial::Alpha::Clip});
        desc.materials.push_back({.baseColor = {0, 0, 0}, .alpha = RayMaterial::Alpha::Coverage, .opacity = 0.3f});
        desc.meshes.push_back(plane(1000, 2000));
        desc.instances.push_back({0, place({0, 2, 0}, {1, -1, 1}), {0}});
        desc.sky = {{1, 1, 1}, {1, 1, 1}, {1, 1, 1}};
        const std::vector<Receiver> floor = {{{0.13f, 0, 0.21f}, Receiver::Kind::Surface, {0, 1, 0}, 1}};
        auto r = t.run(desc, floor, {.samples = 8192});
        show("under leaves with 1/4 holes", r[0], 0.25f);
        CHECK(near(r[0].light.x, 0.25f, 0.02f));
        desc.instances[0].materials = {1};
        r = t.run(desc, floor, {.samples = 8192});
        show("under cloth that stops 0.3", r[0], 0.7f);
        CHECK(near(r[0].light.x, 0.7f, 0.02f));
    }
}

// Glowing surfaces as lights: a sign too small to be met by chance, and the same light as without picking them.
void testGlow(const Tracing& t) {
    {
        RaySceneDesc desc;
        desc.meshes.push_back({});
        addQuad(desc.meshes[0], {-0.02f, 0, -0.02f}, {0.04f, 0, 0}, {0, 0, 0.04f});  // faces down
        desc.materials.push_back({.baseColor = {0, 0, 0}, .emission = {1000, 500, 0}});
        desc.instances.push_back({0, place({0, 2, 0}), {0}});
        const std::vector<Receiver> receivers = {{{0, 0, 0}, Receiver::Kind::Surface, {0, 1, 0}, 1}, {{0, 0, 0}, Receiver::Kind::Probe, {}, 2},
                                                 {{0, 4, 0}, Receiver::Kind::Surface, {0, -1, 0}, 3}};
        const float expected = 1000 * 0.0016f / (std::numbers::pi_v<float> * 4);
        auto r = t.run(desc, receivers, {.samples = 256});
        show("glowing sign of 4 cm, floor", r[0], expected);
        CHECK(near(r[0].light, {expected, expected / 2, 0}, expected * 0.01f));
        CHECK(near(r[1].light.x, expected / 4, expected * 0.005f) && near(r[1].along[1].x, expected / 4, expected * 0.005f));
        CHECK(r[2].light.x == 0.0f);  // behind it
        desc.materials[0].twoSided = true;
        r = t.run(desc, receivers, {.samples = 256});
        CHECK(near(r[2].light.x, expected, expected * 0.01f));
        desc.instances[0].objectToWorld = place({0, 2, 0}, {-3, 1, 1});  // mirrored and three times as wide
        desc.materials[0].twoSided = false;
        r = t.run(desc, receivers, {.samples = 256});
        CHECK(near(r[0].light.x, expected * 3, expected * 0.03f) && r[2].light.x == 0.0f);
        desc.meshes.push_back(box({-0.5f, 0, -0.5f}, {0.5f, 0.2f, 0.5f}, false));
        desc.materials.push_back({.baseColor = {0, 0, 0}});
        desc.instances.push_back({1, place({0, 1, 0}), {1}});
        CHECK(t.run(desc, receivers, {.samples = 64})[0].light.x == 0.0f);  // something in between
    }
    {
        // glowing pictures, leaves and cloth, turned walls, light that bounces: both ways agree
        RaySceneDesc desc;
        desc.meshes.push_back(box({-2, 0, -2}, {2, 3, 2}, true));
        desc.meshes.push_back(box({-0.3f, -0.4f, -0.3f}, {0.3f, 0.4f, 0.3f}, false));
        RayTexture picture{8, 8, {}};
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x) picture.rgba.insert(picture.rgba.end(), {static_cast<uint8_t>(x * 36), 128, static_cast<uint8_t>(y < 4 ? 255 : 0), static_cast<uint8_t>(x < 5 ? 255 : 0)});
        desc.textures.push_back(picture);
        desc.materials.push_back({.baseColor = {0.7f, 0.6f, 0.5f}});
        desc.materials.push_back({.baseColor = {0.5f, 0.5f, 0.5f}, .emission = {4, 4, 4}, .emissionTexture = 0});
        desc.materials.push_back({.baseColor = {0.5f, 0.5f, 0.5f}, .baseTexture = 0, .emission = {2, 3, 1}, .alpha = RayMaterial::Alpha::Clip, .twoSided = true});
        desc.materials.push_back({.baseColor = {0.2f, 0.2f, 0.2f}, .emission = {1, 1, 6}, .alpha = RayMaterial::Alpha::Coverage, .opacity = 0.4f});
        desc.instances = {{0, Mat4::identity(), {0}}, {1, place({-1, 1, 0}, {1, 1.5f, -1}), {1}}, {1, place({1, 0.8f, 0.5f}), {2}}, {1, place({0.4f, 2, -1}, {1.5f, 0.5f, 1}), {3}}};
        const std::vector<Receiver> receivers = {{{0, 0, 0}, Receiver::Kind::Surface, {0, 1, 0}, 1}, {{0, 1.2f, 1}, Receiver::Kind::Probe, {}, 2},
                                                 {{1.5f, 3, -1}, Receiver::Kind::Surface, {0, -1, 0}, 3}, {{0, 1.5f, 1.5f}, Receiver::Kind::Ray, normalize(Vec3{0.1f, -1, -1}), 4}};
        const auto chance = t.run(desc, receivers, {.samples = 16384, .bounces = 5, .glowCandidates = 0});
        for (const uint32_t candidates : {1u, 4u}) {
            const auto picked = t.run(desc, receivers, {.samples = 16384, .bounces = 5, .glowCandidates = candidates});
            for (size_t i = 0; i < receivers.size(); ++i) {
                std::printf("  glowing things, %u looked at: %.4f %.4f %.4f (noise %.4f), by chance %.4f %.4f %.4f (noise %.4f)\n", candidates, picked[i].light.x,
                            picked[i].light.y, picked[i].light.z, picked[i].noise, chance[i].light.x, chance[i].light.y, chance[i].light.z, chance[i].noise);
                CHECK(near(picked[i].light, chance[i].light, 5 * (picked[i].noise + chance[i].noise) + 0.002f));
            }
        }
    }
}

// A room with a window: sun and sky outside, a red and a green wall, a lamp, a glowing sign and a plant of cut-out leaves.
RaySceneDesc testRoom() {
    RaySceneDesc d;
    d.materials = {{.baseColor = {0.75f, 0.72f, 0.68f}},
                   {.baseColor = {0.65f, 0.08f, 0.06f}},
                   {.baseColor = {0.12f, 0.45f, 0.1f}},
                   {.baseColor = {0.45f, 0.3f, 0.18f}},
                   {.baseColor = {0.1f, 0.1f, 0.1f}, .emission = {0.3f, 1.6f, 3.0f}},
                   {.baseColor = {1, 1, 1}, .baseTexture = 0, .alpha = RayMaterial::Alpha::Clip, .twoSided = true}};
    RayTexture leaf{64, 64, {}};
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            const float u = (x + 0.5f) / 32 - 1, v = (y + 0.5f) / 64;
            const bool in = std::abs(u) < 0.7f * std::sin(std::numbers::pi_v<float> * v);
            leaf.rgba.insert(leaf.rgba.end(), {60, 150, 50, static_cast<uint8_t>(in ? 255 : 0)});
        }
    d.textures.push_back(leaf);
    RayMesh room;  // 5 wide, 3 high, 6 deep; the window is in the left wall
    addQuad(room, {0, 0, 0}, {0, 0, 6}, {5, 0, 0}, 3);
    addQuad(room, {0, 3, 0}, {5, 0, 0}, {0, 0, 6}, 0);
    addQuad(room, {0, 0, 0}, {5, 0, 0}, {0, 3, 0}, 0);
    addQuad(room, {5, 0, 6}, {-5, 0, 0}, {0, 3, 0}, 0);
    addQuad(room, {5, 0, 0}, {0, 0, 6}, {0, 3, 0}, 2);
    const auto left = [&](float z0, float z1, float y0, float y1) { addQuad(room, {0, y0, z1}, {0, 0, z0 - z1}, {0, y1 - y0, 0}, 1); };
    left(0, 1.2f, 0, 3);
    left(3.2f, 6, 0, 3);
    left(1.2f, 3.2f, 0, 0.9f);
    left(1.2f, 3.2f, 2.4f, 3);
    d.meshes.push_back(room);
    d.meshes.push_back(box({-0.5f, 0, -0.5f}, {0.5f, 1, 0.5f}, false));
    d.meshes.push_back({});
    addQuad(d.meshes.back(), {0, 0, 0}, {0.35f, 0, 0}, {0, 0.9f, 0.25f});
    // the shell outside: without it the sun would come in through the backs of the walls (they stop light: it would not)
    d.instances.push_back({0, Mat4::identity(), {0, 1, 2, 3}});
    d.instances.push_back({1, place({3.6f, 0, 1.2f}, {1.1f, 1.7f, 0.9f}), {0}});
    d.instances.push_back({1, place({1.9f, 0, 2.2f}, {0.9f, 0.7f, 0.9f}), {0}});
    d.instances.push_back({1, place({3.6f, 2.05f, 0.05f}, {1.2f, 0.25f, 0.1f}), {4}});
    for (int i = 0; i < 14; ++i) {
        const float a = static_cast<float>(i) * 2.4f;
        Mat4 r = Mat4::identity();
        r.m[0][0] = r.m[2][2] = std::cos(a);
        r.m[0][2] = -std::sin(a);
        r.m[2][0] = std::sin(a);
        d.instances.push_back({2, place({1.9f, 0.7f, 2.2f}, {1, 0.7f + 0.03f * static_cast<float>(i), 1}) * r, {5}});
    }
    d.lights.push_back({.type = RayLight::Type::Directional, .direction = normalize(Vec3{0.75f, -0.6f, -0.12f}), .color = {9, 8, 6.5f}, .size = 0.005f});
    d.lights.push_back({.type = RayLight::Type::Point, .position = {4.3f, 2.5f, 3.4f}, .color = {1.6f, 1.0f, 0.5f}, .range = 8, .size = 0.06f});
    d.sky = {{0.5f, 0.9f, 1.8f}, {1.4f, 1.6f, 1.9f}, {0.2f, 0.18f, 0.15f}};
    return d;
}

std::vector<Receiver> roomPixels(uint32_t w, uint32_t h) {
    const Vec3 eye{2.7f, 1.55f, 5.8f}, f = normalize(Vec3{2.35f, 1.2f, 0} - eye), s = normalize(cross(f, {0, 1, 0})), u = cross(s, f);
    std::vector<Receiver> out;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const float px = ((static_cast<float>(x) + 0.5f) / static_cast<float>(w) * 2 - 1) * 0.72f * static_cast<float>(w) / static_cast<float>(h);
            const float py = (1 - (static_cast<float>(y) + 0.5f) / static_cast<float>(h) * 2) * 0.72f;
            out.push_back({eye, Receiver::Kind::Ray, normalize(f + s * px + u * py), y * w + x});
        }
    return out;
}

void writePicture(const std::string& path, uint32_t w, uint32_t h, const std::vector<TraceResult>& pixels) {
    std::ofstream file(path, std::ios::binary);
    file << "P6\n" << w << " " << h << "\n255\n";
    for (const TraceResult& r : pixels)
        for (const float c : {r.light.x, r.light.y, r.light.z}) {
            const float e = c * 0.9f, m = std::clamp(e * (2.51f * e + 0.03f) / (e * (2.43f * e + 0.59f) + 0.14f), 0.0f, 1.0f);  // ACES, as a film
            file.put(static_cast<char>(static_cast<uint8_t>(std::pow(m, 1 / 2.2f) * 255 + 0.5f)));
        }
}

struct RoomLight {
    std::vector<TraceResult> pixels, texels;
};

RoomLight testRoomLight(const Tracing& t, const std::string& picture) {
    const RaySceneDesc desc = testRoom();
    RoomLight out;
    TraceJob::Stats stats;
    const uint32_t w = picture.empty() ? 96 : 640, h = picture.empty() ? 54 : 360;
    out.pixels = t.run(desc, roomPixels(w, h), {.samples = picture.empty() ? 16u : 256u, .bounces = 6, .portionMs = 50}, &stats, 128);
    std::printf("  room %u x %u: %.1f million paths, %.0f ms on the GPU in %u portions, the longest %.1f ms\n", w, h,
                static_cast<double>(stats.paths) * 1e-6, stats.gpuMs, stats.portions, stats.longestMs);
    CHECK(stats.portions > 1);  // never all of it at once
    if (!picture.empty()) writePicture(picture + (t.tracer.needsTrees() ? "_tree.ppm" : "_hardware.ppm"), w, h, out.pixels);

    // what a lightmap would hold: the back wall, near the red wall and near the green one, and the ceiling
    const std::vector<Receiver> texels = {{{0.15f, 0.4f, 6}, Receiver::Kind::Surface, {0, 0, -1}, 1},
                                          {{4.85f, 0.4f, 6}, Receiver::Kind::Surface, {0, 0, -1}, 2},
                                          {{2.5f, 3, 3}, Receiver::Kind::Surface, {0, -1, 0}, 3},
                                          {{2.5f, 1.5f, 3}, Receiver::Kind::Probe, {}, 4},
                                          {{-0.2f, 0.2f, 5}, Receiver::Kind::Probe, {}, 5}};
    out.texels = t.run(desc, texels, {.samples = 4096, .bounces = 12, .portionMs = 50}, nullptr, 128);
    const auto redness = [](const TraceResult& r) { return r.light.x / std::max(r.light.y, 1e-6f); };
    for (const TraceResult& r : out.texels)
        std::printf("  in the room %.3f %.3f %.3f (noise %.4f, sky %.2f, back %.2f)\n", r.light.x, r.light.y, r.light.z, r.noise, r.sky, r.back);
    CHECK(redness(out.texels[0]) > redness(out.texels[1]) * 1.1f);  // the walls color the light
    for (const TraceResult& r : out.texels) CHECK(r.light.x > 0 && std::isfinite(r.light.x) && std::isfinite(r.noise) && r.noise < 0.2f);
    CHECK(out.texels[3].back < 0.02f && out.texels[3].sky < 0.3f);
    // more bounces, more light, never less
    const auto few = t.run(desc, {texels[2]}, {.samples = 4096, .bounces = 1, .portionMs = 50}, nullptr, 128);
    CHECK(few[0].light.y < out.texels[2].light.y);
    return out;
}

void compareMethods(const Tracing& tree, const Tracing& hardware) {
    std::printf("both ways, the same rays\n");
    std::mt19937 rng(11);
    RaySceneDesc desc = soupScene(rng);
    desc.sky = {{1, 1, 1}, {0.5f, 0.5f, 0.5f}, {0.1f, 0.1f, 0.1f}};
    std::vector<Receiver> rays;
    std::uniform_real_distribution<float> at(-10, 10);
    for (uint32_t i = 0; i < 20000; ++i) rays.push_back({{at(rng), at(rng), at(rng)}, Receiver::Kind::Ray, randomDirection(rng), i});
    const auto a = tree.run(desc, rays, {.samples = 1, .bounces = 3}), b = hardware.run(desc, rays, {.samples = 1, .bounces = 3});
    uint32_t differ = 0, seen = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        differ += !near(a[i].light, b[i].light, 0.01f);
        seen += a[i].sky < 0.5f;
    }
    std::printf("  %u of %zu rays meet something, %u paths end differently\n", seen, a.size(), differ);
    CHECK(seen > 4000);
    CHECK(differ < a.size() / 200);  // edges, and paths whose rounding took them past another one
}

// How far places see (DistanceTracer): on and between the texels a wall is where it is.
void testDistances(const Tracing& t) {
    std::printf(" how far places see\n");
    std::string error;
    auto distances = DistanceTracer::create(t.device, ME_SHADER_DIR, t.tracer.method(), &error);
    CHECK(distances != nullptr);
    if (!distances) return;
    RaySceneDesc desc;
    desc.materials.push_back({});
    desc.meshes.push_back(box({-0.8f, -6, -10}, {10, 10, 10}, true));  // a room seen from inside: a wall 0.8 m to the left, the floor 6 m below
    desc.meshes.push_back(box({1.0f, 0.5f, -0.5f}, {1.4f, 3.5f, 0.5f}, false));
    desc.instances = {{0, Mat4::identity(), {0}}, {1, Mat4::identity(), {0}}};
    RaySceneData data;
    CHECK(buildRayScene(desc, {.trees = t.tracer.needsTrees()}, data, &error));
    auto job = distances->createJob(t.tracer.createScene(std::move(data), &error), {{{0, 0, 0}, 2.0f}, {{1.2f, 2, 0}, 2.0f}}, {}, &error);
    CHECK(job && !job->update());
    if (!job) return;
    job->finish();
    const std::vector<DistanceResult> r = job->results();
    CHECK(r.size() == 2);
    if (r.size() != 2) return;
    constexpr uint32_t kLast = DistanceResult::kSide - 1;
    // The octahedron's edge between z > 0 and z < 0 runs through the middle of texel squares; there filtering cuts the corner a little.
    float onFaces = 0.0f, atEdges = 0.0f;
    uint32_t looked = 0;
    for (uint32_t y = 0; y <= kLast * 3; ++y)
        for (uint32_t x = 0; x <= kLast * 3; ++x) {
            const float u = static_cast<float>(x) / (kLast * 3), v = static_cast<float>(y) / (kLast * 3);
            const Vec3 d = octaDirection(u, v);
            if (d.x > -0.5f) continue;  // towards the wall
            const uint32_t tx = std::min(x / 3, kLast - 1), ty = std::min(y / 3, kLast - 1);
            const float fx = static_cast<float>(x) / 3 - static_cast<float>(tx), fy = static_cast<float>(y) / 3 - static_cast<float>(ty);
            const auto texel = [&](uint32_t i, uint32_t j) { return r[0].nearness[j * DistanceResult::kSide + i]; };
            const float nearness = (texel(tx, ty) * (1 - fx) + texel(tx + 1, ty) * fx) * (1 - fy) + (texel(tx, ty + 1) * (1 - fx) + texel(tx + 1, ty + 1) * fx) * fy;
            const float sum = std::abs(d.x) + std::abs(d.y) + std::abs(d.z), expected = -d.x / 0.4f / sum;  // 0.4 steps away
            const int sum12 = std::abs(static_cast<int>(tx) * 2 + 1 - static_cast<int>(kLast)) + std::abs(static_cast<int>(ty) * 2 + 1 - static_cast<int>(kLast));
            float& worst = sum12 == static_cast<int>(kLast) ? atEdges : onFaces;
            worst = std::max(worst, std::abs(nearness - expected) / expected);
            ++looked;
        }
    std::printf("  a wall 0.4 steps away: %u directions, off by %.2f %% at most, %.2f %% at the edges; the place in the block sees %.0f %% backs\n", looked, static_cast<double>(onFaces) * 100,
                static_cast<double>(atEdges) * 100, r[1].back / 655.35);
    CHECK(looked > 200 && onFaces < 0.04f && atEdges < 0.08f);
    const auto free = [&](int x, int y, int z) { return ((r[0].free >> ((x + 1) + 3 * (y + 1) + 9 * (z + 1))) & 1u) != 0; };
    CHECK(!free(-1, 0, 0) && !free(-1, 1, 1) && free(1, 0, 0) && free(0, 0, 1) && free(0, -1, 0));
    CHECK(!free(1, 1, 0) && r[0].back == 0 && r[1].back > 65000);
}

// --measure [percent]: how fast it is, for a real graphics card (the numbers of docs/design/ray-tracing.md). A valley of
// half a million triangles with 20,000 bushes, lightmap texels over the ground; nothing is checked.
void measure(rhi::Device& device, const std::string& shaders, float share) {
    using clock = std::chrono::steady_clock;
    const auto since = [](clock::time_point t) { return std::chrono::duration<double, std::milli>(clock::now() - t).count(); };
    const auto height = [](float x, float z) { return 6.0f * std::sin(x * 0.021f) * std::cos(z * 0.017f) + 0.6f * std::sin(x * 0.31f + z * 0.23f); };
    RaySceneDesc d;
    d.materials = {{.baseColor = {0.4f, 0.45f, 0.3f}}, {.baseColor = {0.2f, 0.4f, 0.15f}, .twoSided = true}};
    const int n = std::max(16, static_cast<int>(512 * std::sqrt(share)));
    const float cell = 512.0f / static_cast<float>(n);
    RayMesh ground;
    for (int z = 0; z < n; ++z)
        for (int x = 0; x < n; ++x) {
            const auto at = [&](int i, int k) {
                const float px = static_cast<float>(i) * cell - 256, pz = static_cast<float>(k) * cell - 256;
                return Vec3{px, height(px, pz), pz};
            };
            addQuad(ground, at(x, z), at(x, z + 1) - at(x, z), at(x + 1, z) - at(x, z));
        }
    d.meshes.push_back(std::move(ground));
    std::mt19937 rng(5);
    d.meshes.push_back(soup(rng, 800, 1.0f, 0.12f));
    d.instances.push_back({0, Mat4::identity(), {0}});
    std::uniform_real_distribution<float> place2(-250, 250), size(0.6f, 2.0f);
    const int bushes = static_cast<int>(20000 * share);
    for (int i = 0; i < bushes; ++i) {
        const float x = place2(rng), z = place2(rng), k = size(rng);
        d.instances.push_back({1, place({x, height(x, z) + k * 0.6f, z}, {k, k, k}), {1}});
    }
    d.lights.push_back({.type = RayLight::Type::Directional, .direction = normalize(Vec3{0.5f, -0.8f, 0.2f}), .color = {3, 2.8f, 2.5f}, .size = 0.005f});
    d.sky = {{0.4f, 0.7f, 1.2f}, {0.9f, 1.0f, 1.1f}, {0.2f, 0.2f, 0.18f}};
    const auto side = std::max(16u, static_cast<uint32_t>(1024 * std::sqrt(share)));
    std::vector<Receiver> texels;
    for (uint32_t y = 0; y < side; ++y)
        for (uint32_t x = 0; x < side; ++x) {
            const float px = (static_cast<float>(x) + 0.5f) / static_cast<float>(side) * 200 - 100, pz = (static_cast<float>(y) + 0.5f) / static_cast<float>(side) * 200 - 100;
            texels.push_back({{px, height(px, pz) + 0.05f, pz}, Receiver::Kind::Surface, {0, 1, 0}, y * side + x});
        }
    std::printf("measure: %d ground triangles, %d bushes of 800, %u x %u texels\n", n * n * 2, bushes, side, side);
    for (const PathTracer::Choice choice : {PathTracer::Choice::Hardware, PathTracer::Choice::Tree}) {
        std::string error;
        auto tracer = PathTracer::create(device, shaders, choice, &error);
        if (!tracer) {
            std::printf("  %s\n", error.c_str());
            continue;
        }
        auto t = clock::now();
        RaySceneData data;
        if (!buildRayScene(d, {.trees = tracer->needsTrees()}, data, &error)) return void(std::printf("  %s\n", error.c_str()));
        const double built = since(t);
        t = clock::now();
        auto scene = tracer->createScene(std::move(data), &error);
        const double made = since(t);
        if (!scene) return void(std::printf("  %s\n", error.c_str()));
        std::printf("%s: scene %.0f ms on the CPU, %.0f ms to make it on the GPU (this thread)\n", rayMethodName(tracer->method()), built, made);
        for (const float portion : {8.0f, 50.0f}) {
            t = clock::now();
            auto job = tracer->createJob(scene, texels, {.samples = 64, .bounces = 4, .portionMs = portion}, &error);
            if (!job) return void(std::printf("  %s\n", error.c_str()));
            job->finish();
            const TraceJob::Stats& st = job->stats();
            std::printf("  portions of %.0f ms: %.1f million paths, %.0f ms on the GPU (%.1f million paths/s), %.0f ms in all, %u portions, the longest %.1f ms\n",
                        static_cast<double>(portion), static_cast<double>(st.paths) * 1e-6, static_cast<double>(st.gpuMs),
                        static_cast<double>(st.paths) * 1e-3 / std::max(static_cast<double>(st.gpuMs), 1e-3), since(t), st.portions, static_cast<double>(st.longestMs));
        }
        device.waitIdle();
    }
}

int testGpu(render::ContextSettings context, const std::string& picture, bool must, float share) {
    std::printf("gpu\n");
    setLogSink(sink);
    render::AppWindowSettings ws;
    ws.title = "raytracing_tests";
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
        rhi::Device& device = app.device();
        std::printf("  tier %s, ray tracing hardware: %s\n", rhi::tierName(device.caps().tier), device.caps().rayQuery ? "yes" : device.caps().rayQueryReason.c_str());
        if (share > 0) {
            measure(device, ws.shaderDirectory, share);
            device.waitIdle();
            app.shutdown();
            return 0;
        }
        auto tree = PathTracer::create(device, ws.shaderDirectory, PathTracer::Choice::Tree, &error);
        if (!tree) std::printf("  %s\n", error.c_str());
        CHECK(tree != nullptr);
        std::unique_ptr<PathTracer> hardware;
        if (device.caps().rayQuery) {
            hardware = PathTracer::create(device, ws.shaderDirectory, PathTracer::Choice::Auto, &error);
            CHECK(hardware && hardware->method() == RayMethod::Hardware);
        } else {
            CHECK(!PathTracer::create(device, ws.shaderDirectory, PathTracer::Choice::Hardware, &error) && !error.empty());
        }
        std::vector<RoomLight> rooms;
        for (PathTracer* tracer : {tree.get(), hardware.get()}) {
            if (!tracer) continue;
            std::printf("%s\n", rayMethodName(tracer->method()));
            const Tracing t{device, *tracer};
            testKnownLight(t);
            testGlow(t);
            testDistances(t);
            rooms.push_back(testRoomLight(t, picture));
        }
        if (tree && hardware) {
            compareMethods({device, *tree}, {device, *hardware});
            for (size_t i = 0; i < rooms[0].texels.size(); ++i) CHECK(near(rooms[0].texels[i].light, rooms[1].texels[i].light, 0.02f));
        }
        if (tree) {
            // jobs and scenes dropped while the GPU works on them
            RaySceneData data;
            buildRayScene(testRoom(), {}, data, &error);
            for (PathTracer* tracer : {tree.get(), hardware.get()}) {
                if (!tracer) continue;
                auto scene = tracer->createScene(RaySceneData(data), &error);
                auto job = tracer->createJob(scene, roomPixels(64, 64), {.samples = 64}, &error);
                CHECK(job && !job->update());
                scene->finish();
                job->update();
                CHECK(job->results().empty());
            }
            // a scene without trees is no use to a tracer that walks them
            buildRayScene(testRoom(), {.trees = false}, data, &error);
            error.clear();
            CHECK(!tree->createScene(std::move(data), &error) && !error.empty());
            auto none = tree->createJob(tree->createScene([] { RaySceneData d; std::string e; buildRayScene({}, {}, d, &e); return d; }(), &error), {}, {}, &error);
            CHECK(none && none->update() && none->results().empty());
        }
        device.waitIdle();
    }
    CHECK(g_apiErrors == 0);
    app.shutdown();
    return 0;
}

}  // namespace

// Jobs that share a frame's time: many short ones take no more than one long one, whatever a ray costs.
void testPace() {
    RayPace pace;
    using Work = RayPace::Work;
    pace.frame(1.5f);
    CHECK(pace.portion(Work::Paths, 0.75f, 4096) == 4096);  // nothing is known: one small portion a frame
    pace.handedIn(Work::Paths, 4096);
    CHECK(pace.portion(Work::Paths, 0.75f, 4096) == 0 && pace.portion(Work::Distances, 0.75f, 32) == 0);
    pace.took(Work::Paths, 4096, 0.4096);  // 0.1 us each
    pace.frame(1.5f);
    double given = 0;
    int portions = 0;
    while (const uint64_t n = pace.portion(Work::Paths, 0.75f, 4096)) {
        CHECK(n >= 7490 && n <= 7510);
        pace.handedIn(Work::Paths, n);
        given += static_cast<double>(n) * 1e-4;
        ++portions;
    }
    CHECK(portions >= 2 && portions <= 3 && given < 2.3);
    // over many frames the share is kept, also by jobs that want more than a frame has
    given = 0;
    for (int i = 0; i < 1000; ++i) {
        pace.frame(1.5f);
        while (const uint64_t n = pace.portion(Work::Paths, 4.0f, 4096)) {
            pace.handedIn(Work::Paths, n);
            given += static_cast<double>(n) * 1e-4;
        }
    }
    CHECK(given > 1400 && given < 1600);
    // dearer work counts more than cheaper work, and a tiny portion does not make all others look dear
    pace.took(Work::Paths, 7500, 1.5);
    CHECK(std::abs(pace.cost(Work::Paths) - 1.5e-4) < 1e-6);
    pace.took(Work::Paths, 7500, 0.75);
    CHECK(pace.cost(Work::Paths) > 1.3e-4 && pace.cost(Work::Paths) < 1.4e-4);
    const double before = pace.cost(Work::Paths);
    pace.took(Work::Paths, 64, 0.05);
    CHECK(pace.cost(Work::Paths) == before);
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 1024);
#ifdef ME_WEBGPU_BACKEND
    render::registerWebGpuBackend();
#endif
    render::ContextSettings context;
    std::string picture;
    bool gpu = false;
    float share = 0;  // of the scene that is measured
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--gpu") {
            gpu = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') picture = argv[++i];
        } else if (arg == "--measure") {
            gpu = true;
            share = i + 1 < argc && argv[i + 1][0] != '-' ? std::clamp(std::strtof(argv[++i], nullptr) / 100, 0.001f, 4.0f) : 1.0f;
        } else if (arg == "--validation")
            context.validation = true;
        else if (std::string flagError; render::parseGraphicsFlag(argv[i], context, &flagError) && !flagError.empty())
            std::printf("%s\n", flagError.c_str());
    }
    if (share > 0) return testGpu(context, picture, true, share);
    testTrees();
    testSceneData();
    testEmitters();
    testPace();
#ifdef __EMSCRIPTEN__
    const char* skip = "1";  // Web builds run their tests in Node.js, which has neither a window nor WebGPU
#else
    const char* skip = std::getenv("ME_TEST_SKIP_GPU");
#endif
    if (gpu || !skip || !*skip || *skip == '0')
        if (testGpu(context, picture, gpu, share) != 0) return 1;
    return me::testing::report("raytracing_tests");
}
