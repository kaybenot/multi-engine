// Tests of splines and of joints on a path (docs/design/path-joint.md): the curve and its measure, bodies that ride on it
// with and without a motor, closed and open curves, curves that move, derailing; and what every joint got with them
// (motors with a speed, joints switched off, the load they hold).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#include "me/core/Math.h"
#include "me/net/LoopbackTransport.h"
#include "me/netcode/NetComponents.h"
#include "me/physics/JoltPhysics.h"
#include "me/physics/PhysicsComponents.h"
#include "me/physics/SplineCurve.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/replication/ServerHost.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace {

using namespace me;

constexpr float kPi = 3.14159265f;
float length(Vec3 v) { return std::sqrt(lengthSq(v)); }
float degrees(const Quat& a, const Quat& b) { return angleBetween(normalize(a), normalize(b)) * 180.0f / kPi; }

struct Scene {
    ComponentRegistry registry;
    std::unique_ptr<World> world;
    std::unique_ptr<JoltPhysicsWorld> physics;
    std::vector<JointBroken> broken;
    float dt = 1.0f / 30;

    Scene() {
        registerBuiltins(registry);
        registerPhysicsComponents(registry);
        registry.finalize();
        world = std::make_unique<World>(registry);
        physics = std::make_unique<JoltPhysicsWorld>(PhysicsWorld::Role::Server);
    }
    void tick(int n = 1) {
        for (int i = 0; i < n; ++i) {
            physics->sync(*world, dt);
            physics->step(*world, dt);
            world->events().endFrame();
        }
    }
    void run(float seconds) { tick(static_cast<int>(std::lround(seconds / dt))); }
    EntityId body(Vec3 at, Vec3 size, BodyMotion motion = BodyMotion::Dynamic, float mass = 0.0f, Quat rotation = {}) {
        const EntityId e = world->create();
        *world->add<Transform>(e) = Transform{at, rotation, {1, 1, 1}};
        Collider c;
        c.size = size;
        c.center = {};
        *world->add<Collider>(e) = c;
        RigidBody rb;
        rb.motion = static_cast<uint32_t>(motion);
        rb.mass = mass;
        rb.linearDamping = rb.angularDamping = 0.0f;
        *world->add<RigidBody>(e) = rb;
        return e;
    }
    // Points in the entity's space; as many as given (Spline::next).
    EntityId spline(const std::vector<Vec3>& points, bool closed = false, Vec3 at = {}, Quat rotation = {}, bool carryUp = false) {
        EntityId first = kInvalidEntity;
        Spline* last = nullptr;
        for (size_t i = 0; i < points.size(); i += kSplinePoints) {
            const EntityId e = world->create();
            if (last) last->next = e;
            else first = e;
            *world->add<Transform>(e) = Transform{at, rotation, {1, 1, 1}};
            Spline s;
            s.count = static_cast<uint32_t>(std::min<size_t>(kSplinePoints, points.size() - i));
            s.closed = closed;
            s.carryUp = carryUp;
            for (uint32_t k = 0; k < s.count; ++k) s.points[k] = {points[i + k], 0.0f};
            *world->add<Spline>(e) = s;
            last = world->get<Spline>(e);
        }
        return first;
    }
    Joint& ride(EntityId e, EntityId on, PathTurn turn = PathTurn::Follow) {
        Joint j;
        j.type = static_cast<uint32_t>(JointKind::Path);
        j.spline = on;
        j.pathTurn = static_cast<uint32_t>(turn);
        *world->add<Joint>(e) = j;
        return *world->get<Joint>(e);
    }
    Transform& at(EntityId e) { return *world->get<Transform>(e); }
    Joint& joint(EntityId e) { return *world->get<Joint>(e); }
    // How far the body's origin is from the curve it rides on.
    float off(EntityId e, EntityId on) {
        const auto curve = splineCurve(*world, on);
        const Transform& s = at(on);
        const Vec3 p = rotate(conjugate(s.rotation), at(e).position - s.position);
        return length(curve->at(curve->closest(p)).position - p);
    }
};

std::vector<Vec3> circle(float radius, int n, float y = 0.0f) {
    std::vector<Vec3> p;
    for (int i = 0; i < n; ++i) {
        const float a = 2.0f * kPi * static_cast<float>(i) / static_cast<float>(n);
        p.push_back({std::cos(a) * radius, y, std::sin(a) * radius});
    }
    return p;
}

