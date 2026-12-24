// Vehicles (docs/design/vehicles.md): the simulation on its own, then driving over a simulated network.
//   vehicle_tests [--only TEXT]
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "VehicleNet.h"
#include "me/core/Log.h"
#include "me/netcode/NetComponents.h"
#include "me/packages/Package.h"
#include "me/physics/JoltPhysics.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/replication/ServerHost.h"
#include "me/runtime/PlaySession.h"
#include "me/world/Builtins.h"

using namespace me;

static int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)

constexpr float kTick = 1.0f / 20.0f;
constexpr float kPi = 3.14159265f;

static EntityId addBox(World& w, Vec3 at, Vec3 size, BodyMotion motion, float mass = 0.0f) {
    const EntityId e = w.create();
    w.add<Transform>(e)->position = at;
    Collider c;
    c.size = size;
    c.center = {0, size.y * 0.5f, 0};
    *w.add<Collider>(e) = c;
    if (motion != BodyMotion::Static) {
        RigidBody rb;
        rb.motion = static_cast<uint32_t>(motion);
        rb.mass = mass;
        *w.add<RigidBody>(e) = rb;
    }
    return e;
}

struct Car {
    EntityId body = kInvalidEntity;
    EntityId wheels[4] = {};  // front left, front right, rear left, rear right
    EntityId riders[2] = {};  // attached to the body, to the first of them
};

// A car whose origin is on the ground, forward -Z; its wheels are attached entities.
static Car addCar(World& w, Vec3 at, float mass = 1400.0f, const std::function<void(Vehicle&)>& edit = {}, float yaw = 0.0f) {
    Car car;
    car.body = w.create();
    Transform* t = w.add<Transform>(car.body);
    t->position = at;
    t->rotation = quatFromYawPitchRoll(yaw);
    Collider c;
    c.size = {1.8f, 0.5f, 4.0f};
    c.center = {0, 0.55f, 0};
    *w.add<Collider>(car.body) = c;
    RigidBody rb;
    rb.motion = static_cast<uint32_t>(BodyMotion::Dynamic);
    rb.mass = mass;
    *w.add<RigidBody>(car.body) = rb;
    Vehicle v;
    if (edit) edit(v);
    *w.add<Vehicle>(car.body) = v;
    for (int i = 0; i < 4; ++i) {
        const bool front = i < 2;
        const EntityId e = car.wheels[i] = w.create();
        *w.add<Transform>(e) = Transform{};
        Attachment a;
        a.parent = car.body;
        a.localPosition = {i % 2 == 0 ? -0.8f : 0.8f, 0.35f, front ? -1.35f : 1.35f};
        *w.add<Attachment>(e) = a;
        VehicleWheel wheel;
        wheel.maxSteer = front ? 0.6f : 0.0f;
        wheel.drive = front ? 0.0f : 1.0f;
        wheel.handbrakeTorque = front ? 0.0f : 4000.0f;
        *w.add<VehicleWheel>(e) = wheel;
    }
    // something on it, and something on that
    EntityId parent = car.body;
    for (EntityId& e : car.riders) {
        e = w.create();
        *w.add<Transform>(e) = Transform{};
        Attachment a;
        a.parent = parent;
        a.localPosition = {0, 1, 0};
        *w.add<Attachment>(e) = a;
        parent = e;
    }
    return car;
}

// A motorcycle (240 kg) or a tracked vehicle (4 t, five wheels a side): the first four wheels are in `wheels`.
static Car addOther(World& w, Vec3 at, VehicleKind kind, const std::function<void(Vehicle&)>& edit = {}) {
    const bool bike = kind == VehicleKind::Motorcycle;
    Car out;
    out.body = w.create();
    w.add<Transform>(out.body)->position = at;
    Collider c;
    c.size = bike ? Vec3{0.4f, 0.6f, 0.8f} : Vec3{2.4f, 0.8f, 5.0f};
    c.center = {0, bike ? 0.6f : 0.9f, 0};
    *w.add<Collider>(out.body) = c;
    RigidBody rb;
    rb.motion = static_cast<uint32_t>(BodyMotion::Dynamic);
    rb.mass = bike ? 240.0f : 4000.0f;
    *w.add<RigidBody>(out.body) = rb;
    Vehicle v = vehicleOf(kind);
    if (edit) edit(v);
    *w.add<Vehicle>(out.body) = v;
    const int count = bike ? 2 : 10;
    for (int i = 0; i < count; ++i) {
        const EntityId e = w.create();
        if (i < 4) out.wheels[i] = e;
        *w.add<Transform>(e) = Transform{};
        Attachment a;
        a.parent = out.body;
        VehicleWheel wheel;
        if (bike) {
            a.localPosition = {0, 0.31f, i == 0 ? -0.7f : 0.7f};
            wheel.radius = 0.31f, wheel.width = 0.1f, wheel.springFrequency = 2.0f;
            wheel.maxSteer = i == 0 ? 0.52f : 0.0f;
            wheel.drive = i == 0 ? 0.0f : 1.0f;
            wheel.brakeTorque = i == 0 ? 500.0f : 250.0f;
        } else {
            a.localPosition = {i % 2 == 0 ? -1.2f : 1.2f, 0.35f, -2.0f + static_cast<float>(i / 2)};
            wheel.width = 0.4f, wheel.antiRoll = 0.0f;
        }
        *w.add<Attachment>(e) = a;
        *w.add<VehicleWheel>(e) = wheel;
    }
    return out;
}

