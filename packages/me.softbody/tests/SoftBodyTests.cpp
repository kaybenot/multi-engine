// Tests of soft bodies: the shapes made from components and meshes, cloth, ropes, jelly and capes simulated on clients and
// on a server (a real JoltPhysicsWorld behind a small host), painting files and the vertices the renderer gets.
#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "me/assets/Mesh.h"
#include "me/core/Math.h"
#include "me/physics/JoltPhysics.h"
#include "me/physics/PhysicsComponents.h"
#include "me/physics/SoftBodies.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/SkinnedPose.h"
#include "me/runtime/WorldHost.h"
#include "me/softbody/SoftBodyModel.h"
#include "me/softbody/SoftBodySystem.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"
#include "me/world/ComponentRegistry.h"
#include "me/world/World.h"

using namespace me;

namespace {

constexpr float kTick = 1.0f / 60.0f;
float length(Vec3 v) { return std::sqrt(lengthSq(v)); }

ComponentRegistry& registry() {
    static ComponentRegistry r;
    static bool made = false;
    if (!made) {
        made = true;
        registerBuiltins(r);
        registerPhysicsComponents(r);
        registerRenderComponents(r);
        registerSoftBodyComponents(r);
        r.finalize();
    }
    return r;
}

// A world with physics and the soft body system, as a map instance or a client runs them.
class Host final : public WorldHost {
public:
    explicit Host(bool server) : server_(server), world(registry()), physics(server ? PhysicsWorld::Role::Server : PhysicsWorld::Role::Client) {
        system = std::make_unique<SoftBodySystem>(*this, SoftBodySettings{});
    }
    ~Host() override { system.reset(); }
    World& hostWorld() override { return world; }
    const World& hostWorld() const override { return world; }
    bool hostIsServer() const override { return server_; }
    double hostTime() const override { return time; }
    bool hostPaused() const override { return paused; }
    bool hostTransform(EntityId e, Transform& out) const override {
        const auto* t = world.get<Transform>(e);
        if (t) out = *t;
        return t != nullptr;
    }
    PhysicsWorld* hostPhysics() const override { return const_cast<JoltPhysicsWorld*>(&physics); }
    void addHostSystem(std::unique_ptr<HostSystem>) override {}
    const SystemSchedule& hostSystems() const override { return schedule_; }

    void tick(float dt = kTick) {
        if (server_) {
            system->update(world, dt);
            physics.sync(world, dt);
            physics.step(world, dt);
        } else {
            physics.sync(world, dt);
            system->update(world, dt);
        }
        time += dt;
    }
    void run(float seconds, float dt = kTick) {
        for (float t = 0.0f; t < seconds - 1e-4f; t += dt) tick(dt);
    }
    template <class T>
    void put(EntityId e, const T& value) {
        *world.add<T>(e) = value;
    }
    EntityId entity(const WorldPosition& at, Quat rotation = {}) {
        const EntityId e = world.create();
        put(e, Transform{at, rotation, {1, 1, 1}});
        return e;
    }
    EntityId box(const WorldPosition& at, Vec3 size, bool dynamic = false, float mass = 1.0f) {
        const EntityId e = entity(at);
        Collider c;
        c.shape = static_cast<uint32_t>(ColliderShape::Box);
        c.size = size;
        c.center = {};
        put(e, c);
        if (dynamic) {
            RigidBody b;
            b.mass = mass;
            put(e, b);
        }
        return e;
    }
    std::vector<Vec3> particles(EntityId e, const WorldPosition& from = {}) {
        std::vector<Vec3> out;
        for (const WorldPosition& p : system->particles(e)) out.push_back(p - from);
        return out;
    }
    SoftBodies& soft() { return physics.softBodies(); }

private:
    bool server_;
    SystemSchedule schedule_;

public:
    World world;
    JoltPhysicsWorld physics;
    std::unique_ptr<SoftBodySystem> system;
    double time = 0.0;
    bool paused = false;
};

struct Bounds {
    Vec3 min{FLT_MAX, FLT_MAX, FLT_MAX}, max{-FLT_MAX, -FLT_MAX, -FLT_MAX};
};
Bounds boundsOf(const std::vector<Vec3>& points) {
    Bounds b;
    for (const Vec3& p : points) {
        b.min = {std::min(b.min.x, p.x), std::min(b.min.y, p.y), std::min(b.min.z, p.z)};
        b.max = {std::max(b.max.x, p.x), std::max(b.max.y, p.y), std::max(b.max.z, p.z)};
    }
    return b;
}
bool allFinite(const std::vector<Vec3>& points) {
    return std::all_of(points.begin(), points.end(), [](Vec3 p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); });
}

SoftBody cloth(float width, float height, uint32_t columns, uint32_t rows, uint32_t pins) {
    SoftBody s;
    s.width = width, s.height = height, s.columns = columns, s.rows = rows, s.pins = pins;
    return s;
}