void testCurve() {
    std::printf("splines: length, places, up\n");
    auto build = [](const std::vector<Vec3>& points, bool closed, bool carryUp = false) {
        std::vector<SplinePoint> p;
        for (Vec3 v : points) p.push_back({v, 0.0f});
        return SplineCurve::build(p, closed, carryUp);
    };
    CHECK(!build({}, false) && !build({{1, 1, 1}}, false) && !build({{1, 1, 1}, {1, 1, 1}}, false));
    // a straight one: exact, whatever the distances between its points
    const auto line = build({{0, 0, 0}, {0, 0, -1}, {0, 0, -1}, {0, 0, -7}, {0, 0, -20}}, false);
    CHECK(std::abs(line->length() - 20.0f) < 1e-3f);
    for (float s : {0.0f, 0.4f, 3.3f, 12.7f, 20.0f}) {
        const SplinePlace p = line->at(s);
        CHECK(length(p.position - Vec3{0, 0, -s}) < 2e-3f && length(p.tangent - Vec3{0, 0, -1}) < 1e-3f && length(p.up - Vec3{0, 1, 0}) < 1e-3f);
        CHECK(degrees(p.rotation(), Quat{}) < 0.1f);
        CHECK(std::abs(line->closest({2, 1, -s}) - s) < 2e-3f);
    }
    CHECK(line->at(-5).position.z == 0.0f && std::abs(line->at(25).position.z + 20.0f) < 1e-3f);

    // a circle of 12 points: its length, and places evenly far apart
    const auto round = build(circle(10, 12), true);
    std::printf("  circle of 10 m: %.3f m around (62.832)\n", round->length());
    CHECK(round->closed() && std::abs(round->length() - 20 * kPi) < 0.1f);
    float evenness = 0.0f, inside = 0.0f;
    for (int i = 0; i < 1000; ++i) {
        const float s = round->length() * static_cast<float>(i) / 1000.0f;
        const Vec3 p = round->at(s).position;
        evenness = std::max(evenness, std::abs(length(round->at(s + 0.05f).position - p) - 0.05f));
        inside = std::max(inside, std::abs(length(p) - 10.0f));
        const float found = round->closest(p + round->at(s).up * 0.3f);
        CHECK(std::abs(std::remainder(found - s, round->length())) < 2e-3f);
    }
    CHECK(evenness < 1e-3f && inside < 0.02f);
    CHECK(length(round->at(-1).position - round->at(round->length() - 1).position) < 1e-3f);

    // a figure of eight: from a place on one track the nearest one is on that track, also at the crossing
    std::vector<Vec3> eight;
    for (int i = 0; i < 16; ++i) {
        const float a = 2.0f * kPi * static_cast<float>(i) / 16.0f;
        eight.push_back({std::sin(a) * 10, 0, std::sin(2 * a) * 5});
    }
    const auto cross8 = build(eight, true);
    float hint = 0.0f;
    for (float s = 0.0f; s < cross8->length(); s += 0.2f) {
        hint = cross8->closestFrom(cross8->at(s).position + Vec3{0, 0.05f, 0}, hint, -cross8->length(), 2 * cross8->length());
        CHECK(std::abs(std::remainder(hint - s, cross8->length())) < 0.01f);
    }

    // over the top of a loop: upside down when the up is carried along, and no sudden turns
    std::vector<Vec3> loop{{0, 0, 20}, {0, 0, 10}};
    for (int i = 0; i < 9; ++i) {
        const float a = 2.0f * kPi * static_cast<float>(i) / 8.0f;
        loop.push_back({static_cast<float>(i) * 0.3f, 5 - 5 * std::cos(a), -5 * std::sin(a)});
    }
    loop.push_back({2.4f, 0, -10});
    loop.push_back({2.4f, 0, -20});
    const auto coaster = build(loop, false, true);
    float lowest = 1.0f, turn = 0.0f;
    for (float s = 0.0f; s < coaster->length(); s += 0.1f) {
        lowest = std::min(lowest, coaster->at(s).up.y);
        turn = std::max(turn, degrees(coaster->at(s).rotation(), coaster->at(s + 0.1f).rotation()));
    }
    std::printf("  loop: up goes down to %.2f, at most %.1f degrees in 0.1 m; at the end %.2f\n", lowest, turn, coaster->at(coaster->length()).up.y);
    CHECK(lowest < -0.9f && turn < 3.0f && coaster->at(coaster->length()).up.y > 0.85f);  // (it leaves leaning: a point's roll straightens it)
    // closed, with the up carried along: it meets itself
    const auto ring = build({{10, 0, 0}, {0, 4, 10}, {-10, 0, 0}, {0, -3, -10}}, true, true);
    CHECK(degrees(ring->at(0).rotation(), ring->at(ring->length() - 0.001f).rotation()) < 0.5f);

    // straight up (a lift), and points that bank
    const auto shaft = build({{0, 0, 0}, {0, 30, 0}}, false);
    CHECK(length(shaft->at(12).position - Vec3{0, 12, 0}) < 1e-3f && std::abs(length(shaft->at(12).up) - 1.0f) < 1e-3f);
    const std::vector<SplinePoint> bank{{{0, 0, 0}, 0.0f}, {{0, 0, -10}, kPi / 2}, {{0, 0, -20}, kPi / 2}};
    const auto banked = SplineCurve::build(bank, false, false);
    CHECK(length(banked->at(15).up - Vec3{1, 0, 0}) < 1e-3f);  // to the right, looking along -Z
    CHECK(std::abs(banked->at(5).up.y - std::cos(kPi / 4)) < 0.01f);

    // more points than one component has, scaled with the entity
    Scene s;
    const EntityId far = s.spline(circle(100, 100), true);
    CHECK(splinePoints(*s.world, far).size() == 100);
    CHECK(std::abs(splineCurve(*s.world, far)->length() - 200 * kPi) < 0.2f);
    s.at(far).scale = {0.5f, 0.5f, 0.5f};
    CHECK(std::abs(splineCurve(*s.world, far)->length() - 100 * kPi) < 0.2f);
}