// A world with a server's physics and a large ground.
struct Sim {
    ComponentRegistry registry;
    std::unique_ptr<World> world;
    std::unique_ptr<JoltPhysicsWorld> physics;
    explicit Sim(PhysicsSettings settings = {}) {
        registerBuiltins(registry);
        registerPhysicsComponents(registry);
        registry.finalize();
        world = std::make_unique<World>(registry);
        physics = std::make_unique<JoltPhysicsWorld>(PhysicsWorld::Role::Server, settings);
        addBox(*world, {0, -1, 0}, {2000, 1, 2000}, BodyMotion::Static);
    }
    void run(float seconds, float dt = kTick) {
        for (int i = 0; i < static_cast<int>(seconds / dt + 0.5f); ++i) {
            physics->sync(*world, dt);
            physics->step(*world, dt);
        }
    }
    Transform& at(EntityId e) { return *world->get<Transform>(e); }
    Vehicle& drive(const Car& c) { return *world->get<Vehicle>(c.body); }
    VehicleState& state(const Car& c) { return *world->get<VehicleState>(c.body); }
    VehicleWheel& wheel(const Car& c, int i) { return *world->get<VehicleWheel>(c.wheels[i]); }
};

static void testRest() {
    // Whatever it weighs and however soft its springs are, it stands where it was modeled.
    for (const float mass : {600.0f, 1400.0f, 20000.0f})
        for (const float hz : {1.0f, 1.6f, 4.0f}) {
            Sim s;
            const Car car = addCar(*s.world, {0, 0, 0}, mass);
            for (int i = 0; i < 4; ++i) s.wheel(car, i).springFrequency = hz;
            s.run(3.0f);
            CHECK(s.physics->vehicleCount() == 1);
            CHECK(std::abs(s.at(car.body).position.y) < 0.02f);
            CHECK(rotate(s.at(car.body).rotation, Vec3{0, 1, 0}).y > 0.9999f);
            for (int i = 0; i < 4; ++i) CHECK(s.wheel(car, i).grounded && std::abs(s.wheel(car, i).lift) < 0.02f);
            if (std::abs(s.at(car.body).position.y) >= 0.02f) std::printf("  %g kg, %g Hz: %.3f m\n", mass, hz, s.at(car.body).position.y);
        }
    // Parked, it sleeps and does not roll away; dropped from 1 m it lands on its springs.
    Sim s;
    const Car car = addCar(*s.world, {0, 1, 0});
    s.run(6.0f);
    const Vec3 before = s.at(car.body).position;
    s.run(5.0f);
    CHECK(std::sqrt(distanceSq(before, s.at(car.body).position)) < 1e-4f);
    CHECK(std::abs(before.y) < 0.02f);
}

static void testDriving() {
    Sim s;
    const Car car = addCar(*s.world, {0, 0, 0});
    s.run(1.0f);
    s.drive(car).throttle = 1.0f;
    int32_t top = 0;
    for (int i = 0; i < 8; ++i) {
        s.run(1.0f);
        top = std::max(top, s.state(car).gear);
    }
    const float fast = s.state(car).speed;
    std::printf("  after 8 s: %.1f m/s, gear %d, %.0f %% of the revs, %.1f m, %.2f m to the side\n", fast, s.state(car).gear, s.state(car).rpm * 100.0f, -s.at(car.body).position.z,
                s.at(car.body).position.x);
    CHECK(fast > 15.0f && s.at(car.body).position.z < -50.0f && std::abs(s.at(car.body).position.x) < 0.5f);
    CHECK(top >= 3);
    CHECK(s.state(car).throttle == 1.0f && s.state(car).rpm > 0.2f);
    CHECK(std::abs(s.wheel(car, 0).spin) > 0.0f);

    // brakes
    s.drive(car).throttle = 0.0f;
    s.drive(car).brake = 1.0f;
    const float from = s.at(car.body).position.z;
    float seconds = 0.0f;
    while (std::abs(s.state(car).speed) > 0.2f && seconds < 15.0f) s.run(kTick), seconds += kTick;
    std::printf("  braked from %.1f m/s in %.1f s, %.1f m\n", fast, seconds, from - s.at(car.body).position.z);
    CHECK(seconds < 6.0f);

    // backwards, then gas brakes first and drives on forwards
    s.drive(car).brake = 0.0f;
    s.drive(car).throttle = -1.0f;
    s.run(3.0f);
    CHECK(s.state(car).speed < -3.0f && s.state(car).gear == -1);
    s.drive(car).throttle = 1.0f;
    s.run(kTick);
    CHECK(s.state(car).brake == 1.0f);
    s.run(4.0f);
    CHECK(s.state(car).speed > 3.0f && s.state(car).gear >= 1);

    // steering right goes to the right (+X when driving to -Z), the front wheels turn, and only they
    Sim turn;
    const Car c2 = addCar(*turn.world, {0, 0, 0});
    turn.run(0.5f);
    turn.drive(c2).throttle = 0.5f;
    turn.run(2.0f);
    turn.drive(c2).steer = 1.0f;
    turn.run(0.5f);
    CHECK(turn.wheel(c2, 0).steerAngle > 0.2f && turn.wheel(c2, 1).steerAngle > 0.2f && turn.wheel(c2, 2).steerAngle == 0.0f);
    turn.run(1.0f);
    CHECK(turn.at(c2.body).position.x > 0.5f);
    CHECK(rotate(turn.at(c2.body).rotation, Vec3{0, 0, -1}).x > 0.3f);
    CHECK(rotate(turn.at(c2.body).rotation, Vec3{0, 1, 0}).y > 0.95f);  // it leans, it does not fall over
    CHECK(std::abs(turn.state(c2).steer - 1.0f) < 0.01f);

    // the handbrake locks the rear wheels: they slide
    Sim hand;
    const Car c3 = addCar(*hand.world, {0, 0, 0});
    hand.run(0.5f);
    hand.drive(c3).throttle = 1.0f;
    hand.run(5.0f);
    hand.drive(c3).throttle = 0.0f;
    hand.drive(c3).handbrake = 1.0f;
    hand.run(0.5f);
    CHECK(hand.wheel(c3, 2).slip < -0.9f && hand.wheel(c3, 0).slip > -0.3f);
}

