// Collider shapes and bodies made of several of them (engine_tests; docs/design/collider-shapes.md).
#include <cmath>
#include <filesystem>
#include <memory>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/netcode/NetComponents.h"
#include "me/physics/ColliderParts.h"
#include "me/physics/CollisionMesh.h"
#include "me/physics/JoltPhysics.h"
#include "me/runtime/PlaySession.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

using namespace me;

namespace {

constexpr float kHalfPi = 1.57079633f;
constexpr float kDt = 1.0f / 30;

struct Scene {
    ComponentRegistry reg;
    std::unique_ptr<World> world;
    std::unique_ptr<JoltPhysicsWorld> physics;
    explicit Scene(PhysicsWorld::Role role = PhysicsWorld::Role::Server) {
        registerBuiltins(reg);
        registerNetComponents(reg);
        registerPhysicsComponents(reg);
        reg.finalize();
        world = std::make_unique<World>(reg);
        physics = std::make_unique<JoltPhysicsWorld>(role);
    }
    EntityId at(Vec3 position, Quat rotation = {}) {
        const EntityId e = world->create();
        world->add<Transform>(e)->position = position;
        world->get<Transform>(e)->rotation = rotation;
        return e;
    }
    EntityId solid(Vec3 position, const Collider& c, Quat rotation = {}) {
        const EntityId e = at(position, rotation);
        *world->add<Collider>(e) = c;
        return e;
    }
    EntityId dynamic(Vec3 position, const Collider& c, Quat rotation = {}, float mass = 0.0f) {
        const EntityId e = solid(position, c, rotation);
        body(e, BodyMotion::Dynamic, mass);
        return e;
    }
    void body(EntityId e, BodyMotion motion, float mass = 0.0f) {
        RigidBody& rb = *world->add<RigidBody>(e) = RigidBody{};
        rb.motion = static_cast<uint32_t>(motion);
        rb.mass = mass;
    }
    // One more shape of a body: without a Transform (center places it), or attached to it at a place.
    EntityId part(EntityId of, Collider c) {
        const EntityId e = world->create();
        c.body = of;
        *world->add<Collider>(e) = c;
        return e;
    }
    EntityId attachedPart(EntityId of, Collider c, Vec3 place, Quat rotation = {}) {
        const EntityId e = part(of, c);
        world->add<Transform>(e);
        Attachment* a = world->add<Attachment>(e);
        a->parent = of;
        a->localPosition = place;
        a->localRotation = rotation;
        updateAttachments(*world);
        return e;
    }
    void tick(int n = 1) {
        for (int i = 0; i < n; ++i) {
            physics->sync(*world, kDt);
            physics->step(*world, kDt);
            updateAttachments(*world);
        }
    }
    const Transform& transform(EntityId e) { return *world->get<Transform>(e); }
    // How far down a ray from a height falls at x, z (a big number: past everything).
    float heightAt(float x, float z, float from = 50.0f, RaycastHit* out = nullptr) {
        RaycastHit hit;
        const bool any = physics->raycast({x, from, z}, {0, -1, 0}, 200.0f, hit);
        if (out) *out = hit;
        return any ? hit.point.y : -1000.0f;
    }
};

Collider shaped(ColliderShape shape, float radius, float height, Vec3 center = {}) {
    Collider c;
    c.shape = static_cast<uint32_t>(shape);
    c.radius = radius;
    c.height = height;
    c.center = center;
    return c;
}
Collider box(Vec3 size, Vec3 center = {}) {
    Collider c;
    c.size = size;
    c.center = center;
    return c;
}
bool near(float a, float b, float eps = 0.01f) { return std::abs(a - b) <= eps; }

}  // namespace