void testShapes() {
    std::printf("shapes from components\n");
    const SoftBody c = cloth(2.0f, 1.0f, 4, 2, kPinTop);
    const SoftBodyModel m = makeSoftBodyModel(c, nullptr, nullptr, nullptr, nullptr, false);
    CHECK(m.shape && m.shape->particles.size() == 15 && m.shape->triangles.size() == 4 * 2 * 2 * 3);  // both sides are one sheet
    CHECK(m.source && m.source->vertices.size() == 30 && !m.closed && m.followsEntity);
    CHECK(std::count(m.held.begin(), m.held.end(), 1) == 5);
    const Bounds b = boundsOf(m.shape->particles);
    CHECK(length(b.min - Vec3{-1.0f, -0.5f, 0.0f}) < 1e-5f && length(b.max - Vec3{1.0f, 0.5f, 0.0f}) < 1e-5f);

    // at rest it is drawn as its grid, with a normal on each side
    std::vector<MeshVertex> v;
    Vec3 lo, hi;
    softBodyVertices(c, m, m.shape->particles, nullptr, 0, v, lo, hi);
    CHECK(v.size() == 30 && v[0].normal[2] > 0.99f && v[15].normal[2] < -0.99f && std::abs(v[0].position[0] + 1.0f) < 1e-5f && std::abs(hi.y - 0.5f) < 1e-5f);

    SoftBody oneSided = c;
    oneSided.flags = kSoftBodyOneSided;
    CHECK(makeSoftBodyModel(oneSided, nullptr, nullptr, nullptr, nullptr, false).source->vertices.size() == 15);

    // a closed mesh, and one whose vertices are split along hard edges
    auto cube = std::make_shared<MeshData>(makeCubeMesh());
    SoftBody jelly;
    jelly.form = static_cast<uint32_t>(SoftBodyForm::Model);
    const SoftBodyModel solid = makeSoftBodyModel(jelly, cube, nullptr, nullptr, nullptr, false);
    CHECK(solid.closed && solid.shape->particles.size() == 8 && solid.shape->triangles.size() == 36 && !solid.followsEntity);
    softBodyVertices(jelly, solid, solid.shape->particles, nullptr, 0, v, lo, hi);
    bool hard = v.size() == cube->vertices.size();
    for (size_t i = 0; hard && i < v.size(); ++i)
        for (int k = 0; k < 3; ++k) hard = hard && std::abs(v[i].normal[k] - cube->vertices[i].normal[k]) < 1e-4f;
    CHECK(hard);  // the edges of the cube stay edges

    // the same on a dedicated server, which has only the collision mesh
    std::vector<Vec3> points;
    for (const MeshVertex& x : cube->vertices) points.push_back({x.position[0], x.position[1], x.position[2]});
    const SoftBodyModel headless = makeSoftBodyModel(jelly, nullptr, &points, &cube->indices, nullptr, false);
    CHECK(headless.closed && headless.shape->id == solid.shape->id && !headless.source);

    SoftBody rope;
    rope.form = static_cast<uint32_t>(SoftBodyForm::Rope);
    rope.length = 2.0f, rope.segments = 10, rope.sides = 6;
    const SoftBodyModel r = makeSoftBodyModel(rope, nullptr, nullptr, nullptr, nullptr, false);
    CHECK(r.shape->particles.size() == 11 && r.shape->lines.size() == 20 && r.held.front() == 1 && r.held.back() == 0);
    softBodyVertices(rope, r, r.shape->particles, nullptr, 0, v, lo, hi);
    CHECK(v.size() == r.source->vertices.size() && std::abs(lo.y + 2.0f) < 1e-4f && hi.x < rope.radius + 1e-4f && hi.x > rope.radius * 0.8f);
    for (const MeshVertex& x : v) CHECK(std::abs(x.normal[0] * x.normal[0] + x.normal[1] * x.normal[1] + x.normal[2] * x.normal[2] - 1.0f) < 1e-3f);

    // the generated meshes face outwards: every triangle's normal is that of its vertices
    for (const uint64_t id : {gridMeshId(3, 2), gridMeshId(3, 2, true), tubeMeshId(4, 6)}) {
        MeshData mesh;
        CHECK(builtinMesh(id, mesh) && !mesh.indices.empty());
        bool out = true;
        for (size_t i = 0; i < mesh.indices.size(); i += 3) {
            const auto at = [&](size_t k) { const float* p = mesh.vertices[mesh.indices[i + k]].position; return Vec3{p[0], p[1], p[2]}; };
            const float* n = mesh.vertices[mesh.indices[i]].normal;
            out = out && dot(cross(at(1) - at(0), at(2) - at(0)), {n[0], n[1], n[2]}) > 0.0f;
        }
        CHECK(out);
    }
    MeshData broken;
    CHECK(!builtinMesh(gridMeshId(0, 5), broken) && !builtinMesh(tubeMeshId(5, 2), broken));
}

void testPaint() {
    std::printf(".softbody files\n");
    SoftBodyPaint p, back;
    p.points = {{{0.1f, 2.0f, -3.5f}, 0.0f}, {{1.0f / 3.0f, 0, 0}, -1.0f}, {{0, 1, 0}, 0.25f}};
    CHECK(parseSoftBodyPaint(softBodyPaintJson(p), back) && back.points.size() == 3);
    for (size_t i = 0; i < 3; ++i) CHECK(back.points[i].position.x == p.points[i].position.x && back.points[i].reach == p.points[i].reach);
    CHECK(parseSoftBodyPaint(softBodyPaintJson({}), back) && back.points.empty());
    std::string error;
    CHECK(!parseSoftBodyPaint("[]", back, &error) && !error.empty() && !parseSoftBodyPaint(R"({"points": [[1, 2]]})", back));
    // written beside the file first: what was there is replaced as a whole, and nothing else stays in the folder
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "me_softbody_paint_test";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    const std::filesystem::path file = folder / "flag.softbody";
    CHECK(writeSoftBodyPaint(file, p, &error) && writeSoftBodyPaint(file, SoftBodyPaint{{p.points[0]}}, &error));
    CHECK(readSoftBodyPaint(file, back, &error) && back.points.size() == 1);
    CHECK(std::distance(std::filesystem::directory_iterator(folder), std::filesystem::directory_iterator()) == 1);
    error.clear();
    CHECK(!writeSoftBodyPaint(folder / "missing" / "flag.softbody", p, &error) && !error.empty());
    std::filesystem::remove_all(folder);
    // another order of the points, and one that moved a little: the nearest counts
    const std::vector<float> r = softBodyReach(p, {{0, 1.01f, 0}, {0.1f, 2.0f, -3.5f}, {0.3f, 0.01f, 0}});
    CHECK(r[0] == 0.25f && r[1] == 0.0f && r[2] == -1.0f);
    std::vector<float> reach{0.0f, -1.0f, 5.0f};
    gradeSoftBodyReach({{0, 0, 0}, {0, -1, 0}, {0, -2, 0}}, 0.5f, reach);
    CHECK(reach[0] == 0.0f && std::abs(reach[1] - 0.5f) < 1e-6f && std::abs(reach[2] - 1.0f) < 1e-6f);
}