static void testKinds() {
    // Manual gears: no torque in neutral, first gear drives, reverse goes back; the clutch pedal cuts the torque.
    Sim s;
    const Car car = addCar(*s.world, {0, 0, 0}, 1400.0f, [](Vehicle& v) { v.manualGears = 1; });
    s.run(1.0f);
    s.drive(car).throttle = 1.0f;
    s.run(1.0f);
    CHECK(std::abs(s.state(car).speed) < 0.1f && s.state(car).gear == 0 && s.state(car).rpm > 0.9f);
    s.drive(car).gear = 1;
    s.run(2.0f);
    CHECK(s.state(car).speed > 3.0f && s.state(car).gear == 1);
    const float speed = s.state(car).speed;
    s.drive(car).clutch = 1.0f;
    s.run(1.0f);
    CHECK(s.state(car).speed < speed + 0.3f);
    s.drive(car).clutch = 0.0f;
    s.drive(car).throttle = 0.0f;
    s.drive(car).brake = 1.0f;
    s.run(4.0f);
    s.drive(car).brake = 0.0f;
    s.drive(car).gear = -1;
    s.drive(car).throttle = 1.0f;
    s.run(2.0f);
    CHECK(s.state(car).speed < -2.0f);

    // Gears given one by one.
    Sim g;
    const Car own = addCar(*g.world, {0, 0, 0}, 1400.0f, [](Vehicle& v) {
        v.manualGears = 1;
        std::snprintf(v.gearRatios, sizeof(v.gearRatios), "3.5, 2 1.2");
        v.gear = 9;
    });
    g.run(0.5f);
    CHECK(g.state(own).gear == 3);

    // The engine is off: gas does nothing. Changed while it drives, the rest goes on as it was.
    Sim off;
    const Car dead = addCar(*off.world, {0, 0, 0}, 1400.0f, [](Vehicle& v) { v.engineOn = 0; });
    off.drive(dead).throttle = 1.0f;
    off.run(2.0f);
    CHECK(std::abs(off.state(dead).speed) < 0.05f);
    off.drive(dead).engineOn = 1;
    off.run(3.0f);
    const float before = off.state(dead).speed;
    const int32_t gear = off.state(dead).gear;
    CHECK(before > 8.0f);
    off.drive(dead).maxTorque = 520.0f;  // tuned: the constraint is made again
    off.run(kTick);
    CHECK(std::abs(off.state(dead).speed - before) < 1.0f && off.state(dead).gear == gear);

    // A trailer: no driven wheel, two wheels. It rolls when pushed and stays when not.
    Sim t;
    const EntityId trailer = addBox(*t.world, {0, 0.3f, 0}, {1.5f, 0.5f, 2.5f}, BodyMotion::Dynamic, 500.0f);
    *t.world->add<Vehicle>(trailer) = Vehicle{};
    for (const float x : {-0.9f, 0.9f}) {
        const EntityId e = t.world->create();
        VehicleWheel w;
        w.vehicle = trailer;
        w.position = {x, 0.0f, 0.1f};
        *t.world->add<VehicleWheel>(e) = w;
    }
    t.run(1.0f);
    CHECK(t.physics->hasVehicle(trailer));
    const float rest = t.at(trailer).position.z;
    t.physics->addImpulse(trailer, {0, 0, -1500.0f});
    t.run(1.0f);
    CHECK(t.at(trailer).position.z < rest - 1.0f);

    // Whatever a game writes, the simulation goes on with real numbers.
    Sim bad;
    const Car nan = addCar(*bad.world, {0, 0, 0}, 1400.0f, [](Vehicle& v) {
        v.maxRpm = 0.0f;
        v.minRpm = -5.0f;
        v.peakRpm = std::numeric_limits<float>::quiet_NaN();
        v.gears = 0;
        v.shiftUpRpm = 0.0f;
        v.shiftDownRpm = 1.0e30f;
        v.wheelSlipRatio = 0.5f;
        v.axleSlipRatio = 0.0f;
        v.engineInertia = 0.0f;
        v.clutchTime = 0.0f;
        v.finalDrive = std::numeric_limits<float>::infinity();
        v.throttle = std::numeric_limits<float>::quiet_NaN();
    });
    for (int i = 0; i < 4; ++i) {
        VehicleWheel& w = bad.wheel(nan, i);
        w.radius = i == 0 ? 0.0f : 0.3f;
        w.width = -1.0f;
        w.springFrequency = i == 1 ? 0.0f : 2.0f;
        w.travelUp = i == 2 ? std::numeric_limits<float>::infinity() : 0.0f;
        w.travelDown = 0.0f;
        w.antiRoll = std::numeric_limits<float>::quiet_NaN();
    }
    bad.run(1.0f);
    bad.drive(nan).throttle = 1.0f;
    bad.run(2.0f);
    CHECK(std::isfinite(bad.at(nan.body).position.x) && std::isfinite(bad.at(nan.body).position.y) && std::isfinite(bad.state(nan).rpm));

    // Wheels taken away and the vehicle removed while it drives.
    Sim gone;
    const Car leaving = addCar(*gone.world, {0, 0, 0});
    gone.drive(leaving).throttle = 1.0f;
    gone.run(1.0f);
    gone.world->destroy(leaving.wheels[3]);
    gone.run(0.5f);
    CHECK(gone.physics->vehicleCount() == 1);
    gone.world->destroy(leaving.body);
    gone.run(0.5f);
    CHECK(gone.physics->vehicleCount() == 0);
}