void testColliderShapes() {
    // ---- where the surfaces are
    {
        Scene s;
        // a cylinder: flat on top, nothing beyond its radius (a box would reach its corner)
        s.solid({0, 0, 0}, shaped(ColliderShape::Cylinder, 1.0f, 2.0f, {0, 1, 0}));
        // the same on its side, 4 m long, along X
        Collider lying = shaped(ColliderShape::Cylinder, 0.5f, 4.0f);
        lying.rotation = axisAngle({0, 0, 1}, kHalfPi);
        s.solid({10, 0, 0}, lying);
        // a cone (0.5 m wide halfway up), and a bucket wider at the top
        Collider cone = shaped(ColliderShape::TaperedCylinder, 1.0f, 2.0f, {0, 1, 0});
        cone.topRadius = 0.0f;
        s.solid({20, 0, 0}, cone);
        // a tapered capsule: 2 m tall, 0.5 m at the bottom, 0.2 m at the top
        Collider bottle = shaped(ColliderShape::TaperedCapsule, 0.5f, 2.0f, {0, 1, 0});
        bottle.topRadius = 0.2f;
        s.solid({30, 0, 0}, bottle);
        // one end holds the other: a ball at the bottom
        Collider ball = shaped(ColliderShape::TaperedCapsule, 1.0f, 2.0f, {0, 1, 0});
        ball.topRadius = 0.1f;
        s.solid({40, 0, 0}, ball);
        // a turned entity's scale stretches a turned shape along its own axes
        Collider stretched = lying;
        const EntityId e = s.solid({50, 0, 0}, stretched);
        s.world->get<Transform>(e)->scale = {2, 1, 1};
        s.tick();
        CHECK(near(s.heightAt(0, 0), 2.0f) && near(s.heightAt(0.9f, 0), 2.0f, 0.03f) && s.heightAt(0.8f, 0.8f) < -100.0f);
        CHECK(near(s.heightAt(10, 0), 0.5f) && near(s.heightAt(11.9f, 0), 0.5f, 0.03f) && s.heightAt(12.1f, 0) < -100.0f && s.heightAt(10, 0.6f) < -100.0f);
        CHECK(near(s.heightAt(20.5f, 0), 1.0f, 0.02f) && near(s.heightAt(20.0f, 0.25f), 1.5f, 0.02f) && s.heightAt(20.0f, 1.1f) < -100.0f);
        CHECK(near(s.heightAt(30, 0), 2.0f));
        RaycastHit hit;
        CHECK(s.physics->raycast({35, 0.5f, 0}, {-1, 0, 0}, 20, hit) && near(hit.point.x, 30.5f, 0.02f));
        CHECK(s.physics->raycast({35, 1.8f, 0}, {-1, 0, 0}, 20, hit) && near(hit.point.x, 30.2f, 0.02f));
        CHECK(near(s.heightAt(40, 0), 2.0f) && s.physics->raycast({45, 1, 0}, {-1, 0, 0}, 20, hit) && near(hit.point.x, 41.0f, 0.02f));
        CHECK(near(s.heightAt(53.9f, 0), 0.5f, 0.03f) && s.heightAt(54.1f, 0) < -100.0f && s.heightAt(50, 0.6f) < -100.0f);
    }
    // ---- they roll and stand
    {
        Scene s;
        Collider ground;
        ground.shape = static_cast<uint32_t>(ColliderShape::Plane);
        ground.size = {200, 1, 200};
        ground.center = {};
        s.solid({0, 0, 0}, ground);
        const EntityId barrel = s.dynamic({0, 1, 0}, shaped(ColliderShape::Cylinder, 0.4f, 1.0f, {0, 0.5f, 0}));
        Collider wheel = shaped(ColliderShape::Cylinder, 0.4f, 0.2f);
        wheel.rotation = axisAngle({0, 0, 1}, kHalfPi);  // its axle along X: it rolls along Z
        const EntityId rolling = s.dynamic({5, 0.4f, 0}, wheel);
        s.world->get<RigidBody>(rolling)->velocity = {0, 0, 3};
        s.world->get<RigidBody>(rolling)->linearDamping = s.world->get<RigidBody>(rolling)->angularDamping = 0.0f;
        const EntityId sunk = s.dynamic({10, -3, 0}, box({1, 1, 1}));  // below a plane is inside it: it is pushed out, not lost
        const EntityId heavy = s.dynamic({15, 30, 0}, shaped(ColliderShape::Sphere, 0.1f, 0));
        s.world->get<RigidBody>(heavy)->velocity = {0, -200, 0};  // 6 m a tick: goes through a thin floor
        s.tick(60);
        CHECK(near(s.transform(barrel).position.y, 0.0f, 0.03f) && rotate(s.transform(barrel).rotation, {0, 1, 0}).y > 0.99f);
        CHECK(near(s.transform(rolling).position.y, 0.4f, 0.03f) && s.transform(rolling).position.z > 3.0f && near(s.transform(rolling).position.x, 5.0f, 0.2f));
        CHECK(s.transform(sunk).position.y > 0.3f);
        CHECK(near(s.transform(heavy).position.y, 0.1f, 0.03f));
        // mass from the volume: a cylinder of 1000 kg/m³
        s.world->get<RigidBody>(barrel)->velocity = {};
        s.physics->addImpulse(barrel, {0, 1000.0f * 3.14159265f * 0.16f, 0});  // its mass x 1 m/s
        s.physics->step(*s.world, 1.0f / 1000);
        CHECK(near(s.world->get<RigidBody>(barrel)->velocity.y, 1.0f, 0.05f));
    }
    // ---- a moving body cannot be a plane: a thin box, no crash
    {
        Scene s;
        Collider plane;
        plane.shape = static_cast<uint32_t>(ColliderShape::Plane);
        plane.size = {4, 1, 4};
        plane.center = {};
        s.solid({0, -1, 0}, box({100, 1, 100}));
        const EntityId e = s.dynamic({0, 2, 0}, plane);
        s.tick(60);
        CHECK(s.transform(e).position.y > -0.6f && s.transform(e).position.y < 0.2f);
    }
    // ---- the collider of an old scene has the new fields' defaults; zeroed C# memory is a shape without a turn
    {
        Scene s;
        const nlohmann::json old = {{"components", {{kColliderName, {{"shape", 2}}}, {kTransformName, nlohmann::json::object()}}}};
        const EntityId e = scene::loadEntity(*s.world, old, nullptr, false);
        const Collider* c = s.world->get<Collider>(e);
        CHECK(c && c->rotation.w == 1.0f && c->body == kInvalidEntity && near(c->topRadius, 0.25f));
        s.world->get<Collider>(e)->rotation = {0, 0, 0, 0};
        s.tick();
        CHECK(near(s.heightAt(0, 0), 1.5f));
    }
}