// A cart let go on a hill: it stays on the track, turned along it, and has the speed its fall gave it.
void testCoasting() {
    std::printf("path joint: a cart down a hill\n");
    Scene s;
    const EntityId track = s.spline({{0, 10, 0}, {0, 9.5f, -5}, {0, 5, -15}, {5, 1, -25}, {15, 0, -32}, {30, 0, -35}, {50, 3, -30}, {70, 8, -20}}, false, {100, 0, 0});
    const auto curve = splineCurve(*s.world, track);
    const SplinePlace start = curve->at(1.0f);
    const EntityId cart = s.body(start.position + Vec3{100, 0, 0}, {1, 1, 2}, BodyMotion::Dynamic, 200, start.rotation());
    s.ride(cart, track);
    float off = 0.0f, lag = 0.0f, fastest = 0.0f, drift = 0.0f;
    for (int i = 0; i < 300; ++i) {
        s.tick();
        const float at = s.joint(cart).position;
        off = std::max(off, s.off(cart, track));
        lag = std::max(lag, degrees(curve->at(at).rotation(), s.at(cart).rotation));
        const float speed = length(s.world->get<RigidBody>(cart)->velocity);
        if (speed > fastest) {
            fastest = speed;
            drift = speed / std::sqrt(2 * 9.81f * (start.position.y - (s.at(cart).position.y)));
        }
    }
    std::printf("  %.1f mm off the track, %.1f degrees behind its turns; %.2f m/s at the bottom (%.3f of a fall without loss)\n", off * 1000, lag, fastest, drift);
    CHECK(s.physics->jointCount() == 1 && off < 0.03f && lag < 6.0f);
    CHECK(drift > 0.95f && drift < 1.02f);
    // friction brings it to rest
    s.joint(cart).friction = 500.0f;
    s.run(20);
    CHECK(length(s.world->get<RigidBody>(cart)->velocity) < 0.05f);
    // the ends of an open curve stop it
    s.joint(cart).friction = 0.0f;
    s.joint(cart).motor = static_cast<uint32_t>(JointMotor::Velocity);
    s.joint(cart).motorTarget = 15.0f;
    s.joint(cart).motorStrength = 5000.0f;
    s.run(10);
    CHECK(std::abs(s.joint(cart).position - curve->length()) < 0.05f && length(s.world->get<RigidBody>(cart)->velocity) < 0.05f);
    // so do limits, here where it already is beyond them
    s.joint(cart).limits = 1;
    s.joint(cart).limitMin = 5.0f;
    s.joint(cart).limitMax = 40.0f;
    s.run(3);
    std::printf("  limit at 40 m: %.3f\n", s.joint(cart).position);
    CHECK(std::abs(s.joint(cart).position - 40.0f) < 0.05f && s.off(cart, track) < 0.02f);
    s.joint(cart).motorTarget = -15.0f;
    s.run(6);
    CHECK(std::abs(s.joint(cart).position - 5.0f) < 0.05f);
}