// The body's colliders change while it drives (a load on the back, then it falls off): it goes on at its speed and in
// its gear, and stands on its wheels with the new weight distribution.
static void testLoad() {
    std::printf("vehicles: a load on and off\n");
    Sim s;
    const Car car = addCar(*s.world, {0, 0, 0});
    s.run(0.5f);
    s.drive(car).throttle = 1.0f;
    s.run(5.0f);
    const float speed = s.state(car).speed, rpm = s.state(car).rpm, spin = s.wheel(car, 2).spin;
    const int gear = s.state(car).gear;
    CHECK(speed > 10.0f && gear > 1);
    const EntityId load = s.world->create();
    *s.world->add<Transform>(load) = Transform{};
    Attachment a;
    a.parent = car.body;
    a.localPosition = {0, 1.1f, 1.4f};
    *s.world->add<Attachment>(load) = a;
    Collider c;
    c.size = {1.6f, 0.6f, 1.0f};
    c.body = car.body;
    *s.world->add<Collider>(load) = c;
    s.run(kTick);
    CHECK(s.physics->vehicleCount() == 1);
    CHECK(std::abs(s.state(car).speed - speed) < 1.0f && s.state(car).gear == gear && std::abs(s.state(car).rpm - rpm) < 0.15f);
    CHECK(s.wheel(car, 2).spin != spin);
    s.run(1.0f);
    CHECK(s.state(car).speed > speed && std::abs(s.at(car.body).position.y) < 0.15f);
    s.world->destroy(load);
    s.run(kTick);
    CHECK(s.state(car).speed > speed && s.state(car).gear >= gear);
    s.drive(car).throttle = 0.0f;
    s.drive(car).brake = 1.0f;
    s.run(8.0f);
    CHECK(std::abs(s.state(car).speed) < 0.05f && std::abs(s.at(car.body).position.y) < 0.02f);
}

static float leanOf(Sim& s, EntityId e) {  // to the right, radians
    const Quat q = s.at(e).rotation;
    return std::asin(std::clamp(-rotate(q, Vec3{1, 0, 0}).y, -1.0f, 1.0f));
}

static void testMotorcycle() {
    Sim s;
    const Car bike = addOther(*s.world, {0, 0, 0}, VehicleKind::Motorcycle);
    s.run(3.0f);  // it stands by itself
    CHECK(std::abs(leanOf(s, bike.body)) < 0.02f && std::abs(s.at(bike.body).position.y) < 0.03f);
    s.drive(bike).throttle = 1.0f;
    s.run(4.0f);
    const float fast = s.state(bike).speed;
    std::printf("  motorcycle after 4 s: %.1f m/s, gear %d, leans %.3f rad, %.2f m to the side\n", fast, s.state(bike).gear, leanOf(s, bike.body), s.at(bike.body).position.x);
    CHECK(fast > 10.0f && std::abs(leanOf(s, bike.body)) < 0.05f && std::abs(s.at(bike.body).position.x) < 0.5f);
    s.drive(bike).throttle = 0.2f;
    for (const float side : {1.0f, -1.0f}) {  // it leans into the bend, and goes there
        s.drive(bike).steer = 0.6f * side;
        s.run(1.5f);
        const float lean = leanOf(s, bike.body), turned = -s.world->get<RigidBody>(bike.body)->angularVelocity.y;
        std::printf("  bend: leans %.2f rad, turns %.2f rad/s, wheel at %.3f rad\n", lean, turned, s.wheel(bike, 0).steerAngle);
        CHECK(lean * side > 0.2f && lean * side < 0.95f);
        CHECK(turned * side > 0.1f && s.wheel(bike, 0).steerAngle * side > 0.01f);
    }
    s.drive(bike).steer = 0.0f;
    s.drive(bike).throttle = 0.0f;
    s.drive(bike).brake = 1.0f;
    s.run(5.0f);
    CHECK(std::abs(s.state(bike).speed) < 0.1f && std::abs(leanOf(s, bike.body)) < 0.05f);
    s.drive(bike).balance = 0;  // nobody holds it: a nudge and it falls over
    s.physics->push(bike.body, BodyPush::AngularImpulse, {0, 0, 30.0f});
    s.run(3.0f);
    CHECK(std::abs(leanOf(s, bike.body)) > 0.6f);
}

static void testTracks() {
    Sim s;
    const Car tank = addOther(*s.world, {0, 0, 0}, VehicleKind::Tracked);
    s.run(1.0f);
    CHECK(std::abs(s.at(tank.body).position.y) < 0.03f && s.physics->vehicleCount() == 1);
    // on the spot: to the right, without going anywhere, the tracks against each other
    s.drive(tank).steer = 1.0f;
    s.run(2.0f);
    const float turning = -s.world->get<RigidBody>(tank.body)->angularVelocity.y;
    const float left = s.wheel(tank, 0).spin, right = s.wheel(tank, 1).spin;
    s.run(0.1f);
    std::printf("  tracks on the spot: %.2f rad/s, moved %.2f m\n", turning, std::sqrt(distanceSq(s.at(tank.body).position, Vec3{})));
    CHECK(turning > 0.4f && turning < 2.5f && distanceSq(s.at(tank.body).position, Vec3{}) < 1.0f);
    CHECK((s.wheel(tank, 0).spin - left) * (s.wheel(tank, 1).spin - right) < 0.0f);
    s.drive(tank).steer = 0.0f;
    s.run(1.5f);
    CHECK(std::abs(s.world->get<RigidBody>(tank.body)->angularVelocity.y) < 0.05f);
    // straight on, then a bend to the left
    s.drive(tank).throttle = 1.0f;
    s.run(6.0f);
    const float fast = s.state(tank).speed;
    std::printf("  tracks after 6 s: %.1f m/s, gear %d\n", fast, s.state(tank).gear);
    CHECK(fast > 5.0f && s.state(tank).gear > 1);
    s.drive(tank).steer = -1.0f;
    s.run(1.0f);
    CHECK(s.world->get<RigidBody>(tank.body)->angularVelocity.y > 0.2f && s.state(tank).speed > 2.0f);
    CHECK(s.wheel(tank, 0).steerAngle == 0.0f);
    // brake, then backwards
    s.drive(tank).steer = 0.0f;
    s.drive(tank).throttle = 0.0f;
    s.drive(tank).handbrake = 1.0f;
    s.run(5.0f);
    CHECK(std::abs(s.state(tank).speed) < 0.1f);
    s.drive(tank).handbrake = 0.0f;
    s.drive(tank).throttle = -1.0f;
    s.run(3.0f);
    CHECK(s.state(tank).speed < -1.0f && s.state(tank).gear == -1);
}