void testColliderParts() {
    // ---- a table: a body without a collider of its own, a top and four legs; the parts are attached, one is placed by its center
    {
        Scene s;
        const EntityId ground = s.solid({0, -1, 0}, box({100, 2, 100}));
        const EntityId table = s.at({0, 1, 0});
        s.body(table, BodyMotion::Dynamic, 20.0f);
        const EntityId top = s.attachedPart(table, box({2, 0.1f, 1}), {0, 0.95f, 0});
        std::vector<EntityId> legs;
        for (int i = 0; i < 3; ++i)
            legs.push_back(s.attachedPart(table, box({0.1f, 0.9f, 0.1f}), {i & 1 ? 0.9f : -0.9f, 0.45f, i & 2 ? 0.4f : -0.4f}));
        legs.push_back(s.part(table, box({0.1f, 0.9f, 0.1f}, {0.9f, 0.45f, 0.4f})));
        s.tick();
        CHECK(s.physics->bodyCount() == 2);  // the ground and the table, whatever it is made of
        s.tick(60);
        CHECK(near(s.transform(table).position.y, 0.0f, 0.03f) && rotate(s.transform(table).rotation, {0, 1, 0}).y > 0.999f);
        // the space under the top is free, and hits say which part they hit
        const Vec3 p = s.transform(table).position;
        RaycastHit hit;
        CHECK(s.physics->raycast({p.x, 0.5f, 5}, {0, 0, -1}, 10, hit) == false);
        s.heightAt(p.x, p.z, 50, &hit);
        CHECK(hit.entity == table && hit.part == top && near(hit.point.y, 1.0f, 0.03f));
        CHECK(s.physics->raycast({p.x + 5, 0.5f, p.z + 0.4f}, {-1, 0, 0}, 10, hit) && hit.entity == table && hit.part == legs[3]);
        CHECK(s.physics->sphereCast({p.x, 5, p.z}, 0.1f, {0, -1, 0}, 10, hit) && hit.entity == table && hit.part == top);
        s.heightAt(20, 20, 50, &hit);
        CHECK(hit.entity == ground && hit.part == ground);
        // a query finds the body once, and ignoring it ignores every part
        EntityId found[8];
        CHECK(s.physics->overlapBox({p.x, 0.5f, p.z}, {2, 0.6f, 2}, {}, found, 8, ground) == 1 && found[0] == table);
        s.physics->raycast({p.x, 50, p.z}, {0, -1, 0}, 100, hit, table);
        CHECK(hit.entity == ground);

        // two legs of one side break off: they become bodies of their own, the table tips over, and it did not lose its body
        for (const EntityId leg : {legs[0], legs[2]}) {
            s.world->get<Collider>(leg)->body = kInvalidEntity;
            s.world->remove(s.reg.idOf(kAttachmentName), leg);
            s.world->get<Transform>(leg)->position.x -= 3.0f;
            s.body(leg, BodyMotion::Dynamic);
        }
        s.tick(60);
        CHECK(s.physics->bodyCount() == 4);
        CHECK(rotate(s.transform(table).rotation, {0, 1, 0}).y < 0.99f);
        // the body goes: its parts collide with nothing on the server
        s.world->destroy(table);
        s.tick();
        CHECK(s.physics->bodyCount() == 3);
    }
    // ---- mass and speed: a shape swapped on a flying body keeps its speed and spin, and its mass follows
    {
        Scene s;
        const EntityId e = s.dynamic({0, 100, 0}, box({1, 1, 1}));
        RigidBody* rb = s.world->get<RigidBody>(e);
        rb->gravityScale = 0;
        rb->linearDamping = rb->angularDamping = 0;
        rb->velocity = {2, 0, 0};
        const EntityId anchor = s.solid({0, 100, 50}, box({1, 1, 1}));
        Joint spin;  // a motor turns it once around Y in a second or so
        spin.motor = static_cast<uint32_t>(JointMotor::Velocity);
        spin.motorTarget = 3.0f;
        const EntityId spun = s.dynamic({0, 100, 20}, box({1, 1, 1}));
        s.world->get<RigidBody>(spun)->gravityScale = 0;
        s.world->get<RigidBody>(spun)->angularDamping = 0;
        *s.world->add<Joint>(spun) = spin;
        s.tick(30);
        s.world->remove(s.reg.idOf(kJointName), spun);
        const float before = yawOf(s.transform(spun).rotation);
        s.world->get<Collider>(spun)->size = {1.2f, 1, 1.2f};
        s.tick();
        CHECK(std::abs(std::remainder(yawOf(s.transform(spun).rotation) - before, 4 * kHalfPi)) > 0.05f);  // still spinning
        const float x = s.transform(e).position.x;
        s.part(e, box({1, 1, 1}, {0, 1, 0}));  // twice the mass
        s.tick(30);
        CHECK(near(s.transform(e).position.x - x, 2.0f, 0.05f));
        CHECK(s.physics->bodyCount() == 3);
        rb = s.world->get<RigidBody>(e);
        rb->velocity = {};
        s.tick();
        s.physics->addImpulse(e, {0, 0, 2000});  // 2 m³ of 1000 kg
        s.physics->step(*s.world, 1.0f / 1000);
        CHECK(near(s.world->get<RigidBody>(e)->velocity.z, 1.0f, 0.02f));
        rb->mass = 0;
        (void)anchor;
    }
    // ---- a joint survives the swap: a door gets a handle (one more shape) and still hangs on its hinge
    {
        Scene s;
        const EntityId door = s.dynamic({0, 0.5f, 0}, box({1, 2, 0.1f}, {0, 1, 0}));
        Joint hinge;
        hinge.anchor = {-0.5f, 1, 0};
        hinge.motor = static_cast<uint32_t>(JointMotor::Position);
        hinge.motorTarget = 0.7f;
        *s.world->add<Joint>(door) = hinge;
        s.tick(60);
        const auto pivot = [&] { return s.transform(door).position + rotate(s.transform(door).rotation, {-0.5f, 1, 0}); };
        s.part(door, box({0.2f, 0.05f, 0.3f}, {0.4f, 1, 0}));
        s.tick(60);
        CHECK(s.physics->jointCount() == 1 && near(s.world->get<Joint>(door)->position, 0.7f, 0.03f));
        CHECK(std::sqrt(distanceSq(pivot(), {-0.5f, 1.5f, 0})) < 0.02f);
    }
    // ---- parts that move: a turret turns on a tank; what it hits follows, the tank does not move by itself
    {
        Scene s;
        s.solid({0, -1, 0}, box({100, 2, 100}));
        const EntityId tank = s.dynamic({0, 0, 0}, box({2, 1, 4}, {0, 0.5f, 0}), {}, 1000.0f);
        const EntityId turret = s.at({});  // an empty entity: the barrel is attached to it, it to the tank
        Attachment* mount = s.world->add<Attachment>(turret);
        mount->parent = tank;
        mount->localPosition = {0, 1.2f, 0};
        const EntityId barrel = s.part(tank, box({0.2f, 0.2f, 3}, {0, 0, -1.5f}));
        s.world->add<Transform>(barrel);
        s.world->add<Attachment>(barrel)->parent = turret;
        s.tick(10);
        RaycastHit hit;
        CHECK(near(s.heightAt(0, -2.8f, 50, &hit), 1.3f, 0.03f) && hit.part == barrel);
        for (int i = 1; i <= 30; ++i) {
            s.world->get<Attachment>(turret)->localRotation = quatFromYawPitchRoll(-kHalfPi * static_cast<float>(i) / 30.0f);
            s.tick();
        }
        CHECK(near(s.heightAt(2.8f, 0, 50, &hit), 1.3f, 0.03f) && hit.entity == tank && hit.part == barrel);
        CHECK(near(s.heightAt(0, -2.8f), 0.0f, 0.01f));
        CHECK(std::sqrt(lengthSq(s.transform(tank).position)) < 0.05f);
        CHECK(s.physics->bodyCount() == 2);
    }
    // ---- a part of a part, scales, references in a circle
    {
        Scene s;
        const EntityId a = s.solid({0, 0, 0}, box({1, 1, 1}));
        const EntityId b = s.attachedPart(a, box({1, 1, 1}), {2, 0, 0}, axisAngle({0, 1, 0}, kHalfPi));
        const EntityId c = s.attachedPart(b, box({1, 1, 1}), {0, 0, -3});  // 3 m in front of b, which looks along -X
        s.world->get<Transform>(c)->scale = {1, 4, 1};
        s.tick();
        RaycastHit hit;
        CHECK(s.physics->bodyCount() == 1);
        CHECK(near(s.heightAt(-1, 0, 50, &hit), 2.0f) && hit.entity == a && hit.part == c);
        s.world->get<Collider>(a)->body = c;
        s.tick();
        CHECK(s.physics->bodyCount() == 0);
    }
    // ---- a zone of two boxes, and a zone that rides on a body
    {
        Scene s;
        Collider zone = box({2, 2, 2}, {0, 1, 0});
        zone.trigger = 1;
        const EntityId lShaped = s.solid({0, 0, 0}, zone);
        s.part(lShaped, box({2, 2, 2}, {4, 1, 0}));
        const EntityId cart = s.at({20, 0, 0});
        s.body(cart, BodyMotion::Kinematic);
        s.part(cart, box({1, 1, 1}, {0, 0.5f, 0}));
        const EntityId sensor = s.attachedPart(cart, zone, {0, 0, 5});
        s.tick();  // (the first step makes the events known)
        std::vector<TriggerEntered> in;
        s.world->events().subscribe<TriggerEntered>([&](const TriggerEntered& e) { in.push_back(e); }, "test");
        const EntityId ball = s.dynamic({4, 1, 0}, shaped(ColliderShape::Sphere, 0.2f, 0));
        s.world->get<RigidBody>(ball)->gravityScale = 0;
        s.tick();
        s.world->events().endFrame();
        CHECK(in.size() == 1 && in[0].trigger == lShaped && in[0].entity == ball);
        s.world->get<Transform>(ball)->position = {20, 1, 5};
        s.tick();
        s.world->events().endFrame();
        CHECK(in.size() == 2 && in[1].trigger == sensor && in[1].entity == ball);
        CHECK(s.physics->bodyCount() == 2);
    }
    // ---- a hull of a model on a body (its own file), and the same model's triangles on fixed geometry
    {
        Scene s;
        Collider rock = box({1, 1, 1});
        rock.shape = static_cast<uint32_t>(ColliderShape::ConvexHull);  // no such model: a 1 m box stands in
        const EntityId e = s.dynamic({0, 0, 0}, rock);
        s.physics->sync(*s.world, kDt);
        CHECK(near(s.heightAt(0, 0), 1.0f));
        (void)e;
    }
    // ---- fixed geometry loaded by a client gets new ids: parts still point at their body
    {
        Scene s(PhysicsWorld::Role::Client);
        s.world->create();  // (takes an id)
        const nlohmann::json scene = {
            {"version", scene::kVersion},
            {"entities", nlohmann::json::array({
                             {{"id", 7u}, {"components", {{kTransformName, {{"position", {5, 0, 0}}}}, {kStaticName, nlohmann::json::object()}}}},
                             {{"id", 9u},
                              {"components",
                               {{kTransformName, {{"position", {5, 0, 3}}}},
                                {kStaticName, nlohmann::json::object()},
                                {kAttachmentName, {{"parent", 7u}, {"localPosition", {0, 0, 3}}}},
                                {kColliderName, {{"body", 7u}}}}}},
                             {{"id", 11u},  // its body is in a cell that is not here: it stands where it is
                              {"components", {{kTransformName, {{"position", {9, 0, 0}}}}, {kStaticName, nlohmann::json::object()}, {kColliderName, {{"body", 70u}}}}}},
                         })}};
        const std::vector<EntityId> created = loadClientPart(*s.world, scene);
        CHECK(created.size() == 3 && s.world->get<Collider>(created[1])->body == created[0]);
        s.physics->sync(*s.world, kDt);
        RaycastHit hit;
        CHECK(near(s.heightAt(5, 3, 50, &hit), 1.0f) && hit.entity == created[0] && hit.part == created[1]);
        CHECK(near(s.heightAt(9, 0, 50, &hit), 1.0f) && hit.entity == created[2]);
    }
}