void testCloth() {
    std::printf("cloth on a client\n");
    Host h(false);
    const EntityId e = h.entity({0, 3, 0});
    SoftBody s = cloth(1.0f, 1.0f, 12, 12, kPinTopLeft | kPinTopRight);
    s.airDrag = 0.5f;
    h.put(e, s);
    h.run(4.0f);
    std::vector<Vec3> p = h.particles(e);
    Bounds b = boundsOf(p);
    std::printf("  hangs from two corners: y %.3f .. %.3f, x %.3f .. %.3f\n", b.min.y, b.max.y, b.min.x, b.max.x);
    CHECK(p.size() == 169 && allFinite(p));
    CHECK(std::abs(b.max.y - 3.5f) < 0.02f && b.min.y > 2.3f && b.min.y < 2.55f);  // it hangs its height below the corners
    CHECK(h.physics.bodyCount() == 0 || h.soft().count() == 1);
    DeformedMesh d;
    CHECK(h.system->deformed(e, d) && d.vertexCount == 338 && d.boundsMax.y < 0.53f && d.boundsMin.y < -0.4f);

    // the corners go with their entity, and are drawn exactly where it is
    auto* t = h.world.get<Transform>(e);
    for (int i = 0; i < 60; ++i) {
        t->position.x += 1.5f * kTick;
        h.tick(kTick * 0.73f);  // frames that are not steps
        CHECK(h.system->deformed(e, d) && std::abs(d.vertices[0].position[0] + 0.5f) < 1e-3f && std::abs(d.vertices[0].position[1] - 0.5f) < 1e-3f);
        if (std::abs(d.vertices[0].position[0] + 0.5f) >= 1e-3f) break;
    }
    // no point is farther from a corner than the cloth is long
    p = h.particles(e);
    float farthest = 0.0f;
    for (size_t i = 0; i < p.size(); ++i) {
        const Vec3 rest{static_cast<float>(i % 13) / 12.0f, -static_cast<float>(i / 13) / 12.0f, 0};
        farthest = std::max(farthest, length(p[i] - p[0]) / std::max(length(rest), 0.05f));
    }
    std::printf("  moved: a point is at most %.3f x its distance at rest from its corner\n", farthest);
    CHECK(farthest < 1.45f);  // (along the cloth's edges, not the straight line)

    // a teleport brings it along as it is
    const std::vector<Vec3> before = h.particles(e);
    t->position.x += 100.0f;
    h.tick();
    const std::vector<Vec3> after = h.particles(e);
    float off = 0.0f;
    for (size_t i = 0; i < after.size(); ++i) off = std::max(off, length(after[i] - before[i] - Vec3{100, 0, 0}));
    std::printf("  after a teleport it is %.3f m from its shape before\n", off);
    CHECK(off < 0.1f);

    // paused: it stands still
    h.paused = true;
    h.run(0.5f);
    CHECK(length(h.particles(e)[100] - after[100]) < 1e-4f);
    h.paused = false;
    h.world.destroy(e);
    h.tick();
    CHECK(h.system->count() == 0 && h.soft().count() == 0);
}

void testCollision() {
    std::printf("cloth falls over things\n");
    Host h(false);
    h.box({0, -0.5f, 0}, {20, 1, 20});
    h.box({0, 0.5f, 0}, {0.6f, 1.0f, 0.6f});
    const EntityId e = h.entity({0, 1.6f, 0}, axisAngle({1, 0, 0}, -1.5707963f));
    SoftBody s = cloth(1.8f, 1.8f, 24, 24, 0);
    h.put(e, s);
    h.run(3.0f);
    const std::vector<Vec3> p = h.particles(e);
    const Bounds b = boundsOf(p);
    std::printf("  over a box 1 m high: y %.3f .. %.3f, mirrored bodies %zu\n", b.min.y, b.max.y, h.soft().mirrored());
    CHECK(allFinite(p) && b.max.y > 0.98f && b.max.y < 1.1f && b.min.y < 0.6f && b.min.y > -0.02f);
    size_t inside = 0;
    for (const Vec3& x : p) inside += std::abs(x.x) < 0.28f && std::abs(x.z) < 0.28f && x.y < 0.97f;
    CHECK(inside == 0);
    CHECK(h.soft().mirrored() == 2);
    // the client's own physics world knows nothing of it
    RaycastHit hit;
    CHECK(h.physics.raycast({0.6f, 3, 0}, {0, -1, 0}, 10.0f, hit) && hit.entity != e);
    // left alone it falls asleep, and wakes when what carries it goes away
    for (int i = 0; i < 1200 && !h.soft().sleeping(e); ++i) h.tick();
    CHECK(h.soft().sleeping(e));
    const EntityId boxEntity = h.world.entitiesWith(registry().idOf(kColliderName))[1];
    h.world.destroy(boxEntity);
    h.run(1.5f);
    const float top = boundsOf(h.particles(e)).max.y;
    std::printf("  without the box: %.3f m\n", top);
    CHECK(top < 0.5f);
}