static void testPedestrian() {
    // A person in the way does not stop a car, and wheels do not climb people.
    Sim s;
    const Car car = addCar(*s.world, {0, 0, 0});
    const EntityId person = s.world->create();
    s.world->add<Transform>(person)->position = {0.1f, 0, -30};
    *s.world->add<CharacterController>(person) = CharacterController{};
    s.run(0.5f);
    s.drive(car).throttle = 1.0f;
    float slowest = 1000.0f, highest = 0.0f, before = 0.0f;
    for (int i = 0; i < 100; ++i) {
        s.physics->sync(*s.world, kTick);
        const auto& cc = *s.world->get<CharacterController>(person);
        CharacterState state;
        for (int c = 0; c < 3; ++c) state = s.physics->moveCharacter(person, cc, MoveIntent{}, kCommandDt);
        s.physics->writeCharacter(*s.world, person, state, {});
        s.physics->step(*s.world, kTick);
        if (s.at(car.body).position.z < -25.0f) slowest = std::min(slowest, s.state(car).speed - before);
        highest = std::max(highest, s.at(car.body).position.y);
        before = s.state(car).speed;
    }
    CHECK(s.at(car.body).position.z < -40.0f);
    CHECK(slowest > -0.5f);  // never lost speed on them
    CHECK(highest < 0.1f);
}

static void testSnapshot() {
    // Prediction goes back and simulates again: exactly the same must come out.
    Sim s;
    const Car car = addCar(*s.world, {0, 0, 0});
    s.run(0.5f);
    s.drive(car).throttle = 1.0f;
    s.drive(car).steer = 0.3f;
    s.run(2.0f);
    VehicleSnapshot start, first, second;
    CHECK(s.physics->vehicleSnapshot(car.body, start) && start.wheelSpeed.size() == 4 && !start.solver.empty());
    s.run(1.0f, 1.0f / 60.0f);
    CHECK(s.physics->vehicleSnapshot(car.body, first));
    s.physics->setVehicleSnapshot(car.body, start);
    s.at(car.body).position = start.position;  // (or the next sync would see a teleport)
    s.at(car.body).rotation = start.rotation;
    s.physics->sync(*s.world, 0.0f);
    s.physics->setVehicleSnapshot(car.body, start);
    s.run(1.0f, 1.0f / 60.0f);
    CHECK(s.physics->vehicleSnapshot(car.body, second));
    const float d = std::sqrt(distanceSq(first.position, second.position));
    std::printf("  again after going back 1 s: %.6f m apart, gear %d / %d, %.2f / %.2f rpm\n", d, first.gear, second.gear, first.rpm, second.rpm);
    CHECK(d < 0.001f && first.gear == second.gear && std::abs(first.rpm - second.rpm) < 1.0f);

    // what travels to the driver
    BitWriter w;
    writeVehicleState(w, first);
    std::printf("  state for the driver: %zu bytes\n", w.byteCount());
    BitReader r(w.bytes());
    VehicleSnapshot read;
    CHECK(readVehicleState(r, read) && read.gear == first.gear && read.rpm == first.rpm && read.wheelSpeed == first.wheelSpeed);
    CHECK(distanceSq(read.position, first.position) == 0.0f && std::abs(read.rotation.y - first.rotation.y) < 1e-4f);
    BitReader broken(w.bytes().subspan(0, w.byteCount() / 2));
    CHECK(!readVehicleState(broken, read));
    // a number of wheels no message has room for (times 32 bits it even wraps around to 0)
    VehicleSnapshot none = first;
    none.wheelSpeed.clear();
    none.lean = {};
    BitWriter whole, zero, wrong;
    writeVehicleState(whole, none);
    zero.writeVarUInt(0);
    BitReader copy(whole.bytes());
    for (size_t left = whole.bitCount() - 1 - zero.bitCount(); left > 0; --left) wrong.writeBits(copy.readBits(1), 1);  // all before the wheels
    wrong.writeVarUInt(uint64_t{1} << 59);
    wrong.writeBool(false);
    BitReader wheels(wrong.bytes());
    CHECK(!readVehicleState(wheels, read));

    VehicleControls c{0.3333f, -0.5f, 2.0f, 0.5f, 0.0f, 0};
    const VehicleControls once = roundControls(c);
    CHECK(roundControls(once) == once && once.brake == 1.0f && std::abs(once.throttle - 0.3333f) < 0.005f && roundControls({}) == VehicleControls{});
    c.gear = 7;
    CHECK(roundControls(c).gear == 7);
    c.throttle = std::numeric_limits<float>::quiet_NaN();
    CHECK(roundControls(c).throttle == 0.0f);
}

// ---------------------------------------------------------------- over the network