namespace {
// A kinematic platform of two parts carried far away; its parts have no Transform, or stay where they were made.
class PartsModule final : public IGameModule {
public:
    const char* name() const override { return "collider-parts-test"; }
    bool registerTypes(ComponentRegistry& r, RpcRegistry&) override {
        registerPhysicsComponents(r);
        return true;
    }
    class Server final : public IServerListener {
    public:
        Server(MapInstance& s, PartsModule& m) : s_(s), m_(m) {}
        void onStart() override {
            s_.setPhysics(std::make_unique<JoltPhysicsWorld>(PhysicsWorld::Role::Server));
            World& w = s_.world();
            m_.viewer = w.create();
            w.add<Transform>(m_.viewer);
            m_.cart = w.create();
            w.add<Transform>(m_.cart);
            *w.add<RigidBody>(m_.cart) = RigidBody{};
            w.get<RigidBody>(m_.cart)->motion = static_cast<uint32_t>(BodyMotion::Kinematic);
            m_.deck = w.create();
            Collider deck = box({4, 0.2f, 4}, {0, 1, 0});
            deck.body = m_.cart;
            *w.add<Collider>(m_.deck) = deck;
            m_.post = w.create();
            w.add<Transform>(m_.post);
            Collider post = shaped(ColliderShape::Cylinder, 0.2f, 1.0f, {1.5f, 1.6f, 0});
            post.body = m_.cart;
            post.rotation = axisAngle({0, 1, 0}, 0.3f);
            *w.add<Collider>(m_.post) = post;
        }
        void onClientConnected(ClientId c) override { s_.setViewer(c, m_.viewer); }
        void onTick(float) override {
            const Vec3 to{m_.away ? 5000.0f : 0.0f, 0, 0};
            s_.world().get<Transform>(m_.viewer)->position = m_.viewerStays ? Vec3{} : to;
            s_.world().get<Transform>(m_.cart)->position = to;
        }