void testRope() {
    std::printf("ropes\n");
    Host h(false);
    const EntityId a = h.entity({0, 4, 0}), b = h.entity({3, 4, 0});
    SoftBody s;
    s.form = static_cast<uint32_t>(SoftBodyForm::Rope);
    s.length = 4.0f, s.segments = 40, s.attached = b, s.attachedOffset = {0, 0.5f, 0};
    h.put(a, s);
    h.tick();
    // from the first frame between its ends, hanging through
    std::vector<Vec3> p = h.particles(a);
    CHECK(p.size() == 41 && length(p.front() - Vec3{0, 4, 0}) < 0.01f && length(p.back() - Vec3{3, 4.5f, 0}) < 0.01f && boundsOf(p).min.y < 3.6f);
    h.run(5.0f);
    p = h.particles(a);
    float total = 0.0f;
    for (size_t i = 1; i < p.size(); ++i) total += length(p[i] - p[i - 1]);
    std::printf("  4 m between posts 3 m apart: %.3f m long, lowest %.3f\n", total, boundsOf(p).min.y);
    CHECK(std::abs(total - 4.0f) < 0.1f && boundsOf(p).min.y < 3.2f && boundsOf(p).min.y > 2.6f);
    // tight: the ends stay where they are held
    h.world.get<Transform>(b)->position = {3.9f, 3.5f, 0};
    h.run(2.0f);
    p = h.particles(a);
    CHECK(length(p.back() - Vec3{3.9f, 4, 0}) < 0.01f && allFinite(p) && boundsOf(p).min.y > 3.3f);
    // let go of its end
    h.world.get<SoftBody>(a)->attached = kInvalidEntity;
    h.run(6.0f);
    p = h.particles(a);
    std::printf("  let go: its end is %.3f m below its start\n", 4.0f - p.back().y);
    CHECK(p.back().y < 0.4f && p.back().y > -0.35f);
}

void testWind() {
    std::printf("wind\n");
    Host h(false);
    const EntityId flag = h.entity({0, 5, 0});
    SoftBody s = cloth(1.5f, 1.0f, 18, 12, kPinLeft);
    s.mass = 0.2f;
    h.put(flag, s);
    h.run(4.0f);
    const float hanging = h.particles(flag)[18].x;
    const EntityId w = h.entity({0, 0, 0}, quatFromYawPitchRoll(-1.5707963f));  // forward: +X
    h.put(w, Wind{12.0f, 0.3f, 4.0f, 0.0f});
    CHECK(windAt(h.world, {0, 5, 0}, 1.0).x > 4.0f);
    float reached = -FLT_MAX;
    bool good = true;
    for (int i = 0; i < 360; ++i) {
        h.tick();
        const std::vector<Vec3> p = h.particles(flag);
        good = good && allFinite(p);
        if (i > 180) reached = std::max(reached, p[18].x);
    }
    std::printf("  the free end: %.2f m without wind, %.2f m in it\n", hanging, reached);
    CHECK(good && hanging < 0.2f && reached > hanging + 0.4f);
    // a local wind ends at its radius
    h.world.get<Wind>(w)->radius = 2.0f;
    CHECK(length(windAt(h.world, {0, 5, 0}, 1.0)) == 0.0f && length(windAt(h.world, {0, 1, 0}, 1.0)) > 1.0f);
    // a gale on a sheet that weighs nothing does not blow the simulation up
    h.world.get<Wind>(w)->radius = 0.0f;
    h.world.get<Wind>(w)->speed = 80.0f;
    h.world.get<SoftBody>(flag)->mass = 0.01f;
    h.run(3.0f);
    const Bounds b = boundsOf(h.particles(flag));
    CHECK(allFinite(h.particles(flag)) && b.max.x < 1.4f && b.min.x > -2.8f);
}