// Every player gets a car of their own; some crates and `parked` cars nobody drives.
class DriveModule final : public IGameModule {
public:
    int parked = 0;
    int crates = 0;
    VehicleKind kind = VehicleKind::Wheeled;
    const char* name() const override { return "vehicle-test"; }
    bool registerTypes(ComponentRegistry&, RpcRegistry&) override { return true; }
    class Server final : public IServerListener {
    public:
        Server(MapInstance& s, const DriveModule& m) : s_(s), m_(m) {}
        void onStart() override {
            World& w = s_.world();
            w.add<AlwaysRelevant>(addBox(w, {0, -1, 0}, {2000, 1, 2000}, BodyMotion::Static));
            for (int i = 0; i < m_.parked; ++i) others.push_back(addCar(w, {20.0f + 4.0f * static_cast<float>(i % 10), 0, 10.0f - 7.0f * static_cast<float>(i / 10)}));
            for (int i = 0; i < m_.crates; ++i) boxes.push_back(addBox(w, {0, static_cast<float>(i), -40}, {1, 1, 1}, BodyMotion::Dynamic, 50.0f));
        }
        void onClientConnected(ClientId c) override {
            World& w = s_.world();
            const Vec3 at{-10.0f * static_cast<float>(cars.size()), 0, 0};
            const Car car = m_.kind == VehicleKind::Wheeled ? addCar(w, at) : addOther(w, at, m_.kind);
            w.setOwner(car.body, c);
            s_.setViewer(c, car.body);
            cars[c] = car;
        }
        std::unordered_map<ClientId, Car> cars;
        std::vector<Car> others;
        std::vector<EntityId> boxes;

    private:
        MapInstance& s_;
        const DriveModule& m_;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override {
        auto l = std::make_unique<Server>(s, *this);
        server = l.get();
        return l;
    }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<IClientListener>(); }
    Server* server = nullptr;
};

struct Game {
    DriveModule module;
    PackageSet packages;
    std::unique_ptr<PlaySession> session;
    explicit Game(int clients, NetConditions network, int parked = 0, int crates = 0, const std::function<void(PlaySettings&)>& edit = {}, VehicleKind kind = VehicleKind::Wheeled) {
        module.kind = kind;
        module.parked = parked;
        module.crates = crates;
        PlaySettings ps;
        ps.clientCount = clients;
        ps.network = network;
        ps.seed = 11;
        if (edit) edit(ps);
        packages.load(ProjectSettings{}, kContextServer | kContextClient);
        session = std::make_unique<PlaySession>(module, ps, &packages);
        CHECK(session->start());
    }
    void run(float seconds, float frame = 1.0f / 60.0f) {
        for (int i = 0; i < static_cast<int>(seconds / frame + 0.5f); ++i) session->update(frame);
    }
    ClientHost& client(int i) { return session->client(i); }
    World& server() { return session->server().defaultInstance()->world(); }
    const Car& car(int i) { return module.server->cars.at(client(i).id()); }
    Vehicle& pedals(int i) { return *client(i).world().get<Vehicle>(car(i).body); }
    VehicleClient& driving(int i) { return *client(i).findSystem<VehicleClient>(); }
    Vec3 seen(int i, EntityId e) {
        Transform t;
        CHECK(client(i).sampleTransform(e, t));
        return t.position;
    }
};