    private:
        MapInstance& s_;
        PartsModule& m_;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override { return std::make_unique<Server>(s, *this); }
    std::unique_ptr<IClientListener> createClientListener(ClientHost& c, int) override {
        c.setPhysics(std::make_unique<JoltPhysicsWorld>(PhysicsWorld::Role::Client));
        return std::make_unique<IClientListener>();
    }
    EntityId viewer = kInvalidEntity, cart = kInvalidEntity, deck = kInvalidEntity, post = kInvalidEntity;
    bool away = false, viewerStays = false;
};
}  // namespace

void testColliderPartsOnClients() {
    PartsModule module;
    PlaySettings ps;
    ps.clientCount = 1;
    PlaySession session(module, ps);
    CHECK(session.start());
    const auto run = [&](float seconds) {
        for (int i = 0; i < static_cast<int>(seconds * 60); ++i) session.update(1.0f / 60.0f);
    };
    ClientHost& client = session.client(0);
    const auto sees = [&](float x) {
        RaycastHit deck, post;
        PhysicsWorld* p = client.physics();
        return p && p->raycast({x - 1.5f, 10, 0}, {0, -1, 0}, 20, deck) && deck.entity == module.cart && deck.part == module.deck && near(deck.point.y, 1.1f, 0.01f) &&
               p->raycast({x + 1.5f, 10, 0}, {0, -1, 0}, 20, post) && post.entity == module.cart && post.part == module.post && near(post.point.y, 2.1f, 0.01f);
    };
    run(1);
    CHECK(sees(0));
    module.away = true;  // both far away: the parts come with their body, though one of them stands where it was made
    run(1);
    CHECK(sees(5000));
    module.viewerStays = true;  // the cart alone: gone, and its part without a place too
    run(1);
    CHECK(!client.world().alive(module.cart) && !client.world().alive(module.deck));
}