void testServer() {
    std::printf("jelly on a server\n");
    Host h(true);
    h.box({0, -0.5f, 0}, {40, 1, 40});
    const EntityId jelly = h.entity({0, 2, 0});
    h.put(jelly, Model{static_cast<uint64_t>(BuiltinMesh::Sphere)});
    SoftBody s;
    s.form = static_cast<uint32_t>(SoftBodyForm::Model);
    s.simulate = static_cast<uint32_t>(SoftBodySimulate::Server);
    s.mass = 5.0f, s.stretch = 0.3f, s.airDrag = 0.0f, s.firmness = 0.6f;
    h.put(jelly, s);
    const EntityId clothOfClients = h.entity({5, 2, 0});
    h.put(clothOfClients, SoftBody{});
    h.run(3.0f);
    CHECK(h.system->count() == 1);  // what is for looks is none of its business
    const Bounds rest = boundsOf(h.particles(jelly));
    const Transform t = *h.world.get<Transform>(jelly);
    std::printf("  on the ground: y %.3f .. %.3f, its Transform at %.3f %.3f %.3f\n", rest.min.y, rest.max.y, t.position.x, t.position.y, t.position.z);
    const Vec3 middle = (rest.min + rest.max) * 0.5f;
    CHECK(rest.min.y > -0.02f && rest.min.y < 0.06f && rest.max.y > 0.6f && rest.max.y < 1.05f && rest.max.x - rest.min.x < 1.3f);
    RaycastHit hit;
    CHECK(h.physics.raycast({middle.x, 3, middle.z}, {0, -1, 0}, 10.0f, hit) && hit.entity == jelly && std::abs(hit.distance - (3.0f - rest.max.y)) < 0.1f);
    // and it stands still there
    h.run(1.0f);
    const Bounds later = boundsOf(h.particles(jelly));
    CHECK(std::abs(later.min.x - rest.min.x) < 0.08f && std::abs(later.min.z - rest.min.z) < 0.08f && std::abs(later.max.y - rest.max.y) < 0.05f);
    // a box rests on it and dents it
    const EntityId box = h.box({middle.x, 1.4f, middle.z}, {0.8f, 0.2f, 0.8f}, true, 3.0f);
    h.run(1.0f);
    const float carried = h.world.get<Transform>(box)->position.y;
    const float dented = boundsOf(h.particles(jelly)).max.y;
    std::printf("  a box of 3 kg on it: at %.3f, the jelly %.3f high\n", carried, dented);
    CHECK(carried > 0.3f && dented < rest.max.y + 0.05f);
    h.world.destroy(box);
    h.run(1.0f);
    // pushed: it goes, and its Transform with it
    h.physics.addImpulse(jelly, {15, 0, 0});
    h.run(0.5f);
    const Transform moved = *h.world.get<Transform>(jelly);
    std::printf("  pushed with 15 Ns: %.2f m\n", moved.position.x - t.position.x);
    CHECK(moved.position.x > t.position.x + 0.3f);
    // the pushes and queries of any body work on it
    const auto middleOf = [&] { const Bounds b = boundsOf(h.particles(jelly)); return (b.min + b.max) * 0.5f; };
    EntityId found[4] = {};
    CHECK(h.physics.overlapSphere(middleOf(), 1.0f, found, 4) >= 1 && std::find(found, found + 4, jelly) != found + 4);
    h.run(1.0f);
    float before = middleOf().z;
    for (int i = 0; i < 20; ++i) h.physics.push(jelly, BodyPush::Force, {0, 0, 150}), h.tick();
    CHECK(middleOf().z > before + 0.1f);
    h.run(1.5f);
    before = middleOf().y;
    const Bounds lying = boundsOf(h.particles(jelly));
    h.physics.explode({middleOf().x, lying.min.y - 0.2f, middleOf().z}, 3.0f, 30.0f);
    h.run(0.2f);
    CHECK(middleOf().y > before + 0.3f);
    // a zone notices it
    std::vector<EntityId> entered, exited;
    const EntityId zone = h.entity({-8, 3, 0});
    Collider zoned;
    zoned.shape = static_cast<uint32_t>(ColliderShape::Box);
    zoned.size = {2, 2, 2};
    zoned.center = {};
    zoned.trigger = 1;
    h.put(zone, zoned);
    h.tick();
    h.world.events().subscribe<TriggerEntered>([&](const TriggerEntered& ev) { entered.push_back(ev.entity); }, "test");
    h.world.events().subscribe<TriggerExited>([&](const TriggerExited& ev) { exited.push_back(ev.entity); }, "test");
    h.tick();
    h.world.events().dispatch();
    CHECK(entered.empty());
    // the game puts it somewhere
    *h.world.get<Transform>(jelly) = {{-8, 3, 0}, {}, {1, 1, 1}};
    h.tick();
    const Bounds put = boundsOf(h.particles(jelly));
    CHECK(put.min.x > -8.8f && put.max.x < -7.2f && put.min.y > 2.5f);
    h.tick();
    h.world.events().dispatch();
    CHECK(entered == std::vector<EntityId>{jelly} && exited.empty());
    h.run(2.0f);  // it falls out of it
    h.world.events().dispatch();
    CHECK(exited == std::vector<EntityId>{jelly});

    std::printf("a balloon\n");
    const EntityId balloon = h.entity({3, 1, 3});
    h.put(balloon, Model{static_cast<uint64_t>(BuiltinMesh::Sphere)});
    s.pressure = 2000.0f, s.firmness = 0.1f, s.mass = 0.5f, s.stretch = 0.0f;
    h.put(balloon, s);
    const auto volume = [&](EntityId e) {
        const SoftBodyModel m = makeSoftBodyModel(*h.world.get<SoftBody>(e), std::make_shared<MeshData>([] { MeshData d; builtinMesh(static_cast<uint64_t>(BuiltinMesh::Sphere), d); return d; }()),
                                                  nullptr, nullptr, nullptr, false);
        const std::vector<Vec3> p = h.particles(e);
        float six = 0.0f;
        for (size_t i = 0; i < m.shape->triangles.size(); i += 3) six += dot(cross(p[m.shape->triangles[i]], p[m.shape->triangles[i + 1]]), p[m.shape->triangles[i + 2]]);
        return six / 6.0f;
    };
    h.run(3.0f);
    const float full = volume(balloon);
    h.world.get<SoftBody>(balloon)->pressure = 0.0f;
    h.run(3.0f);
    const float empty = volume(balloon);
    std::printf("  %.3f m3 (a sphere: 0.524) with pressure, %.3f without\n", full, empty);
    CHECK(full > 0.42f && full < 0.85f && empty < full * 0.7f && allFinite(h.particles(balloon)));
    h.world.get<SoftBody>(balloon)->pressure = 2000.0f;  // blown up again
    h.run(2.0f);
    CHECK(std::abs(volume(balloon) - full) < 0.1f);
}

// Nothing inside a body can move or turn it: a balloon in the air does not start to spin, one on the floor does not roll away.
void testFree() {
    std::printf("left alone\n");
    Host h(true);
    h.box({0, -0.5f, 0}, {80, 1, 80});
    const auto balloon = [&](Vec3 at, float pressure, float gravity, uint32_t iterations) {
        const EntityId e = h.entity(at);
        h.put(e, Model{static_cast<uint64_t>(BuiltinMesh::Sphere)});
        SoftBody s;
        s.form = static_cast<uint32_t>(SoftBodyForm::Model);
        s.simulate = static_cast<uint32_t>(SoftBodySimulate::Server);
        s.mass = 0.3f, s.pressure = pressure, s.gravityScale = gravity, s.airDrag = 0.0f, s.firmness = 0.1f, s.stretch = 0.0f;
        s.iterations = iterations;
        h.put(e, s);
        return e;
    };
    const auto speed = [&](EntityId e) {  // of the fastest particle
        std::vector<Vec3> v;
        CHECK(h.soft().velocities(e, v));
        float most = 0.0f;
        for (const Vec3& a : v) most = std::max(most, length(a));
        return most;
    };
    const Vec3 air{0, 5, 0}, floor{10, 0.8f, 0}, fine{20, 0.8f, 0};
    const EntityId floating = balloon(air, 300.0f, 0.0f, 5), lying = balloon(floor, 300.0f, 0.2f, 5), many = balloon(fine, 300.0f, 0.2f, 60);
    // a straight rope has nearly no moment of inertia about its length
    const EntityId rope = h.entity({0, 1, 10}, axisAngle({0, 0, 1}, 1.5f));
    SoftBody r;
    r.form = static_cast<uint32_t>(SoftBodyForm::Rope), r.simulate = static_cast<uint32_t>(SoftBodySimulate::Server);
    r.pins = 0, r.airDrag = 0.0f;
    h.put(rope, r);
    h.run(20.0f);
    const auto moved = [&](EntityId e, Vec3 from) {
        const Bounds b = boundsOf(h.particles(e));
        return std::hypot(0.5f * (b.min.x + b.max.x) - from.x, 0.5f * (b.min.z + b.max.z) - from.z);
    };
    std::printf("  in the air: %.3f m/s, moved %.3f m; on the floor: %.3f m/s, moved %.3f m; with 60 iterations: %.3f m/s, moved %.3f m; rope %.3f m/s\n", speed(floating),
                moved(floating, air), speed(lying), moved(lying, floor), speed(many), moved(many, fine), speed(rope));
    CHECK(speed(floating) < 0.1f && moved(floating, air) < 0.05f);
    CHECK(speed(lying) < 0.4f && moved(lying, floor) < 0.4f);
    CHECK(speed(many) < 1.0f && moved(many, fine) < 1.0f);
    CHECK(allFinite(h.particles(rope)) && moved(rope, {0, 0, 10}) < 5.0f && speed(rope) < 0.5f);
}