static void testPrediction() {
    Game g(2, {.latencyMs = 80, .jitterMs = 15, .lossPercent = 5});
    g.run(2.0f);
    const EntityId car = g.car(0).body;
    CHECK(g.client(0).owns(car) && g.driving(0).predicts(car));
    if (!g.driving(0).predicts(car)) return;

    // The own car starts at once; the server has not heard of it yet.
    const Vec3 start = g.seen(0, car);
    g.pedals(0).throttle = 1.0f;
    g.run(0.15f);
    const float own = start.z - g.seen(0, car).z;
    const float there = start.z - g.server().get<Transform>(car)->position.z;
    std::printf("  0.15 s after the gas: %.3f m here, %.3f m on the server\n", own, there);
    CHECK(own > 0.01f && std::abs(there) < 0.002f);

    // Driving around on flat ground: the prediction agrees.
    float worst = 0.0f;
    Vec3 last = g.seen(0, car);
    for (int i = 0; i < 600; ++i) {
        Vehicle& v = g.pedals(0);
        v.steer = std::sin(static_cast<float>(i) * 0.02f) * 0.6f;
        v.throttle = i % 200 < 150 ? 0.8f : 0.0f;
        v.brake = i % 200 > 180 ? 0.5f : 0.0f;
        g.run(1.0f / 60.0f);
        const Vec3 now = g.seen(0, car);
        const float speed = std::abs(g.client(0).world().get<VehicleState>(car)->speed);
        worst = std::max(worst, std::sqrt(distanceSq(now, last)) - speed / 60.0f);  // a jump the speed does not explain
        last = now;
    }
    const VehicleClient::Stats& stats = g.driving(0).stats();
    std::printf("  10 s of driving: %llu answers agreed, %llu corrections (the last %.3f m, the largest %.3f m), %.1f steps wait, jumps < %.3f m\n",
                static_cast<unsigned long long>(stats.confirmed), static_cast<unsigned long long>(stats.corrections), stats.lastError, stats.largestError,
                stats.waiting, worst);
    CHECK(stats.confirmed > 150 && stats.corrections < 25);
    CHECK(stats.largestError < 0.5f);
    CHECK(worst < 0.1f);
    CHECK(stats.waiting > -3.0f && stats.waiting < 12.0f);

    // The other player sees it drive, with its wheels turning and steering, and the wheels stay on it.
    g.pedals(0) = Vehicle{};
    g.pedals(0).throttle = 0.5f;
    g.pedals(0).steer = 0.5f;
    g.run(1.0f);
    World& other = g.client(1).world();
    CHECK(!g.driving(1).predicts(car));
    for (int c = 0; c < 2; ++c)  // what it carries is on it, though nobody is told where that is
        for (int i = 0; i < 2; ++i) {
            const Transform& rider = *g.client(c).world().get<Transform>(g.car(0).riders[i]);
            CHECK(distanceSq(rider.position, g.seen(c, car) + Vec3{0, 1.0f + static_cast<float>(i), 0}) < 0.05f * 0.05f);
        }
    const float spin = other.get<VehicleWheel>(g.car(0).wheels[0])->spin;
    const Vec3 at = g.seen(1, car);
    g.run(0.1f);
    const auto& wheel = *other.get<VehicleWheel>(g.car(0).wheels[0]);
    const float rolled = std::abs(std::remainder(wheel.spin - spin, 2.0f * kPi)) * wheel.radius;
    const float moved = std::sqrt(distanceSq(at, g.seen(1, car)));
    std::printf("  seen by the other player: moved %.2f m, its wheel rolled %.2f m (whole turns not counted), turned %.2f rad\n", moved, rolled, wheel.steerAngle);
    CHECK(moved > 0.3f);
    CHECK(std::abs(other.get<VehicleState>(car)->speed - moved / 0.1f) < 1.5f);
    CHECK(std::abs(std::remainder((rolled - moved) / wheel.radius, 2.0f * kPi)) * wheel.radius < 0.35f || std::abs(rolled + moved - 2.0f * kPi * wheel.radius) < 0.35f);
    CHECK(wheel.steerAngle > 0.05f && wheel.grounded);
    CHECK(other.get<VehicleWheel>(g.car(0).wheels[2])->steerAngle == 0.0f);
    Transform hub, body;
    CHECK(g.client(1).sampleTransform(g.car(0).wheels[0], hub) && g.client(1).sampleTransform(car, body));
    const Vec3 local = rotate(conjugate(body.rotation), hub.position - body.position);
    CHECK(std::sqrt(distanceSq(local, Vec3{-0.8f, 0.35f, -1.35f})) < 0.16f);

    // Stop: everybody has it in the same place.
    g.pedals(0).throttle = g.pedals(0).steer = 0.0f;
    g.pedals(0).brake = 1.0f;
    g.run(5.0f);
    const Vec3 truth = g.server().get<Transform>(car)->position;
    std::printf("  stopped: %.4f m apart, %.4f m for the other player\n", std::sqrt(distanceSq(g.seen(0, car), truth)), std::sqrt(distanceSq(g.seen(1, car), truth)));
    CHECK(distanceSq(g.seen(0, car), truth) < 0.05f * 0.05f && distanceSq(g.seen(1, car), truth) < 0.05f * 0.05f);

    // Game code on the server moves it: the driver is there too.
    g.server().get<Transform>(car)->position = {50, 0.1f, 50};
    g.run(1.0f);
    CHECK(distanceSq(g.seen(0, car), g.server().get<Transform>(car)->position) < 0.1f * 0.1f);

    // The driver gets out with a foot on the gas: nobody drives it now.
    g.pedals(0).brake = 0.0f;
    g.pedals(0).throttle = 1.0f;
    g.run(1.0f);
    CHECK(g.server().get<Vehicle>(car)->throttle > 0.9f);
    g.server().setOwner(car, kNoClient);
    g.run(0.5f);
    CHECK(g.server().get<Vehicle>(car)->throttle == 0.0f && !g.driving(0).predicts(car));
    CHECK(distanceSq(g.seen(0, car), g.server().get<Transform>(car)->position) < 2.0f * 2.0f);
    // and the other player gets in
    g.server().setOwner(car, g.client(1).id());
    g.run(1.0f);
    CHECK(g.driving(1).predicts(car));
    g.client(1).world().get<Vehicle>(car)->throttle = -1.0f;
    g.run(3.0f);
    CHECK(g.client(1).world().get<VehicleState>(car)->speed < -1.0f);
}

// The other kinds are predicted as well: turning on the spot, leaning, bends, braking.
static void testKindsOnline() {
    for (const VehicleKind kind : {VehicleKind::Motorcycle, VehicleKind::Tracked}) {
        Game g(2, {.latencyMs = 80, .jitterMs = 15, .lossPercent = 5}, 0, 0, {}, kind);
        g.run(2.0f);
        const EntityId car = g.car(0).body;
        CHECK(g.driving(0).predicts(car));
        g.pedals(0).steer = kind == VehicleKind::Tracked ? 1.0f : 0.0f;
        g.run(1.0f);
        g.pedals(0).throttle = 1.0f;  // (the other player sees 120 m)
        g.pedals(0).steer = 0.0f;
        g.run(1.5f);
        g.pedals(0).throttle = 0.2f;
        for (const float steer : {0.5f, -0.5f, 0.0f}) {
            g.pedals(0).steer = steer;
            g.run(1.5f);
        }
        const auto& stats = g.driving(0).stats();
        std::printf("  %s: %llu answers agreed, %llu corrections (the largest %.3f m)\n", kind == VehicleKind::Tracked ? "tracks" : "motorcycle",
                    static_cast<unsigned long long>(stats.confirmed), static_cast<unsigned long long>(stats.corrections), stats.largestError);
        CHECK(stats.confirmed > 100 && stats.corrections < 25 && stats.largestError < 0.3f);
        g.pedals(0).steer = 0.5f;
        g.run(1.0f);
        const float turned = g.client(1).world().get<VehicleWheel>(g.car(0).wheels[0])->steerAngle, there = g.server().get<VehicleWheel>(g.car(0).wheels[0])->steerAngle;
        std::printf("  the other player sees its wheel at %.3f rad, the server %.3f\n", turned, there);
        CHECK(std::abs(turned - there) < 0.05f);
        g.pedals(0).throttle = g.pedals(0).steer = 0.0f;
        g.pedals(0).brake = 1.0f;
        g.run(6.0f);
        const Vec3 truth = g.server().get<Transform>(car)->position;
        CHECK(distanceSq(g.seen(0, car), truth) < 0.02f * 0.02f && distanceSq(g.seen(1, car), truth) < 0.02f * 0.02f);
    }
}

