// Bodies (continuous collision detection, locked axes, center of mass, pushes, sleep), surfaces (friction, bounce, belts, one-way
// platforms), collision events and the queries that return everything they hit. docs/design/physics-bodies.md
//   physics_tests [--only TEXT]
#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/physics/CollisionMesh.h"
#include "me/core/Performance.h"
#include "me/physics/JoltPhysics.h"
#include "me/assets/RuntimeMeshes.h"
#include "me/physics/CollisionMesh.h"
#include "me/world/Builtins.h"
#include "me/core/Json.h"
#include "me/core/Math.h"
#include "me/world/World.h"

using namespace me;

static int g_failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)
#define CHECK_NEAR(value, expected, tolerance)                                                                       \
    do {                                                                                                             \
        const double v_ = (value), e_ = (expected);                                                                  \
        if (!(std::abs(v_ - e_) <= (tolerance))) {                                                                   \
            std::printf("  FAILED %s:%d: %s is %g, expected %g\n", __FILE__, __LINE__, #value, v_, e_);              \
            ++g_failures;                                                                                            \
        }                                                                                                            \
    } while (0)

namespace {

constexpr float kDt = 1.0f / 30.0f;

float length(Vec3 v) { return std::sqrt(lengthSq(v)); }

const ComponentRegistry& registry() {
    static const ComponentRegistry* reg = [] {
        auto* r = new ComponentRegistry();
        registerBuiltins(*r);
        registerPhysicsComponents(*r);
        r->finalize();
        return r;
    }();
    return *reg;
}

// A world with its physics on the server.
struct Scene {
    explicit Scene(const PhysicsSettings& settings = {}) : world(registry()), physics(PhysicsWorld::Role::Server, settings) {}
    World world;
    JoltPhysicsWorld physics;

    void tick(float dt = kDt) {
        physics.sync(world, dt);
        physics.step(world, dt);
        world.events().endFrame();
    }
    void run(float seconds) {
        for (int i = 0, n = static_cast<int>(std::round(seconds / kDt)); i < n; ++i) tick();
    }
    EntityId box(Vec3 position, Vec3 size) {
        const EntityId e = world.create();
        world.add<Transform>(e)->position = position;
        Collider c;
        c.size = size;
        c.center = {};  // around the entity's origin
        *world.add<Collider>(e) = c;
        return e;
    }
    EntityId ball(Vec3 position, float radius) {
        const EntityId e = box(position, {1, 1, 1});
        at<Collider>(e).shape = static_cast<uint32_t>(ColliderShape::Sphere);
        at<Collider>(e).radius = radius;
        return e;
    }
    RigidBody& body(EntityId e, float mass = 0.0f) {
        RigidBody rb;
        rb.mass = mass;
        *world.add<RigidBody>(e) = rb;
        return at<RigidBody>(e);
    }
    PhysicsSurface& surface(EntityId e) {
        *world.add<PhysicsSurface>(e) = PhysicsSurface{};
        return at<PhysicsSurface>(e);
    }
    EntityId floor(float top = 0.0f) { return box({0, top - 0.5f, 0}, {100, 1, 100}); }
    template <class T>
    T& at(EntityId e) { return *world.get<T>(e); }
    Vec3 position(EntityId e) { return at<Transform>(e).position; }
    BodyState state(EntityId e) {
        BodyState s;
        CHECK(physics.bodyState(e, s));
        return s;
    }
};

// ---------------------------------------------------------------- bodies

void testContinuous() {
    // a small ball at 200 m/s flies 3.3 m in a step: past a 10 cm wall, unless it is swept along its path
    for (const bool continuous : {false, true}) {
        Scene s;
        const EntityId wall = s.box({10.8f, 0, 0}, {0.1f, 10, 10});
        const EntityId ball = s.ball({0, 0, 0}, 0.05f);
        RigidBody& rb = s.body(ball, 0.1f);
        rb.velocity = {200, 0, 0};
        rb.gravityScale = 0;
        rb.linearDamping = 0;
        rb.continuous = continuous;
        s.run(0.5f);
        if (continuous) CHECK(s.position(ball).x < 10.8f);
        else CHECK(s.position(ball).x > 50.0f);
        CHECK(s.world.alive(wall));
    }
    // switched on while it flies
    Scene s;
    s.box({30.8f, 0, 0}, {0.1f, 10, 10});
    const EntityId ball = s.ball({0, 0, 0}, 0.05f);
    s.body(ball, 0.1f).velocity = {200, 0, 0};
    s.at<RigidBody>(ball).gravityScale = 0;
    s.tick();
    s.at<RigidBody>(ball).continuous = 1;
    s.run(0.5f);
    CHECK(s.position(ball).x > 5.0f && s.position(ball).x < 30.8f);
}

void testLockedAxes() {
    Scene s;
    s.floor();
    // a side view: it stays in the plane z = 0 and turns around z only, whatever pushes it
    const EntityId flat = s.box({0, 3, 0}, {1, 1, 1});
    s.body(flat, 10).lockAxes = 1u << 2 | 1u << 3 | 1u << 4;
    s.tick();
    const WorldPosition corner = s.position(flat) + Vec3{0.5f, 0.5f, 0.5f};
    s.physics.push(flat, BodyPush::Impulse, {20, 10, 30}, &corner);
    s.tick();
    const Vec3 spin = s.at<RigidBody>(flat).angularVelocity;
    CHECK(std::abs(spin.z) > 0.1f && std::abs(spin.x) < 1e-4f && std::abs(spin.y) < 1e-4f);
    s.run(2);
    CHECK_NEAR(s.position(flat).z, 0, 1e-3);
    CHECK(s.position(flat).x > 0.5f);

    // locked while it falls: it stops where it is; unlocked: it goes on falling
    const EntityId held = s.box({10, 20, 0}, {1, 1, 1});
    s.body(held);
    s.run(0.5f);
    s.at<RigidBody>(held).lockAxes = 1u << 1;
    s.tick();
    const float y = s.position(held).y;
    s.run(1);
    CHECK_NEAR(s.position(held).y, y, 1e-3);
    s.at<RigidBody>(held).lockAxes = 0;
    s.run(0.5f);
    CHECK(s.position(held).y < y - 0.5f);
    // every axis: like a kinematic body, and back
    s.at<RigidBody>(held).lockAxes = 0x3F;
    s.tick();
    const float stands = s.position(held).y;
    s.run(0.5f);
    CHECK_NEAR(s.position(held).y, stands, 1e-4);
    s.at<RigidBody>(held).lockAxes = 0;
    s.run(5);
    CHECK_NEAR(s.position(held).y, 0.5f, 0.03);

    // lockRotation as before, now in place
    const EntityId upright = s.box({-10, 1, 0}, {0.5f, 2, 0.5f});
    s.body(upright, 20).lockRotation = 1;
    s.run(0.5f);
    const WorldPosition top = s.position(upright) + Vec3{0, 1, 0};
    s.physics.push(upright, BodyPush::Impulse, {60, 0, 0}, &top);
    s.run(2);
    CHECK(rotate(s.at<Transform>(upright).rotation, {0, 1, 0}).y > 0.999f);
}

void testMassAndCenter() {
    Scene s;
    s.floor();
    const EntityId crate = s.box({0, 5, 0}, {1, 1, 1});
    s.body(crate, 10);
    s.tick();
    CHECK_NEAR(s.state(crate).mass, 10, 1e-3);
    s.at<RigidBody>(crate).mass = 25;  // edited while it lives
    s.tick();
    CHECK_NEAR(s.state(crate).mass, 25, 1e-3);
    s.at<RigidBody>(crate).mass = 0;  // from the volume: 1000 kg/m3
    s.tick();
    CHECK_NEAR(s.state(crate).mass, 1000, 60);

    // a tall box pushed over: it stays down, unless its weight is at the bottom
    for (const bool weighted : {false, true}) {
        const EntityId tall = s.box({weighted ? 20.0f : 30.0f, 1.1f, 0}, {0.8f, 2, 0.8f});
        s.at<Transform>(tall).rotation = axisAngle({0, 0, 1}, 0.7f);
        RigidBody& rb = s.body(tall, 20);
        if (weighted) rb.centerOfMass = {0, -0.95f, 0};
        rb.angularDamping = 1.0f;
        s.tick();
        if (weighted) CHECK_NEAR(length(s.state(tall).centerOfMass - s.position(tall)), 0.95, 1e-2);
        s.run(8);
        const float up = rotate(s.at<Transform>(tall).rotation, {0, 1, 0}).y;
        if (weighted) CHECK(up > 0.98f);
        else CHECK(std::abs(up) < 0.1f);
    }

    // harder to turn
    float spin[2];
    for (const int i : {0, 1}) {
        Scene t;
        const EntityId e = t.box({0, 0, 0}, {1, 1, 1});
        t.body(e, 6).inertiaScale = i ? 4.0f : 1.0f;
        t.at<RigidBody>(e).angularDamping = 0;
        t.physics.push(e, BodyPush::AngularImpulse, {0, 1, 0});
        t.tick();
        spin[i] = t.at<RigidBody>(e).angularVelocity.y;
    }
    CHECK_NEAR(spin[0], 1.0, 1e-3);  // I = m a² / 6 = 1
    CHECK_NEAR(spin[1], 0.25, 1e-3);
}

void testPushes() {
    // the same whatever the number of steps in a tick (1000 Hz: 34 steps, 4000 Hz: 134 steps, more than Jolt gets at once)
    for (const float rate : {30.0f, 60.0f, 1000.0f, 4000.0f}) {
        PhysicsSettings settings;
        settings.simulationRate = rate;
        settings.gravity = {};
        Scene s(settings);
        const EntityId a = s.box({0, 0, 0}, {1, 1, 1}), b = s.box({5, 0, 0}, {1, 1, 1});
        for (const EntityId e : {a, b}) {
            RigidBody& rb = s.body(e, 6);
            rb.linearDamping = rb.angularDamping = 0;
        }
        s.physics.push(b, BodyPush::Impulse, {12, 0, 0});  // (before its body exists)
        for (int i = 0; i < 30; ++i) {
            s.physics.push(a, BodyPush::Force, {0, 12, 0});
            s.physics.push(a, BodyPush::Torque, {0, 0, 2});
            s.tick();
        }
        CHECK_NEAR(s.at<RigidBody>(a).velocity.y, 2, 0.01);  // F t / m
        CHECK_NEAR(s.at<RigidBody>(a).angularVelocity.z, 2, 0.01);
        CHECK_NEAR(s.at<RigidBody>(b).velocity.x, 2, 0.01);
        s.tick();  // nothing pushes it any more
        CHECK_NEAR(s.at<RigidBody>(a).velocity.y, 2, 0.01);
        // at a point: it turns too
        const WorldPosition side = s.position(b) + Vec3{0, 0, 0.5f};
        s.physics.push(b, BodyPush::Impulse, {6, 0, 0}, &side);
        s.tick();
        CHECK_NEAR(s.at<RigidBody>(b).velocity.x, 3, 0.01);
        CHECK_NEAR(s.at<RigidBody>(b).angularVelocity.y, 3, 0.05);  // z x x = y
    }
    // velocities written into the component, and a push in the same tick on top of them
    Scene s;
    const EntityId e = s.box({0, 50, 0}, {1, 1, 1});
    RigidBody& rb = s.body(e, 2);
    rb.gravityScale = 0;
    rb.linearDamping = rb.angularDamping = 0;
    s.tick();
    s.at<RigidBody>(e).velocity = {3, 0, 0};
    s.at<RigidBody>(e).angularVelocity = {0, 5, 0};
    s.physics.addImpulse(e, {2, 0, 0});
    s.tick();
    CHECK_NEAR(s.at<RigidBody>(e).velocity.x, 4, 1e-3);
    CHECK_NEAR(s.at<RigidBody>(e).angularVelocity.y, 5, 1e-2);
    s.at<Collider>(e).size = {2, 1, 1};  // made again: it goes on spinning
    s.tick();
    CHECK_NEAR(s.at<RigidBody>(e).angularVelocity.y, 5, 1e-2);
    CHECK_NEAR(s.at<RigidBody>(e).velocity.x, 4, 1e-2);
    // held by game code and let go: it does not remember its spin
    s.at<RigidBody>(e).motion = static_cast<uint32_t>(BodyMotion::Kinematic);
    s.tick();
    s.at<RigidBody>(e).motion = static_cast<uint32_t>(BodyMotion::Dynamic);
    s.tick();
    CHECK_NEAR(s.at<RigidBody>(e).angularVelocity.y, 0, 1e-3);

    // speed limits: 500 m/s unless told otherwise, 0 = none
    for (const float limit : {500.0f, 0.0f}) {
        const EntityId fast = s.box({0, 100, limit}, {1, 1, 1});
        RigidBody& f = s.body(fast);
        f.gravityScale = 0;
        f.linearDamping = 0;
        f.maxSpeed = limit;
        f.velocity = {2000, 0, 0};
        s.tick();
        CHECK_NEAR(s.at<RigidBody>(fast).velocity.x, limit > 0 ? 500 : 2000, 1);
    }

    // an explosion: away from it, less with the distance, not past the radius
    Scene x;
    const EntityId near1 = x.box({2, 0, 0}, {1, 1, 1}), far1 = x.box({-4, 0, 0}, {1, 1, 1}), out = x.box({0, 0, 8}, {1, 1, 1});
    for (const EntityId c : {near1, far1, out}) x.body(c, 1).gravityScale = 0;
    x.tick();
    x.physics.explode({0, 0, 0}, 5, 10);
    x.tick();
    CHECK_NEAR(x.at<RigidBody>(near1).velocity.x, 10 * (1 - 1.5 / 5), 0.1);
    CHECK_NEAR(x.at<RigidBody>(far1).velocity.x, -10 * (1 - 3.5 / 5), 0.1);
    CHECK_NEAR(length(x.at<RigidBody>(out).velocity), 0, 1e-4);
}

void testSleep() {
    Scene s;
    const EntityId ground = s.floor();
    const EntityId crate = s.box({0, 0.6f, 0}, {1, 1, 1}), restless = s.box({5, 0.6f, 0}, {1, 1, 1});
    s.body(crate, 10);
    s.body(restless, 10).allowSleep = 0;
    s.run(3);
    CHECK(s.state(crate).sleeping && !s.state(restless).sleeping);
    CHECK(lengthSq(s.at<RigidBody>(crate).velocity) == 0.0f);  // at rest: nothing left in the component
    s.at<RigidBody>(restless).allowSleep = 1;
    s.run(3);
    CHECK(s.state(restless).sleeping);
    s.physics.setSleeping(crate, false);
    s.tick();
    CHECK(!s.state(crate).sleeping);
    s.physics.setSleeping(crate, true);
    s.tick();
    CHECK(s.state(crate).sleeping);
    // the floor goes away under a sleeping crate
    s.world.destroy(ground);
    s.run(1);
    CHECK(s.position(crate).y < -1.0f);

    // ... or is moved away
    Scene m;
    const EntityId table = m.box({0, 1, 0}, {2, 0.2f, 2});
    m.floor();
    const EntityId cup = m.box({0, 1.3f, 0}, {0.3f, 0.4f, 0.3f});
    m.body(cup, 1);
    m.run(3);
    CHECK(m.state(cup).sleeping);
    m.at<Transform>(table).position = {10, 1, 0};
    m.run(2);
    CHECK_NEAR(m.position(cup).y, 0.2, 0.03);

    PhysicsSettings never;
    never.sleepTime = 0;
    Scene n(never);
    n.floor();
    const EntityId awake = n.box({0, 0.5f, 0}, {1, 1, 1});
    n.body(awake);
    n.run(3);
    CHECK(!n.state(awake).sleeping);
}

// ---------------------------------------------------------------- surfaces

// A slope of 20 degrees: how far a crate slides in a second.
float slides(const std::function<void(Scene&, EntityId slope, EntityId crate)>& setUp) {
    Scene s;
    const Quat tilt = axisAngle({0, 0, 1}, -20.0f * 3.14159265f / 180.0f);
    const EntityId slope = s.box({0, 0, 0}, {60, 1, 10});
    s.at<Transform>(slope).rotation = tilt;
    const EntityId crate = s.box(rotate(tilt, {0, 1.01f, 0}), {1, 1, 1});
    s.at<Transform>(crate).rotation = tilt;
    s.body(crate, 10);
    setUp(s, slope, crate);
    s.run(1);
    return length(s.position(crate) - rotate(tilt, {0, 1.0f, 0}));
}

void testFriction() {
    // tan 20 = 0.364. Without a surface a static collider has the project's friction (0.2) and the crate 0.5: 0.316, it slides
    const float byDefault = slides([](Scene&, EntityId, EntityId) {});
    CHECK(byDefault > 0.1f && byDefault < 0.6f);
    CHECK(slides([](Scene& s, EntityId slope, EntityId) { s.surface(slope).friction = 1.0f; }) < 0.05f);  // sqrt(0.5)
    // ice: 0 whatever lies on it
    const float free = 0.5f * 9.81f * std::sin(20.0f * 3.14159265f / 180.0f);
    CHECK_NEAR(slides([](Scene& s, EntityId slope, EntityId crate) {
                   PhysicsSurface& ice = s.surface(slope);
                   ice.friction = 0.0f;
                   ice.frictionCombine = static_cast<uint32_t>(SurfaceCombine::Minimum);
                   PhysicsSurface& rubber = s.surface(crate);
                   rubber.friction = 1.0f;
               }),
               free, 0.15);
    // the higher mode wins: maximum over minimum
    CHECK(slides([](Scene& s, EntityId slope, EntityId crate) {
              s.surface(slope).friction = 0.0f;
              s.at<PhysicsSurface>(slope).frictionCombine = static_cast<uint32_t>(SurfaceCombine::Minimum);
              s.surface(crate).friction = 1.0f;
              s.at<PhysicsSurface>(crate).frictionCombine = static_cast<uint32_t>(SurfaceCombine::Maximum);
          }) < 0.05f);

    // a sleeping crate slides when the ground under it becomes ice; RigidBody.friction works while it lives too
    Scene s;
    const Quat tilt = axisAngle({0, 0, 1}, -0.2f);
    const EntityId slope = s.box({0, 0, 0}, {60, 1, 10});
    s.at<Transform>(slope).rotation = tilt;
    const EntityId crate = s.box(rotate(tilt, {0, 1, 0}), {1, 1, 1});
    s.at<Transform>(crate).rotation = tilt;
    s.body(crate, 10);
    s.run(3);
    CHECK(s.state(crate).sleeping);
    const Vec3 before = s.position(crate);
    s.surface(slope).friction = 0.0f;
    s.run(1);
    CHECK(length(s.position(crate) - before) > 0.5f);
    s.world.remove(registry().idOf(kPhysicsSurfaceName), slope);
    s.at<RigidBody>(crate).friction = 20.0f;
    s.run(2);
    CHECK(length(s.at<RigidBody>(crate).velocity) < 0.05f);

    // bounce: from a static collider with a surface
    Scene b;
    const EntityId trampoline = b.floor();
    b.surface(trampoline).restitution = 0.8f;
    const EntityId ball = b.ball({0, 5, 0}, 0.2f);
    b.body(ball, 1).linearDamping = 0;
    float highest = 0;
    for (int i = 0; i < 60; ++i) {
        b.tick();
        if (b.at<RigidBody>(ball).velocity.y > 0) highest = std::max(highest, b.position(ball).y);
    }
    CHECK_NEAR(highest, 0.2 + 4.8 * 0.64, 0.35);
}

EntityId addCharacter(World& world, Vec3 position) {
    const EntityId e = world.create();
    world.add<Transform>(e)->position = position;
    *world.add<CharacterController>(e) = CharacterController{};
    return e;
}

void testMovingSurfaces() {
    Scene s;
    const EntityId belt = s.floor();
    // the belt runs along its own X; it is turned a quarter around Y: along -Z in the world
    s.at<Transform>(belt).rotation = axisAngle({0, 1, 0}, 1.5707963f);
    s.surface(belt).velocity = {2, 0, 0};
    const EntityId crate = s.box({0, 0.5f, 0}, {1, 1, 1});
    s.body(crate, 10);
    s.run(3);
    CHECK_NEAR(s.at<RigidBody>(crate).velocity.z, -2, 0.05);
    CHECK_NEAR(s.at<RigidBody>(crate).velocity.x, 0, 0.05);
    s.at<PhysicsSurface>(belt).velocity = {};  // switched off
    s.run(3);
    CHECK(length(s.at<RigidBody>(crate).velocity) < 0.02f && s.state(crate).sleeping);
    s.at<PhysicsSurface>(belt).velocity = {-1, 0, 0};  // on again under a sleeping crate
    s.run(2);
    CHECK_NEAR(s.at<RigidBody>(crate).velocity.z, 1, 0.05);

    // a turntable: carried around its origin
    Scene t;
    const EntityId table = t.box({3, -0.5f, 0}, {20, 1, 20});
    t.surface(table).spin = {0, 1, 0};
    t.at<PhysicsSurface>(table).friction = 1.0f;
    const EntityId cup = t.box({5, 0.25f, 0}, {0.5f, 0.5f, 0.5f});
    t.body(cup, 1);
    t.run(1.5f);
    const Vec3 arm = t.position(cup) - Vec3{3, 0, 0};
    CHECK_NEAR(std::sqrt(arm.x * arm.x + arm.z * arm.z), 2, 0.3);
    CHECK(std::atan2(-arm.z, arm.x) > 1.0f && std::atan2(-arm.z, arm.x) < 1.6f);

    // characters: carried by the belt, the same on the server and in a client's prediction
    World world(registry());
    const EntityId ground = world.create();
    world.add<Transform>(ground)->position = {0, -0.5f, 0};
    world.add<Collider>(ground)->size = {100, 1, 100};
    world.get<Collider>(ground)->center = {};
    PhysicsSurface moving;
    moving.velocity = {3, 0, 0};
    moving.spin = {0, 0.2f, 0};
    *world.add<PhysicsSurface>(ground) = moving;
    const EntityId hero = addCharacter(world, {1, 0, 2});
    JoltPhysicsWorld server(PhysicsWorld::Role::Server), client(PhysicsWorld::Role::Client);
    server.sync(world, kDt);
    client.sync(world, kDt, nullptr, hero);
    const CharacterController& cc = *world.get<CharacterController>(hero);
    CharacterState a, b;
    for (int i = 0; i < 60; ++i) {
        a = server.moveCharacter(hero, cc, {}, kCommandDt);
        b = client.moveCharacter(hero, cc, {}, kCommandDt);
    }
    CHECK(a.position.x > 3.0f && a.grounded);
    CHECK_NEAR(length(a.position - b.position), 0, 1e-5);
}

void testOneWay() {
    Scene s;
    s.floor();
    const EntityId platform = s.box({0, 3, 0}, {4, 0.3f, 4});  // top at 3.15
    s.surface(platform).oneWay = {0, 1, 0};
    // thrown up through it: lands on top, and stays
    const EntityId ball = s.ball({0, 0.5f, 0}, 0.25f), crate = s.box({1.2f, 0.6f, 0}, {0.6f, 0.6f, 0.6f});
    const EntityId slow = s.box({-1.2f, 0.6f, 0}, {0.6f, 0.6f, 0.6f});
    s.body(ball, 1).velocity = {0, 10, 0};
    s.body(crate, 5).velocity = {0, 10, 0};
    s.body(slow, 5).velocity = {0, 6.8f, 0};  // reaches into the platform, not above it: falls back down
    float highest = 0;
    for (int i = 0; i < 90; ++i) {
        s.tick();
        highest = std::max(highest, s.position(ball).y);
    }
    CHECK(highest > 4.0f);
    CHECK_NEAR(s.position(ball).y, 3.4, 0.05);
    CHECK_NEAR(s.position(crate).y, 3.45, 0.05);
    CHECK_NEAR(s.position(slow).y, 0.3, 0.05);
    // a heavy load presses it down, it still holds
    const EntityId heavy = s.box({-1.2f, 4.5f, -0.9f}, {1, 1, 1});
    s.body(heavy, 500);
    s.run(4);
    CHECK_NEAR(s.position(crate).y, 3.45, 0.08);
    CHECK_NEAR(s.position(heavy).y, 3.65, 0.05);
    // fast, from above: a step moves it far into the platform
    const EntityId fast = s.box({0, 30, 1.2f}, {0.6f, 0.6f, 0.6f});
    s.body(fast, 5).velocity = {0, -5, 0};
    s.run(3);
    CHECK_NEAR(s.position(fast).y, 3.45, 0.06);
    const EntityId swept = s.ball({0, 30, -1.2f}, 0.1f);
    s.body(swept, 1).velocity = {0, -100, 0};
    s.at<RigidBody>(swept).continuous = 1;
    s.run(2);
    CHECK_NEAR(s.position(swept).y, 3.25, 0.05);
    // from the side: through
    const EntityId side = s.ball({-6, 3, 1.5f}, 0.1f);
    s.body(side, 1).velocity = {20, 0, 0};
    s.at<RigidBody>(side).gravityScale = 0;
    s.run(1);
    CHECK(s.position(side).x > 5.0f);

    // solid again: nothing gets through any more
    s.at<PhysicsSurface>(platform).oneWay = {};
    const EntityId late = s.ball({0, 1, -1.7f}, 0.1f);
    s.body(late, 1).velocity = {0, 10, 0};
    for (int i = 0; i < 30; ++i) {
        s.tick();
        CHECK(s.position(late).y < 2.85f);
    }

    // a character jumps up through it and lands on it; a client predicts the same
    World world(registry());
    const auto add = [&](Vec3 position, Vec3 size) {
        const EntityId e = world.create();
        world.add<Transform>(e)->position = position;
        world.add<Collider>(e)->size = size;
        world.get<Collider>(e)->center = {};
        return e;
    };
    add({0, -0.5f, 0}, {50, 1, 50});
    const EntityId ledge = add({0, 2.4f, 0}, {4, 0.2f, 4});  // its underside is 0.5 m over the head, its top 2.5 m up
    *world.add<PhysicsSurface>(ledge) = PhysicsSurface{};
    world.get<PhysicsSurface>(ledge)->oneWay = {0, 1, 0};
    const EntityId hero = addCharacter(world, {0, 0, 0});
    world.get<CharacterController>(hero)->jumpSpeed = 8;
    JoltPhysicsWorld server(PhysicsWorld::Role::Server), client(PhysicsWorld::Role::Client);
    server.sync(world, kDt);
    client.sync(world, kDt, nullptr, hero);
    const CharacterController& cc = *world.get<CharacterController>(hero);
    CharacterState a, b;
    for (int i = 0; i < 180; ++i) {
        const MoveIntent intent{0, 0, i == 10};
        a = server.moveCharacter(hero, cc, intent, kCommandDt);
        b = client.moveCharacter(hero, cc, intent, kCommandDt);
        CHECK(length(a.position - b.position) < 1e-5f);
    }
    CHECK(a.grounded);
    CHECK_NEAR(a.position.y, 2.5, 0.05);
    for (int i = 0; i < 180; ++i) a = server.moveCharacter(hero, cc, {1, 0, false}, kCommandDt);  // walks on it, and off it
    CHECK(a.grounded);
    CHECK_NEAR(a.position.y, 0, 0.05);
}

// ---------------------------------------------------------------- collision events

void testCollisionEvents() {
    Scene s;
    const EntityId ground = s.floor();
    const EntityId crate = s.box({0, 5.5f, 0}, {1, 1, 1}), silent = s.box({10, 2, 0}, {1, 1, 1});
    s.body(crate, 10).reportContacts = 1;
    s.at<RigidBody>(crate).linearDamping = 0;
    s.body(silent, 10);
    std::vector<CollisionStarted> started;
    std::vector<CollisionEnded> ended;
    s.tick();
    s.world.events().subscribe<CollisionStarted>([&](const CollisionStarted& e) { started.push_back(e); }, "test");
    s.world.events().subscribe<CollisionEnded>([&](const CollisionEnded& e) { ended.push_back(e); }, "test");
    s.run(1.5f);
    CHECK(started.size() == 1 && ended.empty());
    if (!started.empty()) {
        const CollisionStarted& e = started[0];
        CHECK(e.entity == crate && e.other == ground);
        CHECK_NEAR(e.speed, 9.9, 0.4);  // sqrt(2 g 5)
        CHECK_NEAR(e.impulse, 99, 12);
        CHECK(e.normal.y > 0.99f && std::abs(e.point.y) < 0.35f);
    }
    s.run(5);  // asleep: still touching
    CHECK(s.state(crate).sleeping && started.size() == 1 && ended.empty());
    s.physics.setSleeping(crate, false);
    s.run(0.2f);
    CHECK(started.size() == 1 && ended.empty());
    s.at<RigidBody>(crate).velocity = {0, 5, 0};
    s.run(0.3f);
    CHECK(ended.size() == 1 && ended[0].entity == crate && ended[0].other == ground && !ended[0].gone);
    s.run(2);
    CHECK(started.size() == 2);

    // both ask: each gets its own; destroyed: gone
    started.clear();
    ended.clear();
    const EntityId second = s.box({0, 1.6f, 0}, {1, 1, 1});
    s.body(second, 5).reportContacts = 1;
    s.run(1);
    CHECK(started.size() == 2);
    if (started.size() == 2) {
        CHECK(started[0].entity == crate && started[0].other == second && started[0].normal.y < -0.99f);
        CHECK(started[1].entity == second && started[1].other == crate && started[1].normal.y > 0.99f);
    }
    s.world.destroy(second);
    s.tick();
    CHECK(ended.size() == 1 && ended[0].entity == crate && ended[0].other == second && ended[0].gone);

    // a kinematic body that game code moves into a wall
    started.clear();
    const EntityId wall = s.box({22, 1, 0}, {1, 2, 5}), hammer = s.box({20, 1.5f, 0}, {1, 1, 1});
    s.body(hammer).motion = static_cast<uint32_t>(BodyMotion::Kinematic);
    s.at<RigidBody>(hammer).reportContacts = 1;
    for (int i = 0; i < 30; ++i) {
        s.at<Transform>(hammer).position.x += 0.03f;
        s.tick();
    }
    CHECK(started.empty());
    for (int i = 0; i < 10; ++i) {
        s.at<Transform>(hammer).position.x += 0.03f;
        s.tick();
    }
    CHECK(started.size() == 1 && started[0].entity == hammer && started[0].other == wall);

    // a fast one that is swept
    started.clear();
    const EntityId bullet = s.ball({-20, 1, 20}, 0.05f), target = s.box({0.4f, 1, 20}, {0.1f, 2, 2});
    s.body(bullet, 0.1f).velocity = {150, 0, 0};
    s.at<RigidBody>(bullet).continuous = 1;
    s.at<RigidBody>(bullet).reportContacts = 1;
    s.run(0.3f);
    CHECK(!started.empty() && started[0].entity == bullet && started[0].other == target);
    if (!started.empty()) CHECK_NEAR(started[0].speed, 150, 3);

    // what a character is hit by
    started.clear();
    const EntityId hero = addCharacter(s.world, {40, 0, 0});
    const EntityId rock = s.ball({40, 4, 0}, 0.3f);
    s.body(rock, 5).reportContacts = 1;
    s.run(1);
    bool hit = false;
    for (const CollisionStarted& e : started) hit |= e.entity == rock && e.other == hero;
    CHECK(hit);
}

// ---------------------------------------------------------------- queries

void testQueries() {
    Scene s;
    const EntityId ground = s.floor();
    EntityId row[3];
    for (int i = 0; i < 3; ++i) row[i] = s.box({4.0f + 3.0f * static_cast<float>(2 - i), 1, 0}, {1, 2, 1});  // the last one is the nearest
    s.at<Collider>(row[1]).layer = 2;
    s.tick();
    RaycastHit hits[8];
    size_t n = s.physics.raycastAll({0, 1, 0}, {2, 0, 0}, 50, hits, 8);
    CHECK(n == 3 && hits[0].entity == row[2] && hits[1].entity == row[1] && hits[2].entity == row[0]);
    CHECK_NEAR(hits[0].distance, 3.5, 1e-3);
    CHECK_NEAR(hits[2].distance, 9.5, 1e-3);
    CHECK(hits[1].normal.x < -0.99f);
    CHECK(s.physics.raycastAll({0, 1, 0}, {1, 0, 0}, 50, hits, 2) == 2 && hits[1].entity == row[1]);  // room for the nearest two
    CHECK(s.physics.raycastAll({0, 1, 0}, {1, 0, 0}, 50, hits, 8, row[2], 1u << 0) == 1 && hits[0].entity == row[0]);
    CHECK(s.physics.raycastAll({0, 1, 0}, {1, 0, 0}, 5, hits, 8) == 1);
    // without an end, as games ask for it
    for (const float everything : {INFINITY, FLT_MAX}) {
        RaycastHit first;
        CHECK(s.physics.raycastAll({0, 1, 0}, {1, 0, 0}, everything, hits, 8) == n && hits[0].entity == row[2]);
        CHECK(s.physics.raycast({0, 1, 0}, {1, 0, 0}, everything, first) && first.entity == row[2]);
        CHECK_NEAR(first.distance, hits[0].distance, 1e-3);
        CHECK(s.physics.sphereCast({0, 1, 0}, 0.25f, {1, 0, 0}, everything, first) && first.entity == row[2]);
        CHECK(first.distance > 0.0f && first.distance < hits[0].distance);
    }
    CHECK(!s.physics.raycast({0, 1, 0}, {NAN, 0, 0}, 5, hits[0]) && !s.physics.raycast({0, 1, 0}, {1, 0, 0}, NAN, hits[0]));
    CHECK(s.physics.raycastAll({0, 1, 0}, {0, 0, 0}, 5, hits, 8) == 0 && s.physics.raycastAll({0, 1, 0}, {1, 0, 0}, 5, nullptr, 0) == 0);

    // a door-sized box moved along: its center stands where the entity's would
    Collider door;
    door.size = {0.2f, 2, 3};
    door.center = {0, 1, 0};
    n = s.physics.castCollider(door, {0, 0.05f, 0}, {}, {1, 0, 0}, 20, hits, 8);
    CHECK(n == 3 && hits[0].entity == row[2]);
    CHECK_NEAR(hits[0].distance, 3.4, 1e-2);
    CHECK(s.physics.castCollider(door, {0, 0.05f, 0}, {}, {1, 0, 0}, 20, hits, 1) == 1 && hits[0].entity == row[2]);
    // turned a quarter it is long the way it moves
    CHECK(s.physics.castCollider(door, {0, 0.05f, 0}, axisAngle({0, 1, 0}, 1.5707963f), {1, 0, 0}, 20, hits, 1) == 1);
    CHECK_NEAR(hits[0].distance, 2.0, 1e-2);
    // a character's capsule: does it fit here?
    Collider person;
    person.shape = static_cast<uint32_t>(ColliderShape::Capsule);
    person.radius = 0.4f;
    person.height = 1.8f;
    person.center = {0, 0.9f, 0};
    EntityId found[8];
    CHECK(s.physics.overlapCollider(person, {0, 0.05f, 0}, {}, found, 8) == 0);
    CHECK(s.physics.overlapCollider(person, {4.7f, 0.05f, 0}, {}, found, 8) == 1 && found[0] == row[2]);
    CHECK(s.physics.overlapCollider(person, {0, -0.2f, 0}, {}, found, 8) == 1 && found[0] == ground);
}

// Bodies of several colliders (Collider.body, docs/design/collider-shapes.md) with what a RigidBody and a PhysicsSurface say.
void testParts() {
    const auto part = [](Scene& s, EntityId body, Vec3 center, Vec3 size) {
        const EntityId e = s.world.create();
        Collider c;
        c.size = size;
        c.center = center;
        c.body = body;
        *s.world.add<Collider>(e) = c;
        return e;
    };
    {  // two pads of one floor, one of them ice: the same box stops on one and slides on the other
        Scene s;
        const EntityId floor = s.world.create();
        s.world.add<Transform>(floor);
        const EntityId rough = part(s, floor, {0, -0.5f, 0}, {40, 1, 10}), ice = part(s, floor, {0, -0.5f, 20}, {40, 1, 10});
        s.surface(rough).friction = 1.0f;
        PhysicsSurface& slippery = s.surface(ice);
        slippery.friction = 0.0f;
        slippery.frictionCombine = static_cast<uint32_t>(SurfaceCombine::Minimum);
        const EntityId a = s.box({0, 0.5f, 0}, {1, 1, 1}), b = s.box({0, 0.5f, 20}, {1, 1, 1});
        for (EntityId e : {a, b}) {
            s.body(e, 10.0f).friction = 0.6f;
            s.at<RigidBody>(e).velocity = {4, 0, 0};
        }
        s.run(2.0f);
        CHECK(s.position(a).x < 2.0f);
        CHECK_NEAR(s.position(b).x, 8.0f, 0.5f);
        // a belt under one part only
        s.surface(rough).velocity = {0, 0, 1};
        s.run(1.0f);
        CHECK(s.position(a).z > 0.5f);
        CHECK_NEAR(s.position(b).z, 20.0f, 0.05f);
        // every hit names the body and the part, also for a body without a collider of its own
        RaycastHit hits[4];
        const size_t n = s.physics.raycastAll({12, 5, 20}, {0, -1, 0}, 20.0f, hits, 4);
        CHECK(n == 1 && hits[0].entity == floor && hits[0].part == ice);
        Collider probe;
        probe.shape = static_cast<uint32_t>(ColliderShape::Cylinder);
        probe.radius = 0.5f, probe.height = 0.2f, probe.center = {};
        CHECK(s.physics.castCollider(probe, {12, 5, 0}, {}, {0, -1, 0}, 20.0f, hits, 4) == 1 && hits[0].entity == floor && hits[0].part == rough);
        CHECK_NEAR(hits[0].distance, 4.9f, 0.02f);
        // the last part left still answers for itself
        s.world.destroy(rough);
        s.tick();
        CHECK(s.physics.raycastAll({12, 5, 20}, {0, -1, 0}, 20.0f, hits, 4) == 1 && hits[0].entity == floor && hits[0].part == ice);
        CHECK(s.physics.raycastAll({12, 5, 0}, {0, -1, 0}, 20.0f, hits, 4) == 0);
    }
    {  // center of mass and mass follow the shapes; centerOfMass comes on top, and stays when a part is added or moved
        Scene s;
        const EntityId e = s.world.create();
        s.world.add<Transform>(e)->position = {0, 10, 0};
        RigidBody& rb = s.body(e, 8.0f);
        rb.gravityScale = 0.0f;
        rb.centerOfMass = {0, -1, 0};
        const EntityId left = part(s, e, {-1, 0, 0}, {1, 1, 1});
        part(s, e, {1, 0, 0}, {1, 1, 1});
        s.tick();
        BodyState state = s.state(e);
        CHECK_NEAR(state.mass, 8.0f, 1e-3f);
        CHECK_NEAR(length(state.centerOfMass - Vec3{0, 9, 0}), 0.0f, 1e-3f);
        s.at<RigidBody>(e).velocity = {0, 0, 3};
        s.tick();
        part(s, e, {4, 0, 0}, {1, 1, 1});  // a third of the volume at x = 4
        s.tick();
        state = s.state(e);
        CHECK_NEAR(state.mass, 8.0f, 1e-3f);
        CHECK_NEAR(state.centerOfMass.x, 4.0f / 3.0f, 1e-3f);
        CHECK_NEAR(state.centerOfMass.y, 9.0f, 1e-3f);
        CHECK_NEAR(state.velocity.z, 3.0f, 0.02f);
        s.at<Collider>(left).size = {2, 1, 1};  // resized in place
        s.tick();
        CHECK_NEAR(s.state(e).centerOfMass.x, (-2.0f + 1.0f + 4.0f) / 4.0f, 1e-3f);
        CHECK_NEAR(s.state(e).velocity.z, 3.0f, 0.02f);
    }
    {  // what slept on a static body wakes up when the part under it goes
        Scene s;
        const EntityId floor = s.floor(-5.0f);
        const EntityId shelf = part(s, floor, {0, 5.0f, 0}, {4, 1, 4});
        const EntityId e = s.box({0, 0.55f, 0}, {1, 1, 1});
        s.body(e, 5.0f);
        s.run(3.0f);
        CHECK(s.state(e).sleeping && s.position(e).y > -0.2f);
        s.world.destroy(shelf);
        s.run(2.0f);
        CHECK(s.position(e).y < -3.0f);
    }
}

void testSettings() {
    PhysicsSettings p;
    p.solverIterations = 20;
    p.positionIterations = 5;
    p.sleepTime = 0;
    p.sleepSpeed = 0.1f;
    p.bounceSpeed = 0.5f;
    p.defaultFriction = 0.7f;
    p.defaultRestitution = 0.1f;
    p.maxBodyPairs = 5000;
    p.maxContacts = 3000;
    PhysicsSettings q;
    q.read(p.write());
    CHECK(q.write() == p.write() && q.solverIterations == 20 && q.sleepTime == 0.0f && q.maxContacts == 3000);

    // more bodies at once than the temporary memory of a step holds
    Scene s;
    s.floor();
    for (int i = 0; i < 6000; ++i) s.body(s.box({static_cast<float>(i % 50) * 1.01f - 25, 0.5f + static_cast<float>(i / 2500), static_cast<float>(i / 50 % 50) * 1.01f - 25}, {1, 1, 1}));
    for (int i = 0; i < 5; ++i) s.tick();
    CHECK(s.physics.bodyCount() == 6001);
}

// The same scene at the origin and far away: bodies fall, slide, roll and join, a character walks slowly, rays hit. What
// happens relative to the scene's middle is the same to a fraction of a millimeter (docs/design/far-worlds.md).
void testFarFromOrigin() {
    struct Result {
        std::vector<Vec3> places;
        float distance = 0;
        Vec3 hit;
    };
    const auto play = [](const WorldPosition& middle) {
        Scene s;
        const auto place = [&](EntityId e) {
            auto& t = s.at<Transform>(e);
            t.position = middle + static_cast<Vec3>(t.position);
            return e;
        };
        place(s.floor());
        std::vector<EntityId> shown;
        shown.push_back(place(s.box({0, 4, 0}, {1, 1, 1})));
        s.body(shown.back(), 10);
        shown.push_back(place(s.box({5, 0.5f, 0}, {1, 1, 1})));
        s.body(shown.back(), 10).velocity = {3, 0, 1};
        shown.push_back(place(s.ball({-5, 0.5f, 0}, 0.5f)));
        s.body(shown.back(), 5).velocity = {0, 0, 0.3f};
        shown.push_back(place(s.box({0, 6, 8}, {0.5f, 0.5f, 0.5f})));  // a pendulum on a point of the world
        s.body(shown.back(), 5).velocity = {2, 0, 0};
        Joint joint;
        joint.anchor = {0, 2, 0};
        *s.world.add<Joint>(shown.back()) = joint;

        const EntityId walker = s.world.create();
        s.world.add<Transform>(walker)->position = middle + Vec3{0, 0, -10};
        s.world.add<CharacterController>(walker);
        s.tick();
        MoveIntent slow;
        slow.x = 0.05f;  // a quarter of a meter per second
        for (int i = 0; i < 90; ++i) {
            const CharacterState state = s.physics.moveCharacter(walker, s.at<CharacterController>(walker), slow, kDt);
            s.physics.writeCharacter(s.world, walker, state, {slow.x, 0, 0});
            s.tick();
        }
        Result r;
        for (EntityId e : shown) r.places.push_back(s.at<Transform>(e).position - middle);
        r.places.push_back(s.at<Transform>(walker).position - middle);
        RaycastHit hit;
        CHECK(s.physics.raycast(middle + Vec3{0.4f, 3, 0.3f}, {0.01f, -1, 0}, 10, hit));
        r.distance = hit.distance;
        r.hit = hit.point - middle;
        CHECK(s.physics.sphereCast(middle + Vec3{20, 3, 20}, 0.25f, {0, -1, 0}, 10, hit));
        CHECK_NEAR(hit.distance, 2.75, 1e-3);
        CHECK_NEAR((hit.point - middle).x, 20, 1e-3);
        return r;
    };
    const Result home = play({});
    CHECK(home.places.back().x > 0.3f);
    for (const Vec3 middle : {Vec3{100000, 0, -50000}, Vec3{1000000, 0, 2000000}, Vec3{-10000000, 0, 10000000}}) {
        const Result far = play(middle);
        float worst = 0;
        for (size_t i = 0; i < home.places.size(); ++i) worst = std::max(worst, length(far.places[i] - home.places[i]));
        std::printf("  %.0f km away: at most %.3f mm off\n", length(middle) / 1000.0f, worst * 1000.0f);
        CHECK(worst < 0.002f);
        CHECK_NEAR(far.distance, home.distance, 1e-3);
        CHECK(length(far.hit - home.hit) < 1e-3f);
    }
}

// ---------------------------------------------------------------- memory

// A drive over ground made of meshes, a new one ahead for one left behind: what is behind goes when the shapes take more than
// PhysicsSettings::shapeMemory, what bodies stand on never, and no shape in use is made twice.
void testShapeMemory() {
    namespace fs = std::filesystem;
    constexpr int kPieces = 60, kAhead = 6;
    constexpr uint32_t kCells = 64;
    const fs::path dir = fs::temp_directory_path() / ("me_shape_memory_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir / "Assets");
    uintmax_t fileBytes = 0;
    {
        AssetDatabase assets;
        CHECK(assets.open(dir));
        setActiveAssets(&assets);
        AssetManager& manager = AssetManager::instance();
        const auto idOf = [](int piece) { return 5000 + static_cast<uint64_t>(piece); };
        for (int p = 0; p < kPieces; ++p) {
            CollisionMesh m;
            for (uint32_t z = 0; z <= kCells; ++z)
                for (uint32_t x = 0; x <= kCells; ++x)
                    m.vertices.push_back({static_cast<float>(x), std::sin(static_cast<float>(x + z) * 0.2f + static_cast<float>(p)), static_cast<float>(z)});
            for (uint32_t z = 0; z < kCells; ++z)
                for (uint32_t x = 0; x < kCells; ++x) {
                    const uint32_t a = z * (kCells + 1) + x, b = a + 1, c = a + kCells + 1, d = c + 1;
                    for (const uint32_t i : {a, c, b, b, c, d}) m.indices.push_back(i);
                }
            std::string error;
            fs::create_directories(assets.importedPath(idOf(p), ".col").parent_path());
            CHECK(writeCollisionMesh(assets.importedPath(idOf(p), ".col"), m, &error));
            fileBytes += fs::file_size(assets.importedPath(idOf(p), ".col"));
        }
        const auto megabytes = [] {
            return perf::current(perf::metric("Physics: collision shapes", perf::Unit::Bytes, perf::Kind::Value, "Memory")) / 1048576.0;
        };
        double grown = 0.0;
        for (const uint32_t limit : {0u, 1u}) {
            manager.invalidateAll();
            PhysicsSettings settings;
            settings.shapeMemory = limit;
            Scene s(settings);
            const uint64_t loads = manager.stats().loads;
            std::vector<EntityId> ground;
            double most = 0.0;
            for (int p = 0; p < kPieces; ++p) {
                const EntityId e = s.box({64.0f * static_cast<float>(p), 0, 0}, {1, 1, 1});
                s.at<Collider>(e).shape = static_cast<uint32_t>(ColliderShape::Mesh);
                s.at<Collider>(e).mesh = idOf(p);
                ground.push_back(e);
                if (p >= kAhead) s.world.destroy(ground[static_cast<size_t>(p - kAhead)]);
                for (int t = 0; t < 64; ++t) s.tick();
                most = std::max(most, megabytes());
                RaycastHit hit;  // everything that is there still collides
                for (int q = std::max(0, p - kAhead + 1); q <= p; ++q) CHECK(s.physics.raycast({64.0f * static_cast<float>(q) + 30.3f, 20, 30.4f}, {0, -1, 0}, 40.0f, hit));
            }
            CHECK(manager.stats().loads - loads == kPieces);  // (none in use was dropped and read again)
            std::printf("  %d pieces of ground (%.1f MB of files), %d at a time, limit %u MB: shapes took up to %.2f MB, %.2f MB at the end\n", kPieces,
                        static_cast<double>(fileBytes) / 1048576.0, kAhead, limit, most, megabytes());
            if (limit == 0) grown = most;
            else CHECK(most < grown / 3.0);
            // the same place again: its shape is made again
            const EntityId back = s.box({0, 0, 0}, {1, 1, 1});
            s.at<Collider>(back).shape = static_cast<uint32_t>(ColliderShape::Mesh);
            s.at<Collider>(back).mesh = idOf(0);
            s.tick();
            RaycastHit hit;
            CHECK(s.physics.raycast({30.3f, 20, 30.4f}, {0, -1, 0}, 40.0f, hit) && hit.entity == back);
            CHECK(manager.stats().loads - loads == (limit == 0 ? kPieces : kPieces + 1));
        }
        manager.invalidateAll();
        setActiveAssets(nullptr);
    }
    PhysicsSettings p;  // (the limit is the process's)
    p.shapeMemory = 12;
    PhysicsSettings q;
    q.read(p.write());
    CHECK(q.shapeMemory == 12);
    JoltPhysicsWorld reset(PhysicsWorld::Role::Client, PhysicsSettings{});
    std::error_code ec;
    fs::remove_all(dir, ec);
}

}  // namespace

// Colliders of meshes that game code makes (me/assets/RuntimeMeshes.h): nothing until they are there, then their triangles.
void testRuntimeMeshes() {
    RuntimeMeshes& meshes = RuntimeMeshes::instance();
    const uint64_t owner = RuntimeMeshes::newOwner(), id = RuntimeMeshes::idOf("ground");
    const auto square = [](float y) {  // 20 x 20 m, facing up
        CollisionMesh m;
        m.vertices = {{-10, y, 10}, {10, y, 10}, {10, y, -10}, {-10, y, -10}};
        m.indices = {0, 1, 2, 0, 2, 3};
        return std::make_shared<const std::string>(collisionMeshBytes(m));
    };
    Scene s;
    const EntityId ground = s.world.create();
    s.world.add<Transform>(ground);
    Collider c;
    c.shape = static_cast<uint32_t>(ColliderShape::Mesh);
    c.mesh = id;
    *s.world.add<Collider>(ground) = c;
    const auto heightAt = [&](float x) {
        RaycastHit hit;
        return s.physics.raycast(WorldPosition(x, 50, 0), {0, -1, 0}, 100, hit) ? hit.point.y : -1000.0f;
    };
    s.tick();
    CHECK(heightAt(0.2f) == -1000.0f);  // no 1 m box in its place
    meshes.set(owner, "ground", nullptr, square(2.0f));
    s.tick();
    CHECK_NEAR(heightAt(7.0f), 2.0f, 1e-3);

    // a ball lies on it; the ground is replaced and the ball falls onto the new one
    const EntityId ball = s.world.create();
    Transform at;
    at.position = {1, 2.6f, 1};
    *s.world.add<Transform>(ball) = at;
    Collider round;
    round.shape = static_cast<uint32_t>(ColliderShape::Sphere);
    round.radius = 0.5f;
    round.center = {};
    *s.world.add<Collider>(ball) = round;
    s.world.add<RigidBody>(ball);
    for (int i = 0; i < 60; ++i) s.tick();
    CHECK_NEAR(s.world.get<Transform>(ball)->position.y, 2.5f, 0.05);
    meshes.set(owner, "ground", nullptr, square(-1.0f));
    for (int i = 0; i < 90; ++i) s.tick();
    CHECK_NEAR(s.world.get<Transform>(ball)->position.y, -0.5f, 0.05);
    CHECK_NEAR(heightAt(7.0f), -1.0f, 1e-3);

    // a part of a body that is not there yet: the body has its other shapes
    const EntityId part = s.world.create();
    s.world.add<Transform>(part);
    Collider later = c;
    later.mesh = RuntimeMeshes::idOf("later");
    later.body = ground;
    *s.world.add<Collider>(part) = later;
    s.tick();
    CHECK_NEAR(heightAt(7.0f), -1.0f, 1e-3);
    meshes.set(owner, "later", nullptr, square(4.0f));
    s.tick();
    CHECK_NEAR(heightAt(7.0f), 4.0f, 1e-3);
    s.world.destroy(part);

    // removed: gone, and queries with it hit nothing
    meshes.removeAll(owner);
    s.tick();
    CHECK(heightAt(0.2f) == -1000.0f);
    EntityId found[4];
    CHECK(s.physics.overlapCollider(c, {}, Quat{}, found, 4) == 0);
}

int main(int argc, char** argv) {
    std::string_view only;
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string_view(argv[i]) == "--only") only = argv[i + 1];
    struct Test {
        const char* name;
        void (*run)();
    };
    const Test tests[] = {
        {"continuous collision detection", testContinuous},
        {"locked axes", testLockedAxes},
        {"mass, center of mass, inertia", testMassAndCenter},
        {"forces, impulses, speeds, explosions", testPushes},
        {"sleep", testSleep},
        {"friction and bounce of surfaces", testFriction},
        {"belts and turntables", testMovingSurfaces},
        {"one-way platforms", testOneWay},
        {"collision events", testCollisionEvents},
        {"queries that return every hit", testQueries},
        {"bodies of several colliders", testParts},
        {"meshes made by game code", testRuntimeMeshes},
        {"settings", testSettings},
        {"far from the origin", testFarFromOrigin},
        {"memory of shapes made from models", testShapeMemory},
    };
    for (const Test& test : tests) {
        if (!only.empty() && std::string_view(test.name).find(only) == std::string_view::npos) continue;
        const int before = g_failures;
        test.run();
        std::printf("%s %s\n", g_failures == before ? "ok    " : "FAILED", test.name);
        std::fflush(stdout);
    }
    std::printf(g_failures ? "%d checks failed\n" : "all physics tests passed\n", g_failures);
    return g_failures ? 1 : 0;
}