void testClientCopy() {
    std::printf("a client's copy of a server's jelly\n");
    Host h(false);
    h.box({0, -0.5f, 0}, {40, 1, 40});
    const EntityId e = h.entity({0, 0.1f, 0});
    h.put(e, Model{static_cast<uint64_t>(BuiltinMesh::Sphere)});
    SoftBody s;
    s.form = static_cast<uint32_t>(SoftBodyForm::Model);
    s.simulate = static_cast<uint32_t>(SoftBodySimulate::Server);
    s.mass = 5.0f, s.airDrag = 0.0f;
    h.put(e, s);
    for (int i = 0; i < 120; ++i) {
        h.world.get<Transform>(e)->position.x = static_cast<float>(i) * kTick;  // what the server sends
        h.tick();
    }
    WorldPosition at;
    Quat turned;
    CHECK(h.soft().placement(e, at, turned));
    std::printf("  the server has it at %.2f, the copy is at %.2f\n", h.world.get<Transform>(e)->position.x, at.x);
    CHECK(std::abs(at.x - h.world.get<Transform>(e)->position.x) < 0.4f);

    std::printf("at rest it costs nothing\n");
    for (const float pressure : {0.0f, 300.0f}) {
        Host server(true), client(false);
        EntityId on[2]{};
        for (Host* w : {&server, &client}) {
            w->box({0, -0.5f, 0}, {40, 1, 40});
            on[w == &client] = w->entity({0, 1.0f, 0});
            w->put(on[w == &client], Model{static_cast<uint64_t>(BuiltinMesh::Sphere)});
            s.pressure = pressure, s.mass = pressure > 0.0f ? 0.5f : 12.0f;
            s.stretch = pressure > 0.0f ? 0.0f : 0.4f, s.firmness = pressure > 0.0f ? 0.1f : 0.5f;
            s.damping = pressure > 0.0f ? 0.5f : 0.1f;
            w->put(on[w == &client], s);
        }
        const auto run = [&](float seconds) {
            float asleep = -1.0f;
            for (int i = 0; i < static_cast<int>(seconds / kTick); ++i) {
                server.tick();
                *client.world.get<Transform>(on[1]) = *server.world.get<Transform>(on[0]);
                client.tick();
                if (!client.soft().sleeping(on[1])) asleep = -1.0f;
                else if (asleep < 0.0f) asleep = static_cast<float>(i) * kTick;
            }
            return asleep;
        };
        const float first = run(30.0f);
        server.physics.addImpulse(on[0], {0, 3.0f * s.mass, 0});  // it wakes with the server's
        const bool woke = run(0.3f) < 0.0f;
        const float again = run(30.0f);
        std::printf("  %.0f Pa: the copy sleeps after %.1f s, and %.1f s after a push\n", pressure, first, again);
        CHECK(first >= 0.0f && woke && again >= 0.0f);
    }
    // it is drawn about its Transform
    DeformedMesh d;
    CHECK(h.system->deformed(e, d) && d.boundsMin.y > -0.4f && d.boundsMax.y < 1.4f && std::abs(d.boundsMin.x + d.boundsMax.x) < 0.8f);
}

// A character of two bones: a box for its body with a cape on its back, held at the shoulders.
struct Wearer final : SkinPoseSource {
    EntityId entity = kInvalidEntity;
    const World* world = nullptr;
    float palette[24] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    bool body = true;
    bool pose(const World&, EntityId e, SkinPose& out) const override {
        if (e != entity) return false;
        out.matrices = palette;
        out.boneCount = 2;
        out.boundsMin = {-1, 0, -1}, out.boundsMax = {1, 2, 1};
        return true;
    }
    bool capsules(const World& w, EntityId e, std::vector<PosedCapsule>& out) const override {
        out.clear();
        if (e != entity || !body) return false;
        const Vec3 at = w.get<Transform>(e)->position;
        out.push_back({at + Vec3{0, 0.4f, 0}, at + Vec3{0, 1.5f, 0}, 0.2f});
        return true;
    }
};