static void testCrates() {
    // Into a stack of crates at speed: they fly on the server; the driver goes through without being thrown back.
    Game g(1, {.latencyMs = 60, .jitterMs = 10, .lossPercent = 2}, 0, 5);
    g.run(2.0f);
    const EntityId car = g.car(0).body;
    CHECK(g.driving(0).predicts(car));
    g.pedals(0).throttle = 1.0f;
    float back = 0.0f, largest = 0.0f;
    float last = g.seen(0, car).z;
    for (int i = 0; i < 360; ++i) {
        g.run(1.0f / 60.0f);
        const float z = g.seen(0, car).z;
        back = std::max(back, z - last);
        largest = std::max(largest, last - z);
        last = z;
    }
    const auto& stats = g.driving(0).stats();
    std::printf("  through the crates: at %.1f m, %llu corrections (largest %.2f m), never more than %.3f m back, %.3f m on in a frame\n", -last,
                static_cast<unsigned long long>(stats.corrections), stats.largestError, back, largest);
    CHECK(last < -60.0f && back < 0.05f);
    CHECK(std::sqrt(distanceSq(g.server().get<Transform>(g.module.server->boxes[0])->position, Vec3{0, 0, -40})) > 1.0f);
    // what the client lent to its prediction is where the server has it
    g.pedals(0).throttle = 0.0f;
    g.pedals(0).brake = 1.0f;
    g.run(6.0f);
    for (EntityId e : g.module.server->boxes) CHECK(distanceSq(g.seen(0, e), g.server().get<Transform>(e)->position) < 0.05f * 0.05f);
}

static void testRates() {
    // Other tick and simulation rates, a slow computer, a game that is not predicted.
    struct Case {
        uint32_t tick;
        float frame;
        bool predict;
        float latency;
    };
    for (const Case& c : {Case{60, 1.0f / 60, true, 0}, Case{30, 1.0f / 144, true, 40}, Case{50, 1.0f / 60, true, 40}, Case{20, 1.0f / 25, true, 80}, Case{20, 1.0f / 60, false, 80}}) {
        Game g(1, {.latencyMs = c.latency}, 0, 0, [&](PlaySettings& ps) {
            ps.server.tickRate = c.tick;
            ps.client.predictCharacter = c.predict;
        });
        g.run(2.0f, c.frame);
        const EntityId car = g.car(0).body;
        CHECK(g.driving(0).predicts(car) == c.predict);
        g.pedals(0).throttle = 1.0f;
        g.run(1.0f, c.frame);
        g.pedals(0).steer = 0.4f;
        g.run(2.0f, c.frame);
        const auto& stats = g.driving(0).stats();
        std::printf("  %u ticks/s, %.0f frames/s: %.1f m, %llu agreed, %llu corrections (largest %.3f m), %.1f steps wait\n", c.tick, 1.0f / c.frame, -g.seen(0, car).z,
                    static_cast<unsigned long long>(stats.confirmed), static_cast<unsigned long long>(stats.corrections), stats.largestError, stats.waiting);
        CHECK(g.seen(0, car).z < -5.0f);
        CHECK(stats.largestError < 0.3f);
        if (c.predict) CHECK(stats.confirmed > stats.corrections);
        g.pedals(0).throttle = 0.0f;
        g.pedals(0).brake = 1.0f;
        g.run(4.0f, c.frame);
        CHECK(distanceSq(g.seen(0, car), g.server().get<Transform>(car)->position) < 0.05f * 0.05f);
    }
}

static void testTraffic() {
    // What 40 vehicles cost a player who sees them all: parked nothing, driving their Transform and a few bytes.
    const auto measure = [](bool driving, bool wheelsCost) {
        Game g(1, {}, 40, 0, [](PlaySettings& ps) { ps.server.snapshotBudgetBytes = 0; });
        g.run(4.0f);
        for (const Car& c : g.module.server->others) {
            Vehicle& v = *g.server().get<Vehicle>(c.body);
            v.throttle = driving ? 0.5f : 0.0f;
            v.steer = driving && wheelsCost ? 0.3f : 0.0f;
        }
        const uint64_t before = g.client(0).stats().bytesReceived;
        g.run(5.0f);
        return static_cast<double>(g.client(0).stats().bytesReceived - before) / 5.0;
    };
    const double parked = measure(false, false), straight = measure(true, false), turning = measure(true, true);
    std::printf("  40 cars: parked %.0f B/s, driving straight %.0f B/s (%.0f a car), turning %.0f B/s (%.0f a car)\n", parked, straight, (straight - parked) / 40.0, turning,
                (turning - parked) / 40.0);
    CHECK(parked < 2500.0);  // (what a player costs who sees nothing move)
    CHECK((turning - parked) / 40.0 < 600.0);
}

int main(int argc, char** argv) {
    std::string_view only;
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string_view(argv[i]) == "--only") only = argv[i + 1];
    setLogLevel(LogLevel::Warn);
    PackageCatalog::instance().scanEngine(ME_PACKAGES_DIR, native::executableDirectory());
    struct Test {
        const char* name;
        void (*run)();
    };
    const Test tests[] = {
        {"rest", testRest},           {"driving", testDriving},       {"kinds", testKinds},   {"load", testLoad}, {"motorcycle", testMotorcycle}, {"tracks", testTracks}, {"online", testKindsOnline}, {"pedestrian", testPedestrian}, {"snapshot", testSnapshot},
        {"prediction", testPrediction}, {"crates", testCrates}, {"rates", testRates}, {"traffic", testTraffic},
    };
    for (const Test& t : tests) {
        if (!only.empty() && std::string_view(t.name).find(only) == std::string_view::npos) continue;
        std::printf("%s\n", t.name);
        t.run();
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