// Around a closed track with a motor: laps, a steady speed, the position starts again.
void testLaps() {
    std::printf("path joint: laps with a motor\n");
    for (const float speed : {5.0f, 20.0f}) {
        Scene s;
        const EntityId track = s.spline(circle(10, 12), true, {0, 5, 0});
        const auto curve = splineCurve(*s.world, track);
        const SplinePlace start = curve->at(0.5f);
        const EntityId cart = s.body(start.position + Vec3{0, 5, 0}, {1, 1, 2}, BodyMotion::Dynamic, 100, start.rotation());
        Joint& j = s.ride(cart, track);
        j.motor = static_cast<uint32_t>(JointMotor::Velocity);
        j.motorTarget = speed;
        j.motorStrength = 20000.0f;
        s.run(2);
        float laps = 0.0f, off = 0.0f, lag = 0.0f, last = s.joint(cart).position;
        for (int i = 0; i < 300; ++i) {
            s.tick();
            const float at = s.joint(cart).position;
            CHECK(at >= 0.0f && at <= curve->length());
            laps += std::remainder(at - last, curve->length());
            last = at;
            off = std::max(off, s.off(cart, track));
            lag = std::max(lag, degrees(curve->at(at).rotation(), s.at(cart).rotation));
        }
        std::printf("  %4.0f m/s: %.1f m in 10 s, %.1f mm off, %.1f degrees behind, holds %.0f N\n", speed, laps, off * 1000, lag, s.joint(cart).force);
        CHECK(std::abs(laps - 10 * speed) < 0.03f * 10 * speed && off < 0.01f && lag < 1.5f);
        // the load: its weight and what keeps it in the bend
        const float expected = 100 * std::sqrt(9.81f * 9.81f + std::pow(speed * speed / 10, 2.0f));
        CHECK(std::abs(s.joint(cart).force - expected) < 0.15f * expected);
        if (speed > 10) continue;
        // to a place the shorter way round, at a given speed: from 3 m on to 3 m before the end is backwards
        s.joint(cart).motor = static_cast<uint32_t>(JointMotor::Position);
        s.joint(cart).motorTarget = 3.0f;
        s.joint(cart).motorFrequency = 4.0f;
        s.run(20);
        CHECK(std::abs(s.joint(cart).position - 3.0f) < 0.1f);
        s.joint(cart).motorTarget = curve->length() - 3.0f;
        s.joint(cart).motorSpeed = 2.0f;
        float fastest = 0.0f;
        for (int i = 0; i < 60; ++i) {
            s.tick();
            fastest = std::max(fastest, length(s.world->get<RigidBody>(cart)->velocity));
        }
        const float left = std::remainder(s.joint(cart).position, curve->length());
        std::printf("    2 s at 2 m/s from 3 m to -3 m: at %.2f m, at most %.2f m/s\n", left, fastest);
        CHECK(left < 0.0f && left > -2.0f && fastest < 2.5f);  // 2 s at 2 m/s
        s.run(3);
        CHECK(std::abs(s.joint(cart).position - (curve->length() - 3.0f)) < 0.05f);
        // a stretch of a closed curve, across its start
        s.joint(cart).limits = 1;
        s.joint(cart).limitMin = -4.0f;
        s.joint(cart).limitMax = 6.0f;
        s.joint(cart).motor = static_cast<uint32_t>(JointMotor::Velocity);
        s.joint(cart).motorTarget = 5.0f;
        s.run(5);
        CHECK(std::abs(s.joint(cart).position - 6.0f) < 0.05f);
        s.joint(cart).motorTarget = -5.0f;
        s.run(5);
        CHECK(std::abs(s.joint(cart).position - (curve->length() - 4.0f)) < 0.05f);
    }
}

// A lift: straight up, to its floors at walking speed, with a load on it; too weak a motor does not move it.
void testLift() {
    std::printf("path joint: a lift\n");
    Scene s;
    const EntityId shaft = s.spline({{0, 0, 0}, {0, 30, 0}}, false, {5, 1, 5});
    const EntityId cabin = s.body({5, 1, 5}, {2, 0.2f, 2}, BodyMotion::Dynamic, 300);
    const EntityId crate = s.body({5, 1.4f, 5}, {0.5f, 0.5f, 0.5f}, BodyMotion::Dynamic, 100);
    Joint& j = s.ride(cabin, shaft, PathTurn::Keep);
    j.motor = static_cast<uint32_t>(JointMotor::Position);
    j.motorTarget = 12.0f;
    j.motorSpeed = 1.5f;
    j.motorStrength = 20000.0f;
    j.motorFrequency = 5.0f;
    float fastest = 0.0f, slowest = 100.0f;
    for (int i = 0; i < 210; ++i) {
        s.tick();
        const float v = s.world->get<RigidBody>(cabin)->velocity.y;
        fastest = std::max(fastest, v);
        if (i > 30) slowest = std::min(slowest, v);
    }
    std::printf("  %.2f to %.2f m/s, at %.2f m after 7 s\n", slowest, fastest, s.joint(cabin).position);
    CHECK(fastest < 1.8f && slowest > 1.35f && std::abs(s.joint(cabin).position - 10.5f) < 0.3f);
    s.run(4);
    CHECK(std::abs(s.joint(cabin).position - 12.0f) < 0.1f && std::abs(s.at(cabin).position.x - 5.0f) < 0.01f);
    CHECK(s.at(crate).position.y > 13.2f && degrees(s.at(cabin).rotation, Quat{}) < 0.5f);
    // down again, while something holds it up for a while: it does not shoot down afterwards
    s.joint(cabin).motorStrength = 6000.0f;
    s.joint(cabin).motorTarget = 2.0f;
    const EntityId block = s.body({5, 8, 5}, {1, 1, 1}, BodyMotion::Static);
    s.run(12);
    CHECK(s.at(cabin).position.y > 8.4f);
    s.world->destroy(block);
    fastest = 0.0f;
    for (int i = 0; i < 90; ++i) {
        s.tick();
        fastest = std::min(fastest, s.world->get<RigidBody>(cabin)->velocity.y);
    }
    std::printf("  after a stop on an obstacle: at most %.2f m/s\n", -fastest);
    CHECK(fastest > -3.0f);
    s.run(10);
    CHECK(std::abs(s.joint(cabin).position - 2.0f) < 0.2f);
    // too weak for its weight
    s.joint(cabin).motorTarget = 20.0f;
    s.joint(cabin).motorStrength = 2000.0f;
    s.run(5);
    CHECK(s.joint(cabin).position < 0.05f);
}

