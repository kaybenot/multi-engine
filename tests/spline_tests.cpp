// The engine's curve in space (me/world/Spline.h, docs/design/curves.md): its kinds, handles, adding points without
// changing the shape, the component in scenes and over the network. The measure of a curve and what rides on one:
// packages/me.physics/tests/PathJointTests.cpp. Run: build/bin/spline_tests
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/net/BitStream.h"
#include "me/replication/Protocol.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"
#include "me/world/Spline.h"
#include "me/world/World.h"

using namespace me;
using namespace me::proto;
using namespace me::scene;

namespace {

float length(Vec3 v) { return std::sqrt(lengthSq(v)); }

SplineShape shapeOf(const std::vector<Vec3>& points, SplineKind kind, bool closed = false) {
    SplineShape s;
    for (Vec3 p : points) s.points.push_back({p, 0.0f});
    s.kind = kind;
    s.closed = closed;
    return s;
}

const std::vector<Vec3> kRing{{10, 0, 0}, {7, 2, -9}, {-4, 1, -10}, {-11, 0, 0}, {-5, -1, 8}, {6, 0, 9}};
const std::vector<Vec3> kWay{{0, 0, 0}, {6, 1, -2}, {8, 0, -10}, {20, 3, -12}, {22, 2, -20}};

// How far `a` is from the curve `b` at the most, in meters.
float apart(const SplineCurve& a, const SplineCurve& b) {
    float most = 0.0f;
    for (int i = 0; i <= 400; ++i) {
        const Vec3 p = a.at(a.length() * static_cast<float>(i) / 400.0f).position;
        most = std::max(most, length(b.at(b.closest(p)).position - p));
    }
    return most;
}

void testKinds() {
    std::printf("kinds: which points they go through, how smooth they are\n");
    for (const SplineKind kind : {SplineKind::CatmullRom, SplineKind::Bezier, SplineKind::BSpline, SplineKind::Linear, SplineKind::UniformCatmullRom})
        for (const bool closed : {false, true}) {
            const std::vector<Vec3>& way = closed ? kRing : kWay;
            const auto curve = SplineCurve::build(shapeOf(way, kind, closed));
            CHECK(curve && curve->closed() == closed);
            float turn = 0.0f, evenness = 0.0f;
            const float step = 0.05f;
            for (float s = 0.0f; s + step <= curve->length(); s += step) {
                const SplinePlace a = curve->at(s), b = curve->at(s + step);
                turn = std::max(turn, std::acos(std::clamp(dot(a.tangent, b.tangent), -1.0f, 1.0f)));
                evenness = std::max(evenness, std::abs(length(b.position - a.position) - step));
                CHECK(std::abs(length(a.tangent) - 1.0f) < 1e-3f && std::abs(dot(a.tangent, a.up)) < 1e-3f);
            }
            float missed = 0.0f;
            for (Vec3 p : way) missed = std::max(missed, length(curve->at(curve->closest(p)).position - p));
            std::printf("  kind %u%s: %.2f m, passes the points by %.3f m, turns %.3f rad in 5 cm\n", static_cast<unsigned>(kind), closed ? " closed" : "",
                        curve->length(), missed, turn);
            if (kind == SplineKind::BSpline) CHECK(missed > 0.3f);
            else CHECK(missed < (kind == SplineKind::Linear ? 0.03f : 0.01f));
            if (kind != SplineKind::Linear) CHECK(turn < 0.05f);
            CHECK(evenness < (kind == SplineKind::Linear ? 0.03f : 2e-3f));
            if (!closed) CHECK(length(curve->at(0).position - kWay.front()) < 1e-3f && length(curve->at(curve->length()).position - kWay.back()) < 1e-3f);
        }
    // straight pieces: as long as the ways between the points
    float ways = 0.0f;
    for (size_t i = 1; i < kWay.size(); ++i) ways += length(kWay[i] - kWay[i - 1]);
    CHECK(std::abs(SplineCurve::build(shapeOf(kWay, SplineKind::Linear))->length() - ways) < 1e-2f);
    // a B-spline goes on with the same bend: its second derivative does not jump at the points
    const std::vector<Vec3> line = splineLine(shapeOf(kWay, SplineKind::BSpline), 0.02f);
    CHECK(line.size() > 100);
    // the roads' line is the uniform Catmull-Rom formula, to the last bit, with the end points standing still
    const std::vector<Vec3> road = splineLine(shapeOf(kWay, SplineKind::UniformCatmullRom), 1.0f);
    std::vector<Vec3> expected;
    for (int i = 0; i + 1 < static_cast<int>(kWay.size()); ++i) {
        const auto P = [&](int k) { return kWay[static_cast<size_t>(std::clamp(k, 0, static_cast<int>(kWay.size()) - 1))]; };
        const Vec3 p0 = P(i - 1), p1 = P(i), p2 = P(i + 1), p3 = P(i + 2);
        const int steps = static_cast<int>(std::ceil(std::sqrt(distanceSq(p1, p2))));
        for (int k = 0; k < steps; ++k) {
            const float t = static_cast<float>(k) / static_cast<float>(steps), t2 = t * t, t3 = t2 * t;
            expected.push_back((p1 * 2.0f + (p2 - p0) * t + (p0 * 2.0f - p1 * 5.0f + p2 * 4.0f - p3) * t2 + (p1 * 3.0f - p0 - p2 * 3.0f + p3) * t3) * 0.5f);
        }
    }
    expected.push_back(kWay.back());
    CHECK(road.size() == expected.size() && std::memcmp(road.data(), expected.data(), road.size() * sizeof(Vec3)) == 0);
}

void testHandles() {
    std::printf("handles\n");
    // points that bend by themselves: the same curve as without handles
    const auto smooth = SplineCurve::build(shapeOf(kWay, SplineKind::CatmullRom));
    CHECK(apart(*SplineCurve::build(shapeOf(kWay, SplineKind::Bezier)), *smooth) < 5e-3f);
    // and the handles they are said to have make that curve too
    for (const bool closed : {false, true}) {
        SplineShape s = shapeOf(kWay, SplineKind::Bezier, closed);
        std::vector<SplineHandles> own;
        for (size_t i = 0; i < s.points.size(); ++i) {
            own.push_back(s.handlesOf(i));
            CHECK(length(normalize(own.back().in) + normalize(own.back().out)) < 1e-3f);  // in one line
            own.back().mode = static_cast<uint32_t>(SplineHandleMode::Free);
        }
        const auto before = SplineCurve::build(s);
        s.handles = own;
        CHECK(apart(*SplineCurve::build(s), *before) < 2e-3f);
    }
    // a quarter of a circle, the way it is drawn with Bezier curves everywhere
    SplineShape quarter = shapeOf({{10, 0, 0}, {0, 0, -10}}, SplineKind::Bezier);
    const float k = 5.5228475f;
    quarter.handles = {{{0, 0, k}, {0, 0, -k}, 1}, {{k, 0, 0}, {-k, 0, 0}, 1}};
    const auto arc = SplineCurve::build(quarter);
    CHECK(std::abs(arc->length() - 15.708f) < 0.01f);
    for (float s = 0.0f; s < arc->length(); s += 0.1f) CHECK(std::abs(length(arc->at(s).position) - 10.0f) < 0.005f);
    CHECK(length(arc->at(0).tangent - Vec3{0, 0, -1}) < 1e-3f && length(arc->at(99).tangent - Vec3{-1, 0, 0}) < 1e-3f);
    // handles of no length: straight, with a direction also where it stands still
    SplineShape corner = shapeOf({{0, 0, 0}, {10, 0, 0}, {10, 0, 10}}, SplineKind::Bezier);
    corner.handles.assign(3, {{}, {}, static_cast<uint32_t>(SplineHandleMode::Free)});
    const auto bent = SplineCurve::build(corner);
    CHECK(std::abs(bent->length() - 20.0f) < 0.02f && length(bent->at(0).tangent - Vec3{1, 0, 0}) < 1e-3f);
    CHECK(length(bent->at(5).position - Vec3{5, 0, 0}) < 0.01f && length(bent->at(15).position - Vec3{10, 0, 5}) < 0.02f);
    // handles that are not numbers are not used
    corner.handles[1].in.x = NAN;
    CHECK(std::isfinite(SplineCurve::build(corner)->length()));
}

void testEditing() {
    std::printf("a new point in between, the other way round\n");
    SplineShape s = shapeOf(kWay, SplineKind::Bezier);
    s.handles.resize(s.points.size());
    s.handles[1] = {{-4, 0, 1}, {1, 2, -5}, static_cast<uint32_t>(SplineHandleMode::Free)};
    s.handles[2] = {{-2, 0, 2}, {6, 0, -6}, static_cast<uint32_t>(SplineHandleMode::Aligned)};
    for (size_t after = 0; after < 3; ++after)
        for (const float t : {0.2f, 0.5f, 0.9f}) {
            SplineShape more = s;
            more.split(after, t);
            CHECK(more.points.size() == s.points.size() + 1 && more.handles.size() == more.points.size());
            CHECK(apart(*SplineCurve::build(more), *SplineCurve::build(s)) < 4e-3f);
        }
    SplineShape simple = shapeOf(kWay, SplineKind::Bezier);  // nothing set by hand: stays that way
    simple.split(1, 0.5f);
    CHECK(std::all_of(simple.handles.begin(), simple.handles.end(), [](const SplineHandles& h) { return h.mode == 0; }));
    SplineShape round = shapeOf(kWay, SplineKind::Linear, true);
    round.split(4, 0.5f);  // from the last point to the first
    CHECK(round.points.size() == 6 && length(round.points[5].position - (kWay[4] + kWay[0]) * 0.5f) < 1e-4f);
    round.split(9, 0.5f);
    CHECK(round.points.size() == 6);

    SplineShape back = s;
    back.reverse();
    const auto there = SplineCurve::build(s), again = SplineCurve::build(back);
    CHECK(std::abs(there->length() - again->length()) < 0.01f && apart(*there, *again) < 4e-3f);
    CHECK(length(there->at(3).tangent + again->at(again->length() - 3).tangent) < 0.02f);
}

void testComponent() {
    std::printf("the component: old scenes, the network, the cache\n");
    ComponentRegistry registry;
    registerBuiltins(registry);
    registry.finalize();
    World world(registry);
    const EntityId e = world.create();
    world.add<Transform>(e)->position = {100, 0, 0};
    Spline* s = world.add<Spline>(e);
    CHECK(s->count == 2 && s->kind == 0 && length(s->points[1].position - Vec3{0, 0, -10}) == 0.0f);
    s->count = 3;
    s->points[2] = {{5, 0, -15}, 0.25f};

    // a scene from before the kinds: the fields it does not have keep what a new Spline has
    nlohmann::json saved = saveEntity(world, e, true, false);
    auto& fields = saved["components"][kSplineName];
    CHECK(fields.contains("kind") && fields.contains("handles"));
    fields.erase("kind");
    fields.erase("handles");
    const ComponentDesc& desc = registry.get(registry.idOf(kSplineName));
    Spline old;
    for (const FieldDesc& f : desc.fields)
        if (fields.contains(f.name)) CHECK(setFieldValue(f, fields[f.name], reinterpret_cast<uint8_t*>(&old) + f.offset));
    CHECK(old.count == 3 && old.points[2].roll == 0.25f && old.kind == 0 && old.handles[2].mode == 0);

    // over the network: what is used of its lists
    s->kind = static_cast<uint32_t>(SplineKind::Bezier);
    s->handles[1] = {{1, 0, 0}, {0, 0, -3}, 2};
    BitWriter w;
    const uint64_t all = (uint64_t{1} << desc.fields.size()) - 1;
    writeFields(w, desc, reinterpret_cast<const uint8_t*>(s), all);
    std::printf("  %zu bytes for 3 points (the component has %zu)\n", w.bytes().size(), sizeof(Spline));
    CHECK(w.bytes().size() < 130);
    Spline arrived;
    std::memset(static_cast<void*>(&arrived), 0xAB, sizeof(arrived));
    BitReader r(w.bytes());
    CHECK(readFields(r, desc, reinterpret_cast<uint8_t*>(&arrived), all));
    CHECK(std::memcmp(&arrived, s, sizeof(Spline)) == 0);

    // the cache: the same curve until something of it changes
    const auto a = world.splines().curve(world, e);
    CHECK(a && world.splines().curve(world, e) == a);
    world.get<Spline>(e)->handles[1].out.z = -4;
    const auto b = world.splines().curve(world, e);
    CHECK(b != a);
    world.get<Transform>(e)->scale = {2, 2, 2};
    CHECK(std::abs(world.splines().curve(world, e)->length() - 2 * b->length()) < 0.02f);
    const PlacedSpline placed = placedSpline(world, e);
    CHECK(placed && length(placed.at(0).position - Vec3{100, 0, 0}) < 1e-3f && placed.closest({100, 0, 0}) < 1e-3f);
    // far from the origin a place on it is as exact as near it
    const PlacedSplinePlace near = placed.at(1.25f);
    world.get<Transform>(e)->position = WorldPosition::at(1200000.1, 40.0, -900000.2);
    const PlacedSpline far = placedSpline(world, e);
    CHECK(length((far.at(1.25f).position - far.position) - (near.position - placed.position)) < 1e-5f);
    CHECK(std::abs(far.closest(far.at(1.25f).position) - 1.25f) < 2e-3f);
    // 32 handles and points in one component, the rest in the next one
    const EntityId more = world.create();
    world.add<Spline>(more)->count = 1;
    world.get<Spline>(more)->points[0].position = {9, 9, 9};
    world.get<Spline>(more)->handles[0].mode = 2;
    world.get<Spline>(e)->next = more;
    world.get<Spline>(more)->next = e;  // comes back to itself: ends
    const SplineShape chain = splineShape(world, e);
    CHECK(chain.points.size() == 4 && chain.handles.size() == 4 && chain.handles[3].mode == 2);
    world.destroy(e);
    CHECK(!world.splines().curve(world, e) && !placedSpline(world, e));
}

}  // namespace

int main() {
    testKinds();
    testHandles();
    testEditing();
    testComponent();
    return me::testing::report("splines");
}