void testCape() {
    std::printf("a cape\n");
    auto mesh = std::make_shared<MeshData>();
    CHECK(builtinMesh(gridMeshId(8, 12), *mesh));  // two sides, like capes are modeled
    for (MeshVertex& v : mesh->vertices) {
        v.position[0] *= 0.6f;
        v.position[1] = 1.5f - (0.5f - v.position[1]) * 1.2f;
        v.position[2] = 0.25f;
    }
    const size_t cape = mesh->vertices.size();
    const MeshData cube = makeCubeMesh();
    for (const MeshVertex& v : cube.vertices) mesh->vertices.push_back(v);
    for (uint32_t i : cube.indices) mesh->indices.push_back(i + static_cast<uint32_t>(cape));
    mesh->boneCount = 2;
    mesh->skin.resize(mesh->vertices.size());
    for (size_t i = 0; i < mesh->skin.size(); ++i) mesh->skin[i] = {{static_cast<uint16_t>(i < cape ? 1 : 0), 0, 0, 0}, {65535, 0, 0, 0}};
    computeBounds(*mesh);

    SoftBodyPaint paint;
    for (size_t i = 0; i < mesh->vertices.size(); ++i) {
        const float* p = mesh->vertices[i].position;
        paint.points.push_back({{p[0], p[1], p[2]}, i >= cape || p[1] > 1.49f ? 0.0f : (1.5f - p[1]) * 0.8f});
    }
    SoftBody s;
    s.form = static_cast<uint32_t>(SoftBodyForm::Model);
    const SoftBodyModel m = makeSoftBodyModel(s, mesh, nullptr, nullptr, &paint, true);
    CHECK(m.shape && m.shape->particles.size() == 9 * 13 && m.shape->boneCount == 2 && m.shape->skinned() && m.followsEntity);  // not the body
    CHECK(m.particleOf[cape] == SoftBodyModel::kNone && m.particleOf[0] != SoftBodyModel::kNone);
    CHECK(!makeSoftBodyModel(s, mesh, nullptr, nullptr, nullptr, true).shape);  // no paint: all of it follows the bones

    // straight on the simulation: the pose of the bones, the reach, the body under it
    JoltPhysicsWorld physics(PhysicsWorld::Role::Client);
    SoftBodies& soft = physics.softBodies();
    SoftBodyDesc desc;
    desc.shape = m.shape;
    desc.tuning = softBodyTuning(s, false);
    desc.wearer = 7;
    CHECK(soft.put(7, desc, {0, 0, 0}, {}));
    float palette[24];
    const Wearer rest;
    std::copy(std::begin(rest.palette), std::end(rest.palette), palette);
    std::vector<WorldPosition> p;
    const SoftBodyCapsule body{{0, 0.4f, 0}, {0, 1.5f, 0}, 0.2f};
    const auto run = [&](int steps, Vec3 at, bool capsules) {
        for (int i = 0; i < steps; ++i) {
            soft.pose(7, palette, at, {}, false);
            soft.setWearerCapsules(7, capsules ? std::span<const SoftBodyCapsule>(&body, 1) : std::span<const SoftBodyCapsule>{});
            soft.step(kTick);
        }
        CHECK(soft.positions(7, p) && allFinite({p.begin(), p.end()}));
    };
    const auto worst = [&](Vec3 shift) {  // how much farther than its reach a point is from where its bone has it
        float w = -FLT_MAX, held = 0.0f;
        for (size_t i = 0; i < p.size(); ++i) {
            const float d = length(p[i] - (m.shape->particles[i] + shift));
            if (m.shape->reach[i] == 0.0f) held = std::max(held, d);
            else w = std::max(w, d - m.shape->reach[i]);
        }
        std::printf("  held points are %.4f m off, others %.4f m past their reach\n", held, w);
        return std::max(held, w);
    };
    run(120, {}, false);
    CHECK(worst({}) < 0.02f);
    // the bone of the cape lifts it 0.3 m
    palette[12 + 7] = 0.3f;
    run(60, {}, false);
    CHECK(worst({0, 0.3f, 0}) < 0.02f);
    palette[12 + 7] = 0.0f;
    // the body steps back into the cape: it is pushed out, not through
    for (int i = 0; i < 30; ++i) palette[12 + 11] = -0.15f * static_cast<float>(i) / 29.0f, run(1, {}, true);
    run(60, {}, true);
    size_t inside = 0;
    for (size_t i = 0; i < p.size(); ++i)
        if (m.shape->reach[i] > 0.25f && p[i].y > 0.4f && p[i].y < 1.4f) inside += std::sqrt(p[i].x * p[i].x + p[i].z * p[i].z) < 0.18f;
    CHECK(inside == 0);

    // drawn: the box with its bone, the cape's held edge with the other
    std::vector<MeshVertex> v;
    Vec3 lo, hi;
    softBodyVertices(s, m, {p.begin(), p.end()}, palette, 2, v, lo, hi);
    CHECK(v.size() == mesh->vertices.size() && std::abs(v[cape].position[1] - mesh->vertices[cape].position[1]) < 1e-5f && std::abs(v[0].position[2] - 0.1f) < 0.02f);
}

void testFrameRates() {
    std::printf("frame rates\n");
    // the same cloth at 30 and at 240 frames per second swings alike: steps are of one length
    float lowest[2];
    int k = 0;
    for (const float dt : {1.0f / 30.0f, 1.0f / 240.0f}) {
        Host h(false);
        const EntityId e = h.entity({0, 0, 0}, axisAngle({1, 0, 0}, 1.5707963f));
        h.put(e, cloth(1, 1, 10, 10, kPinTop));
        h.run(0.6f, dt);
        lowest[k++] = boundsOf(h.particles(e)).min.y;
    }
    std::printf("  lowest point after 0.6 s: %.3f and %.3f\n", lowest[0], lowest[1]);
    CHECK(std::abs(lowest[0] - lowest[1]) < 0.06f && lowest[0] < -0.4f);

    // jelly on a server of 20 ticks a second sags as much as on a client: otherwise the client's copy is pulled into the floor
    float height[2], origin[2];
    k = 0;
    for (const float dt : {1.0f / 20.0f, 1.0f / 60.0f}) {
        Host h(true);
        h.box({0, -0.5f, 0}, {40, 1, 40});
        const EntityId e = h.entity({0, 0.5f, 0});
        h.put(e, Model{static_cast<uint64_t>(BuiltinMesh::Sphere)});
        SoftBody s;
        s.form = static_cast<uint32_t>(SoftBodyForm::Model), s.simulate = static_cast<uint32_t>(SoftBodySimulate::Server);
        s.mass = 12.0f, s.airDrag = 0.0f, s.stretch = 0.4f;
        h.put(e, s);
        h.run(6.0f, dt);
        height[k] = boundsOf(h.particles(e)).max.y;
        origin[k++] = h.world.get<Transform>(e)->position.y;
    }
    std::printf("  jelly at 20 and at 60 ticks a second: %.3f and %.3f m high, its Transform at %.3f and %.3f\n", height[0], height[1], origin[0], origin[1]);
    CHECK(std::abs(height[0] - height[1]) < 0.03f && std::abs(origin[0] - origin[1]) < 0.03f && height[0] > 0.8f);
}