// What each PathTurn lets the body do.
void testTurns() {
    std::printf("path joint: ways to turn\n");
    for (const PathTurn turn : {PathTurn::Follow, PathTurn::Free, PathTurn::Keep, PathTurn::Roll, PathTurn::Yaw, PathTurn::Pitch}) {
        Scene s;
        const EntityId track = s.spline(circle(10, 12), true);
        const auto curve = splineCurve(*s.world, track);
        const SplinePlace start = curve->at(0);
        const Quat startRotation = start.rotation();
        // a cabin that hangs 2 m below its anchor, pushed around a quarter of the circle
        const EntityId cabin = s.body(start.position - Vec3{0, 2, 0}, {1, 1, 1}, BodyMotion::Dynamic, 100, startRotation);
        Joint& j = s.ride(cabin, track, turn);
        j.anchor = {0, 2, 0};
        s.tick();
        s.joint(cabin).motor = static_cast<uint32_t>(JointMotor::Velocity);
        s.joint(cabin).motorTarget = 3.0f;
        s.joint(cabin).motorStrength = 50000.0f;
        float swing = 0.0f, side = 0.0f, off = 0.0f, settled = 0.0f;
        for (int i = 0; i < 157; ++i) {
            s.tick();
            const SplinePlace p = curve->at(s.joint(cabin).position);
            const Vec3 up = rotate(s.at(cabin).rotation, {0, 1, 0});
            swing = std::max(swing, std::abs(dot(up, p.tangent)));
            side = std::max(side, std::abs(dot(up, cross(p.tangent, p.up))));
            const Vec3 anchor = s.at(cabin).position + rotate(s.at(cabin).rotation, {0, 2, 0});
            off = std::max(off, length(anchor - p.position));
            if (i > 100) settled = std::max(settled, length(anchor - p.position));
        }
        const SplinePlace p = curve->at(s.joint(cabin).position);
        const float fromStart = degrees(startRotation, s.at(cabin).rotation);
        const Vec3 forward = rotate(s.at(cabin).rotation, {0, 0, -1});
        std::printf("  %u: swings %.2f along, %.2f across; heading %.2f of the curve's, %.0f degrees from the start; %.1f mm off, %.1f later\n", static_cast<uint32_t>(turn), swing, side,
                    dot(forward, p.tangent), fromStart, off * 1000, settled * 1000);
        const bool along = turn == PathTurn::Free || turn == PathTurn::Pitch, across = turn == PathTurn::Free || turn == PathTurn::Roll;
        CHECK(along ? swing > 0.1f : swing < 0.05f);
        CHECK(across ? side > 0.05f : side < 0.05f);
        if (turn == PathTurn::Follow || turn == PathTurn::Roll) CHECK(dot(forward, p.tangent) > 0.95f);
        // (a light cabin that swings on a long arm while the curve turns it: the arm and the turn pull against each other)
        CHECK(off < (turn == PathTurn::Pitch ? 0.1f : 0.01f));
        if (turn == PathTurn::Keep) CHECK(fromStart < 1.0f);
    }
    // `normal` given: whatever way it lies, its axis goes along the curve and its normal up; the anchor is pulled onto it
    Scene s;
    const EntityId track = s.spline({{0, 5, 0}, {0, 5, -20}});
    const EntityId cart = s.body({0.4f, 5.3f, -3}, {1, 1, 1}, BodyMotion::Dynamic, 50, axisAngle({0, 1, 0}, 0.7f));
    Joint& j = s.ride(cart, track);
    j.axis = {1, 0, 0};
    j.normal = {0, 1, 0};
    s.run(1);
    CHECK(length(rotate(s.at(cart).rotation, {1, 0, 0}) - Vec3{0, 0, -1}) < 0.02f);
    CHECK(length(s.at(cart).position - Vec3{0, 5, -3}) < 0.05f);
}

// Curves that move: rails on a ship, a track that game code moves or edits; a body made again; a body put elsewhere.
void testMovingCurve() {
    std::printf("path joint: curves that move and change\n");
    Scene s;
    // a trolley on the deck of a kinematic ship; the ship is the connected body and has the spline
    const EntityId ship = s.body({0, 0, 0}, {10, 1, 30}, BodyMotion::Kinematic);
    Spline rails;
    rails.count = 3;
    rails.points[0] = {{-3, 1, 10}, 0};
    rails.points[1] = {{0, 1, 0}, 0};
    rails.points[2] = {{-3, 1, -10}, 0};
    *s.world->add<Spline>(ship) = rails;
    const EntityId trolley = s.body({0, 1, 0}, {0.5f, 0.5f, 0.5f}, BodyMotion::Dynamic, 20);
    s.ride(trolley, ship).connected = ship;
    s.tick();
    const float place = s.joint(trolley).position;
    s.joint(trolley).friction = 2000.0f;
    float off = 0.0f;
    for (int i = 0; i < 150; ++i) {
        Transform& t = s.at(ship);
        t.position.x += 0.1f;
        t.rotation = normalize(axisAngle({0, 1, 0}, 0.01f) * t.rotation);
        s.tick();
        off = std::max(off, s.off(trolley, ship));
    }
    std::printf("  on a ship: %.1f mm off, %.3f m along\n", off * 1000, s.joint(trolley).position - place);
    CHECK(off < 0.15f && std::abs(s.joint(trolley).position - place) < 0.1f && s.physics->jointCount() == 1);

    const EntityId track = s.spline({{0, 0, 0}, {0, 0, -10}, {0, 0, -20}}, false, {50, 5, 0});
    const EntityId cart = s.body({50, 5, -5}, {1, 1, 1}, BodyMotion::Dynamic, 50);
    s.ride(cart, track);
    s.run(1);
    CHECK(std::abs(s.joint(cart).position - 5.0f) < 0.05f);
    // the track sinks slowly, the cart with it
    for (int i = 0; i < 60; ++i) {
        s.at(track).position.y -= 0.02f;
        s.tick();
    }
    CHECK(std::abs(s.at(cart).position.y - s.at(track).position.y) < 0.05f && degrees(s.at(cart).rotation, Quat{}) < 0.5f);
    // a point moved: the cart goes to where the curve is now, still turned like it
    s.world->get<Spline>(track)->points[1].position = {1, 0, -10};
    s.run(1);
    CHECK(s.off(cart, track) < 0.02f);
    CHECK(degrees(s.at(cart).rotation, splineCurve(*s.world, track)->at(s.joint(cart).position).rotation()) < 1.0f);
    // its collider edited (the body is made again), then put at the other end by game code
    s.world->get<Collider>(cart)->size = {1, 1.5f, 1};
    s.run(0.5f);
    CHECK(s.physics->jointCount() == 2 && s.off(cart, track) < 0.02f);
    s.at(cart).position = s.at(track).position + Vec3{0.2f, 0, -18};
    s.run(0.5f);
    CHECK(s.joint(cart).position > 15.0f && s.off(cart, track) < 0.02f);
    // no spline, no joint; it comes back, so does the joint
    const Spline kept = *s.world->get<Spline>(track);
    s.world->remove(s.registry.idOf(kSplineName), track);
    s.tick();
    CHECK(s.physics->jointCount() == 1);
    *s.world->add<Spline>(track) = kept;
    s.at(cart).position = s.at(track).position + Vec3{0, 0, -3};
    s.world->get<RigidBody>(cart)->velocity = {};
    s.run(0.5f);
    CHECK(s.physics->jointCount() == 2 && s.off(cart, track) < 0.02f);
}

// Too fast through a bend: it derails (JointBroken), and can be put back.
// Another collider while it rides: the body lives on with a new shape and center of mass, the joint is made again on it.
void testNewShape() {
    std::printf("a cart that gets another shape on the way\n");
    Scene s;
    const EntityId track = s.spline(circle(10, 12), true);
    const EntityId cart = s.body({10, 0, 0}, {1, 1, 2});
    Joint& j = s.ride(cart, track);
    j.anchor = {0, -0.5f, 0};
    j.axis = {0, 0, -1};
    j.normal = {0, 1, 0};
    j.motor = static_cast<uint32_t>(JointMotor::Velocity);
    j.motorTarget = 5.0f;
    j.motorStrength = 1e6f;
    s.run(3.0f);
    const auto curve = splineCurve(*s.world, track);
    float worstOff = 0.0f, worstTurn = 0.0f, worstStep = 0.0f, last = s.joint(cart).position;
    for (int i = 0; i < 120; ++i) {
        if (i == 30) {  // a tall load on one side
            Collider& c = *s.world->get<Collider>(cart);
            c.size = {1, 3, 2};
            c.center = {0.4f, 1.0f, 0.3f};
        }
        if (i == 60) {  // and one more shape (Collider.body)
            const EntityId part = s.world->create();
            const Transform place = s.at(cart);  // (a copy: adding a component moves the others)
            *s.world->add<Transform>(part) = place;
            Collider c;
            c.size = {1, 1, 1};
            c.center = {0, 0, 1.5f};
            c.body = cart;
            *s.world->add<Collider>(part) = c;
        }
        s.tick();
        const float now = s.joint(cart).position;
        worstStep = std::max(worstStep, std::abs(std::remainder(now - last, curve->length()) - 5.0f * s.dt));
        last = now;
        const SplinePlace place = curve->at(now);
        worstOff = std::max(worstOff, length(s.at(cart).position + rotate(s.at(cart).rotation, {0, -0.5f, 0}) - place.position));
        worstTurn = std::max(worstTurn, degrees(s.at(cart).rotation, place.rotation()));
    }
    std::printf("  at most %.1f mm off, %.2f degrees behind, %.1f mm more or less a tick\n", worstOff * 1000, worstTurn, worstStep * 1000);
    CHECK(worstOff < 0.02f && worstTurn < 2.0f && worstStep < 0.03f);
}