void testFarFromOrigin() {
    std::printf("far from the origin\n");
    // a cloth that hangs by its top edge and swings does the same at the origin and 1200 km from it, and one that falls on a
    // box lies on it (how its folds fall is up to the last bit of rounding anywhere)
    std::vector<Vec3> here;
    for (const WorldPosition& origin : {WorldPosition{}, WorldPosition::at(1000000.3, 0, -700000.7)}) {
        Host h(false);
        const EntityId hanging = h.entity(origin + Vec3{5, 3, 0}, axisAngle({1, 0, 0}, 1.5707963f));
        h.put(hanging, cloth(1, 1, 10, 10, kPinTop));
        h.box(origin + Vec3{0, 0.5f, 0}, {1, 1, 1});
        const EntityId falling = h.entity(origin + Vec3{0, 1.3f, 0}, axisAngle({1, 0, 0}, -1.5707963f));
        h.put(falling, cloth(1.8f, 1.8f, 24, 24, 0));
        h.run(1.5f);
        const std::vector<Vec3> p = h.particles(hanging, origin), lying = h.particles(falling, origin);
        const Bounds b = boundsOf(lying);
        CHECK(!lying.empty() && allFinite(lying) && b.max.y > 0.98f && b.max.y < 1.1f && b.min.y < 0.8f);
        CHECK(!p.empty() && allFinite(p));
        if (here.empty()) {
            here = p;
            continue;
        }
        float off = 0;
        for (size_t i = 0; i < std::min(p.size(), here.size()); ++i) off = std::max(off, length(p[i] - here[i]));
        std::printf("  at most %.2f mm from the cloth at the origin\n", off * 1000.0f);
        CHECK(p.size() == here.size() && off < 0.01f);
    }
}

void testPush() {
    std::printf("a blast\n");
    Host h(false);
    const EntityId e = h.entity({0, 2, 0});
    h.put(e, cloth(1, 1, 10, 10, kPinTop));
    h.run(1.0f);
    h.system->push({0, 1.7f, 0.5f}, 2.0f, 8.0f);
    float far = 0.0f;
    for (int i = 0; i < 20; ++i) h.tick(), far = std::min(far, boundsOf(h.particles(e)).min.z);
    std::printf("  it swings %.2f m away\n", -far);
    CHECK(far < -0.2f);
    CHECK(h.system->particles(12345).empty());
}

}  // namespace

// softbody_tests [name]: one of them only.
// `softbody_tests cost` (a Release build): what a step takes. Not a check: it depends on the machine.
void printCost() {
    std::printf("what a step takes\n");
    const auto time = [](const char* name, bool server, int count, const auto& make) {
        Host h(server);
        h.box({0, -0.5f, 0}, {200, 1, 200});
        for (int i = 0; i < count; ++i) make(h, Vec3{static_cast<float>(i % 8) * 4.0f, 2.0f, static_cast<float>(i / 8) * 4.0f});
        h.run(1.0f);
        const auto start = std::chrono::steady_clock::now();
        h.run(2.0f);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / (2.0 / kTick);
        std::printf("  %-34s %3d  %7.3f ms a step\n", name, count, ms);
    };
    const auto flag = [](Host& h, Vec3 at) {
        SoftBody s;
        s.pins = kPinLeft;
        h.put(h.entity(at), s);
    };
    const auto rope = [](Host& h, Vec3 at) {
        SoftBody s;
        s.form = static_cast<uint32_t>(SoftBodyForm::Rope);
        s.pins = kPinStart;
        h.put(h.entity(at), s);
    };
    const auto ball = [](float pressure) {
        return [pressure](Host& h, Vec3 at) {
            const EntityId e = h.entity(at);
            h.put(e, Model{static_cast<uint64_t>(BuiltinMesh::Sphere)});
            SoftBody s;
            s.form = static_cast<uint32_t>(SoftBodyForm::Model);
            s.simulate = static_cast<uint32_t>(SoftBodySimulate::Server);
            s.mass = pressure > 0.0f ? 0.3f : 5.0f, s.pressure = pressure, s.stretch = 0.4f, s.airDrag = 0.0f;
            h.put(e, s);
        };
    };
    for (const bool windy : {false, true})
        for (const int count : {1, 32})
            time(windy ? "flags in the wind (client)" : "flags (client)", false, count, [&](Host& h, Vec3 at) {
                flag(h, at);
                if (windy && at.x == 0.0f && at.z == 0.0f) h.put(h.entity({}), Wind{});
            });
    for (const int count : {1, 32}) time("ropes (client)", false, count, rope);
    for (const int count : {1, 8}) time("jelly, 1100 points (server)", true, count, ball(0.0f));
    for (const int count : {1, 8}) time("balloons, 1100 points (server)", true, count, ball(300.0f));
}

int main(int argc, char** argv) {
    if (argc > 1 && std::string_view(argv[1]) == "cost") return printCost(), 0;
    const std::pair<const char*, void (*)()> tests[] = {{"shapes", testShapes}, {"paint", testPaint},       {"cloth", testCloth}, {"collision", testCollision},
                                                        {"rope", testRope},     {"wind", testWind},         {"server", testServer}, {"copy", testClientCopy},
                                                        {"cape", testCape},     {"rates", testFrameRates}, {"push", testPush}, {"far", testFarFromOrigin},
                                                        {"free", testFree}};
    // names to run, or names with a - before them to leave out (CMakeLists.txt splits the slow ones off)
    const std::vector<std::string_view> args(argv + 1, argv + argc);
    const bool leaveOut = !args.empty() && args.front().starts_with('-');
    for (const auto& [name, test] : tests) {
        const bool named = std::ranges::any_of(args, [&](std::string_view a) { return a.substr(leaveOut ? 1 : 0) == name; });
        if (!args.empty() && named == leaveOut) continue;
        test();
        std::fflush(stdout);  // a test stopped at its time limit shows how far it got
    }
    return me::testing::report("softbody_tests");
}