void testDerail() {
    std::printf("path joint: derailing\n");
    for (const float speed : {6.0f, 14.0f}) {
        Scene s;
        const EntityId track = s.spline({{0, 5, 30}, {0, 5, 15}, {0, 5, 0}, {3, 5, -7}, {10, 5, -10}, {25, 5, -10}, {40, 5, -10}});
        const EntityId cart = s.body({0, 5, 28}, {1, 1, 1}, BodyMotion::Dynamic, 100);
        s.world->get<RigidBody>(cart)->velocity = {0, 0, -speed};
        s.ride(cart, track).breakForce = 1500.0f;  // 10 m of radius: about 10.6 m/s with its weight
        s.run(6);
        const bool off = s.joint(cart).broken != 0;
        std::printf("  %.0f m/s: %s\n", speed, off ? "off the rails" : "stays on");
        CHECK(off == (speed > 10.0f));
        if (!off) continue;
        CHECK(s.physics->jointCount() == 0 && s.at(cart).position.y < 4.0f);
        s.at(cart).position = {15, 5, -10};
        s.world->get<RigidBody>(cart)->velocity = {};
        s.joint(cart).broken = 0;
        s.run(1);
        CHECK(s.physics->jointCount() == 1 && s.off(cart, track) < 0.02f);
    }
}

// What every joint got: a speed for position motors, switching off and on with the same start pose, the load.
void testEveryJoint() {
    std::printf("joints: motor speed, disabled, load\n");
    Scene s;
    const EntityId door = s.body({0, 5, 0}, {1, 2, 0.1f}, BodyMotion::Dynamic, 20);
    Joint hinge;
    hinge.type = static_cast<uint32_t>(JointKind::Hinge);
    hinge.anchor = {-0.5f, 0, 0};
    hinge.motor = static_cast<uint32_t>(JointMotor::Position);
    hinge.motorTarget = 2.0f;
    hinge.motorSpeed = 0.5f;
    hinge.motorFrequency = 6.0f;
    *s.world->add<Joint>(door) = hinge;
    s.run(2);
    std::printf("  a door at 0.5 rad/s for 2 s: %.2f rad\n", s.joint(door).position);
    CHECK(std::abs(s.joint(door).position - 1.0f) < 0.1f);
    s.run(4);
    CHECK(std::abs(s.joint(door).position - 2.0f) < 0.03f);
    const EntityId gate = s.body({10, 5, 0}, {1, 2, 0.1f}, BodyMotion::Dynamic, 20);
    Joint slider;
    slider.type = static_cast<uint32_t>(JointKind::Slider);
    slider.axis = {0, 1, 0};
    slider.motor = static_cast<uint32_t>(JointMotor::Position);
    slider.motorTarget = 3.0f;
    slider.motorSpeed = 1.0f;
    slider.motorFrequency = 6.0f;
    slider.motorStrength = 2000.0f;
    *s.world->add<Joint>(gate) = slider;
    s.run(1.5f);
    CHECK(std::abs(s.joint(gate).position - 1.5f) < 0.15f);
    s.run(3);
    CHECK(std::abs(s.joint(gate).position - 3.0f) < 0.05f);

    // switched off it falls; on again it is pulled back to its first pose
    const EntityId lamp = s.body({20, 5, 0}, {0.5f, 0.5f, 0.5f}, BodyMotion::Dynamic, 10);
    Joint weld;
    weld.type = static_cast<uint32_t>(JointKind::Fixed);
    *s.world->add<Joint>(lamp) = weld;
    s.run(0.5f);
    std::printf("  a weld holds 10 kg: %.1f N\n", s.joint(lamp).force);
    CHECK(std::abs(s.joint(lamp).force - 98.1f) < 2.0f && std::abs(s.at(lamp).position.y - 5.0f) < 0.01f);
    s.joint(lamp).disabled = 1;
    s.run(0.3f);
    CHECK(s.at(lamp).position.y < 4.8f && s.joint(lamp).force == 0.0f);
    s.joint(lamp).disabled = 0;
    s.run(2);
    CHECK(std::abs(s.at(lamp).position.y - 5.0f) < 0.01f);

    // a sagging bridge of planks: more passes of the position solver and a priority hold it better, never worse
    auto sag = [](uint32_t passes) {
        Scene b;
        EntityId last = kInvalidEntity;
        std::vector<EntityId> planks;
        for (int i = 0; i < 16; ++i) {
            const EntityId plank = b.body({static_cast<float>(i), 10, 0}, {0.95f, 0.1f, 1}, BodyMotion::Dynamic, 30);
            Joint pin;
            pin.type = static_cast<uint32_t>(JointKind::Hinge);
            pin.axis = {0, 0, 1};
            pin.anchor = {-0.5f, 0, 0};
            pin.connected = last;
            pin.positionIterations = passes;
            pin.priority = static_cast<uint32_t>(16 - i);
            *b.world->add<Joint>(plank) = pin;
            planks.push_back(plank);
            last = plank;
        }
        const EntityId end = b.world->create();
        Joint pin;
        pin.type = static_cast<uint32_t>(JointKind::Hinge);
        pin.axis = {0, 0, 1};
        pin.anchor = {0.5f, 0, 0};
        pin.body = last;
        pin.positionIterations = passes;
        *b.world->add<Joint>(end) = pin;
        b.run(8);
        float lowest = 10.0f;
        for (EntityId p : planks) lowest = std::min(lowest, b.at(p).position.y);
        return 10.0f - lowest;
    };
    const float usual = sag(0), more = sag(20);
    std::printf("  a bridge of 16 planks sags %.2f m, %.2f m with 20 position passes\n", usual, more);
    CHECK(more < usual);
}

// What a client gets: the curve once, whole; the carts as moving bodies that it shows on the curve; no joints. And what
// the ride costs next to bodies that game code moves the same way.
void testClients() {
    std::printf("path joint: on a client\n");
    float ridden = 0.0f;
    for (const bool rides : {true, false}) {
        ComponentRegistry registry;
        RpcRegistry rpcs;
        registerBuiltins(registry);
        registerNetComponents(registry);
        registerPhysicsComponents(registry);
        registry.finalize();
        LoopbackNetwork net;
        ServerHost server(net.server(), registry, rpcs, ServerSettings{});
        MapInstance& main = server.createInstance("Main");
        main.setPhysics(std::make_unique<JoltPhysicsWorld>(PhysicsWorld::Role::Server));
        main.start();
        World& world = main.world();
        // 40 points: more than one component holds
        std::vector<Vec3> points = circle(20, 40);
        const EntityId track = world.create(), rest = world.create();
        world.add<Transform>(track);
        world.add<Transform>(rest);
        Spline first, second;
        first.closed = 1;
        first.count = kSplinePoints;
        first.next = rest;
        second.count = static_cast<uint32_t>(points.size()) - kSplinePoints;
        for (size_t i = 0; i < points.size(); ++i) (i < kSplinePoints ? first.points[i] : second.points[i - kSplinePoints]) = SplinePoint{points[i], 0.0f};
        *world.add<Spline>(track) = first;
        *world.add<Spline>(rest) = second;
        const auto curve = splineCurve(world, track);
        std::vector<EntityId> carts;
        for (int i = 0; i < 10; ++i) {
            const SplinePlace place = curve->at(static_cast<float>(i) * 12.0f);
            const EntityId cart = world.create();
            *world.add<Transform>(cart) = Transform{place.position, place.rotation(), {1, 1, 1}};
            world.add<Collider>(cart);
            RigidBody rb;
            rb.mass = 100;
            rb.linearDamping = rb.angularDamping = 0.0f;
            if (!rides) rb.motion = static_cast<uint32_t>(BodyMotion::Kinematic);
            *world.add<RigidBody>(cart) = rb;
            if (rides) {
                Joint j;
                j.type = static_cast<uint32_t>(JointKind::Path);
                j.spline = track;
                j.motor = static_cast<uint32_t>(JointMotor::Velocity);
                j.motorTarget = 10.0f;
                j.motorStrength = 20000.0f;
                *world.add<Joint>(cart) = j;
            }
            carts.push_back(cart);
        }
        ClientHost client(net.connect(), registry, rpcs);
        double t = 0;
        float off = 0.0f;
        uint64_t from = 0;
        for (int i = 0; i < 360; ++i) {
            t += 1.0 / 60;
            net.setTime(t);
            if (!rides)  // game code moves them around the same circle
                for (size_t k = 0; k < carts.size(); ++k) {
                    const SplinePlace place = curve->at(static_cast<float>(k) * 12.0f + static_cast<float>(t) * 10.0f);
                    *world.get<Transform>(carts[k]) = Transform{place.position, place.rotation(), {1, 1, 1}};
                }
            if (i % 2 == 0) server.tick();
            if (i == 20 && !server.clients().empty()) main.setViewer(server.clients()[0], track);  // a player in the middle
            client.update(1.0f / 60);
            if (i == 120) from = net.stats().bytesToClients;
            if (i < 120 || !rides) continue;
            for (EntityId cart : carts) {
                Transform seen;
                CHECK(client.sampleTransform(cart, seen));
                off = std::max(off, length(curve->at(curve->closest(seen.position)).position - seen.position));
            }
        }
        const float each = static_cast<float>(net.stats().bytesToClients - from) / 4.0f / static_cast<float>(carts.size());
        CHECK(client.connected());
        if (!rides) {
            std::printf("  the same bodies moved by game code: %.0f bytes/s each\n", each);
            CHECK(ridden < 1.25f * each);
            continue;
        }
        ridden = each;
        const auto seen = splineCurve(client.world(), track);
        std::printf("  a cart at 10 m/s: %.0f bytes/s, at most %.1f mm off the curve\n", each, off * 1000);
        CHECK(seen && std::abs(seen->length() - curve->length()) < 1e-3f && length(seen->at(100).position - curve->at(100).position) < 1e-3f);
        CHECK(off < 0.05f);
        // the joint stays on the server: nothing of its settings arrives
        const Joint* joint = client.world().get<Joint>(carts[0]);
        CHECK(!joint || joint->spline == kInvalidEntity);
    }
}

}  // namespace

int main() {
    testCurve();
    testCoasting();
    testLaps();
    testLift();
    testTurns();
    testMovingCurve();
    testNewShape();
    testDerail();
    testEveryJoint();
    testClients();
    return me::testing::report("path_joint_tests");
}
