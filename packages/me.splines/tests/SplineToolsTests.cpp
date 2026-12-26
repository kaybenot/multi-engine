// Things along a curve (package me.splines): where objects stand, a mesh bent along a curve, boxes to bump into and to walk
// on, entities that move along it on a server and on clients.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

#include "../src/SplineFollowSystem.h"
#include "me/navigation/NavMesh.h"
#include "me/navigation/NavMeshBuild.h"
#include "me/navigation/NavQuery.h"
#include "me/packages/Package.h"
#include "me/physics/JoltPhysics.h"
#include "me/physics/PhysicsComponents.h"
#include "me/runtime/WorldHost.h"
#include "me/splines/AlongSpline.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"
#include "me/world/ComponentRegistry.h"
#include "me/world/World.h"

namespace me {
std::unique_ptr<Package> createSplinesPackage();
}

using namespace me;

namespace {

constexpr float kTick = 1.0f / 30.0f;
float apart(Vec3 a, Vec3 b) { return std::sqrt(distanceSq(a, b)); }

SplineShape shapeOf(const std::vector<Vec3>& points, bool closed = false, SplineKind kind = SplineKind::CatmullRom) {
    SplineShape s;
    for (const Vec3& p : points) s.points.push_back({p, 0.0f});
    s.closed = closed;
    s.kind = kind;
    return s;
}
std::shared_ptr<const SplineCurve> curveOf(const std::vector<Vec3>& points, bool closed = false, SplineKind kind = SplineKind::CatmullRom) {
    return SplineCurve::build(shapeOf(points, closed, kind));
}
const std::vector<Vec3> kStraight{{0, 0, 0}, {0, 0, -10}};
const std::vector<Vec3> kWay{{0, 0, 0}, {10, 2, -10}, {25, 3, -5}, {40, 0, -20}};
const std::vector<Vec3> kRing{{10, 0, 0}, {0, 0, -10}, {-10, 0, 0}, {0, 0, 10}};

// ================================================================================ objects

void testObjects() {
    std::printf("objects\n");
    const auto line = curveOf(kStraight);
    SplineObjects s;
    s.spacing = 3.0f;
    std::vector<SplineObject> o = objectsAlong(*line, s);  // 10 m: three steps of 3.33 m
    CHECK(o.size() == 4 && apart(o.front().position, {0, 0, 0}) < 1e-3f && apart(o.back().position, {0, 0, -10}) < 1e-3f);
    s.flags = kSplineKeepSpacing;
    o = objectsAlong(*line, s);
    CHECK(o.size() == 4 && std::abs(o[3].position.z + 9.0f) < 1e-3f);
    s.start = 1.0f;
    s.end = 2.5f;
    o = objectsAlong(*line, s);  // 6.5 m
    CHECK(o.size() == 3 && std::abs(o[0].position.z + 1.0f) < 1e-3f && std::abs(o[2].position.z + 7.0f) < 1e-3f);
    s.offset = {2.0f, 0.5f, 0.25f};  // right of the way to -Z is +X
    o = objectsAlong(*line, s);
    CHECK(!o.empty() && apart(o[0].position, {2.0f, 0.5f, -0.75f}) < 1e-3f);

    // nothing sensible: nothing, and no endless work
    s = {};
    for (const float bad : {0.0f, -1.0f, NAN}) {
        s.spacing = bad;
        CHECK(objectsAlong(*line, s).empty());
    }
    s.spacing = 1e-30f;
    CHECK(objectsAlong(*line, s).size() < 1100000);
    s.spacing = 100.0f;
    CHECK(objectsAlong(*line, s).size() == 2);  // one at each end
    s.start = 20.0f;
    CHECK(objectsAlong(*line, s).empty());

    // round a closed curve every gap is the same, the one at the start too
    const auto ring = curveOf(kRing, true);
    s = {};
    s.spacing = 2.0f;
    o = objectsAlong(*ring, s);
    CHECK(o.size() == static_cast<size_t>(std::round(ring->length() / 2.0f)));
    for (size_t i = 0; i < o.size(); ++i) CHECK(std::abs(apart(o[i].position, o[(i + 1) % o.size()].position) - ring->length() / static_cast<float>(o.size())) < 0.06f);

    // turned: standing straight, or with the curve
    const auto hill = curveOf({{0, 0, 0}, {0, 10, -10}});
    s = {};
    o = objectsAlong(*hill, s);
    CHECK(apart(rotate(o[0].rotation, {0, 1, 0}), {0, 1, 0}) < 1e-3f && apart(forwardOf(o[0].rotation), {0, 0, -1}) < 1e-3f);
    s.align = static_cast<uint32_t>(SplineAlign::Along);
    o = objectsAlong(*hill, s);
    CHECK(apart(forwardOf(o[0].rotation), normalize(Vec3{0, 1, -1})) < 1e-3f);
    s.align = static_cast<uint32_t>(SplineAlign::Keep);
    s.rotation = {0.0f, 1.0f, 0.0f};
    o = objectsAlong(*hill, s);
    CHECK(angleBetween(o[0].rotation, quatFromYawPitchRoll(1.0f)) < 1e-3f);

    // variety: within what is asked, the same every time, another with another seed
    const auto way = curveOf(kWay);
    s = {};
    s.spacing = 0.5f;
    s.scaleMin = 0.5f;
    s.scaleMax = 2.0f;
    s.randomAside = 1.0f;
    s.randomYaw = 0.5f;
    const std::vector<SplineObject> a = objectsAlong(*way, s), b = objectsAlong(*way, s);
    ++s.seed;
    const std::vector<SplineObject> c = objectsAlong(*way, s);
    CHECK(a.size() == b.size() && a.size() == c.size() && a.size() > 90);
    float low = 9.0f, high = 0.0f, off = 0.0f, different = 0.0f;
    for (size_t i = 0; i < a.size(); ++i) {
        CHECK(a[i].position.x == b[i].position.x && a[i].scale == b[i].scale);
        low = std::min(low, a[i].scale);
        high = std::max(high, a[i].scale);
        off = std::max(off, apart(a[i].position, way->at(way->closest(a[i].position)).position));
        different += std::abs(a[i].scale - c[i].scale);
    }
    CHECK(low >= 0.5f && low < 0.7f && high <= 2.0f && high > 1.8f && off <= 1.001f && off > 0.8f && different > 1.0f);
}

// ================================================================================ a bent mesh

// Every edge of a closed mesh is used by two triangles, once each way, vertices at one place being one.
bool closedSurface(const std::vector<BentMesh>& parts) {
    std::map<std::pair<std::tuple<int, int, int>, std::tuple<int, int, int>>, int> edges;
    for (const BentMesh& part : parts) {
        const auto place = [&](uint32_t i) {
            const float* p = part.mesh.vertices[i].position;
            const auto r = [](float v) { return static_cast<int>(std::lround(v * 200.0f)); };
            return std::tuple{r(p[0] + part.origin.x), r(p[1] + part.origin.y), r(p[2] + part.origin.z)};
        };
        for (size_t t = 0; t + 2 < part.mesh.indices.size(); t += 3)
            for (int k = 0; k < 3; ++k) {
                const auto from = place(part.mesh.indices[t + static_cast<size_t>(k)]), to = place(part.mesh.indices[t + static_cast<size_t>((k + 1) % 3)]);
                if (from != to) ++edges[{from, to}], --edges[{to, from}];
            }
    }
    return std::all_of(edges.begin(), edges.end(), [](const auto& e) { return e.second == 0; });
}

void testBentMesh() {
    std::printf("a bent mesh\n");
    MeshData cube = makeCubeMesh();
    SplineMesh s;
    CHECK(std::abs(lengthAlong(cube, 0) - 1.0f) < 1e-6f);

    // on a straight line: the model as it is, one behind the other
    const auto line = curveOf(kStraight);
    std::vector<BentMesh> bent = bendAlong(*line, s, cube);
    CHECK(bent.size() == 1 && bent[0].mesh.vertices.size() == 10 * cube.vertices.size() && bent[0].mesh.indices.size() == 10 * cube.indices.size());
    CHECK(closedSurface(bent));
    CHECK(apart(bent[0].origin + bent[0].mesh.boundsMin, {-0.5f, 0, -10}) < 1e-3f && apart(bent[0].origin + bent[0].mesh.boundsMax, {0.5f, 1, 0}) < 1e-3f);
    for (size_t i = 0; i < cube.vertices.size(); ++i) {  // (turned by nothing, moved half a piece)
        const MeshVertex &v = bent[0].mesh.vertices[i], &m = cube.vertices[i];
        CHECK(apart({v.position[0], v.position[1], v.position[2]}, {m.position[0], m.position[1], m.position[2] - 0.5f}) < 1e-3f);
        CHECK(apart({v.normal[0], v.normal[1], v.normal[2]}, {m.normal[0], m.normal[1], m.normal[2]}) < 1e-3f && v.uv[0] == m.uv[0]);
    }

    // triangles look outwards wherever the curve goes, and along both axes of the model
    const auto way = curveOf(kWay);
    for (const uint32_t axis : {0u, 1u}) {
        s = {};
        s.axis = axis;
        s.scale = 0.5f;
        s.offset = {0.2f, 0.1f, 0.0f};
        bent = bendAlong(*way, s, cube);
        CHECK(bent.size() == 2 && closedSurface(bent));
        float length = 0.0f;
        for (const BentMesh& part : bent)
            for (size_t t = 0; t + 2 < part.mesh.indices.size(); t += 3) {
                Vec3 p[3], n{};
                for (size_t k = 0; k < 3; ++k) {
                    const MeshVertex& v = part.mesh.vertices[part.mesh.indices[t + k]];
                    p[k] = {v.position[0], v.position[1], v.position[2]};
                    n = n + Vec3{v.normal[0], v.normal[1], v.normal[2]};
                    length = std::max(length, way->closest(part.origin + p[k]));
                    CHECK(std::abs(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2] - 1.0f) < 1e-3f);
                }
                CHECK(dot(cross(p[1] - p[0], p[2] - p[0]), n) > 0.0f);
            }
        CHECK(std::abs(length - way->length()) < 0.05f);
    }

    // pieces: fitted, of their own length, a part of the curve only
    s = {};
    s.length = 3.0f;
    SplinePieces pieces = piecesAlong(*line, s, 1.0f);
    CHECK(pieces.count == 3 && std::abs(pieces.length - 10.0f / 3.0f) < 1e-4f);
    s.flags = kSplineKeepSpacing;
    s.start = 1.5f;
    pieces = piecesAlong(*line, s, 1.0f);
    CHECK(pieces.count == 2 && pieces.length == 3.0f && pieces.start == 1.5f);
    s.start = 8.0f;
    CHECK(piecesAlong(*line, s, 1.0f).count == 0 && bendAlong(*line, s, cube).empty());
    s = {};
    s.scale = 0.0f;
    CHECK(bendAlong(*line, s, cube).empty() && bendAlong(*line, SplineMesh{}, MeshData{}).empty());

    // materials stay together, simplified copies come along
    const auto half = static_cast<uint32_t>(cube.indices.size() / 2 / 3 * 3), all = static_cast<uint32_t>(cube.indices.size());
    cube.submeshes = {{0, half, 11}, {half, all - half, 22}};
    MeshLod lod;
    lod.error = 0.1f;
    lod.indices.assign(cube.indices.begin(), cube.indices.begin() + 6);
    lod.parts = {{0, 3, 11}, {3, 3, 22}};
    cube.lods.push_back(lod);
    bent = bendAlong(*line, SplineMesh{}, cube);
    CHECK(bent.size() == 1 && bent[0].mesh.submeshes.size() == 2 && bent[0].mesh.submeshes[1].material == 22 && bent[0].mesh.submeshes[1].firstIndex == 10 * half);
    CHECK(bent[0].mesh.lods.size() == 1 && bent[0].mesh.lods[0].indices.size() == 60 && bent[0].mesh.lods[0].parts.size() == 2 && bent[0].mesh.lods[0].parts[1].firstIndex == 30);
    // with vertices of their own, which come after all those of the full meshes
    MeshData grown = cube;
    const auto own = static_cast<uint32_t>(cube.vertices.size());
    for (const uint32_t v : {0u, 1u, 2u}) grown.lodVertices.push_back(cube.vertices[v]);
    grown.lods[0].indices = {own, own + 1, own + 2, 0, 1, 2};
    bent = bendAlong(*line, SplineMesh{}, grown);
    CHECK(bent.size() == 1 && bent[0].mesh.vertices.size() == size_t{own} * 10 && bent[0].mesh.lodVertices.size() == 30);
    for (uint32_t k = 0; k < 10; ++k)
        for (uint32_t i = 0; i < 3; ++i) {
            const uint32_t at = bent[0].mesh.lods[0].indices[k * 3 + i];
            CHECK(at == own * 10 + k * 3 + i && std::memcmp(&bent[0].mesh.lodVertices[at - own * 10], &bent[0].mesh.vertices[k * own + i], sizeof(MeshVertex)) == 0);
        }

    // meshes made while running are found by their id until they are removed
    const uint64_t id = addRuntimeMesh(std::make_shared<const MeshData>(bent[0].mesh)), other = addRuntimeMesh(std::make_shared<const MeshData>(cube));
    MeshData found;
    CHECK(id && other && id != other && builtinMesh(id, found) && found.vertices.size() == bent[0].mesh.vertices.size());
    removeRuntimeMesh(id);
    CHECK(!builtinMesh(id, found) && builtinMesh(other, found));
    removeRuntimeMesh(other);
}

// ================================================================================ a world

ComponentRegistry& registry() {
    static ComponentRegistry r;
    static bool made = false;
    if (!made) {
        made = true;
        registerBuiltins(r);
        registerPhysicsComponents(r);
        registerSplineToolComponents(r);
        r.finalize();
    }
    return r;
}

class Host final : public WorldHost {
public:
    explicit Host(bool server) : server_(server), world(registry()), physics(server ? PhysicsWorld::Role::Server : PhysicsWorld::Role::Client), system(*this) {}
    World& hostWorld() override { return world; }
    const World& hostWorld() const override { return world; }
    bool hostIsServer() const override { return server_; }
    double hostTime() const override { return 0.0; }
    bool hostPaused() const override { return paused; }
    bool hostTransform(EntityId e, Transform& out) const override {
        const auto* t = world.get<Transform>(e);
        if (t) out = *t;
        return t != nullptr;
    }
    void hostDrivesTransform(EntityId e, bool drives) override { driven[e] = drives; }
    PhysicsWorld* hostPhysics() const override { return const_cast<JoltPhysicsWorld*>(&physics); }
    void addHostSystem(std::unique_ptr<HostSystem>) override {}
    const SystemSchedule& hostSystems() const override { return schedule_; }

    void run(float seconds) {
        for (float t = 0.0f; t < seconds - 1e-4f; t += kTick) {
            system.update(world, kTick);
            physics.sync(world, kTick);
            physics.step(world, kTick);
            world.events().endFrame();
        }
    }
    template <class T>
    T& put(EntityId e, const T& value) {
        return *world.add<T>(e) = value;
    }
    EntityId entity(Vec3 at, Quat rotation = {}) {
        const EntityId e = world.create();
        put(e, Transform{at, rotation, {1, 1, 1}});
        return e;
    }
    EntityId curve(const std::vector<Vec3>& points, Vec3 at = {}, Quat rotation = {}) {
        const EntityId e = entity(at, rotation);
        Spline s;
        s.count = static_cast<uint32_t>(points.size());
        for (size_t i = 0; i < points.size(); ++i) s.points[i] = {points[i], 0.0f};
        put(e, s);
        return e;
    }
    EntityId ball(Vec3 at) {
        const EntityId e = entity(at);
        Collider c;
        c.shape = static_cast<uint32_t>(ColliderShape::Sphere);
        c.radius = 0.4f;
        c.center = {};
        put(e, c);
        RigidBody b;
        b.mass = 5.0f;
        b.angularDamping = 1000.0f;
        put(e, b);
        return e;
    }
    Vec3 at(EntityId e) const { return world.get<Transform>(e)->position; }

private:
    bool server_;
    SystemSchedule schedule_;

public:
    bool paused = false;
    std::unordered_map<EntityId, bool> driven;
    World world;
    JoltPhysicsWorld physics;
    SplineFollowSystem system;
};

void testCollision() {
    std::printf("collision\n");
    Host h(true);
    // a bridge 40 m long at 5 m, turned and moved with its curve's entity
    const EntityId way = h.curve({{0, 0, 0}, {0, 0, -40}}, {100, 5, 0}, quatFromYawPitchRoll(-1.5707963f));  // to +X
    const EntityId bridge = h.entity({});
    SplineMesh m;
    m.spline = way;
    m.collision = static_cast<uint32_t>(SplineCollision::Box);
    m.collisionSize = {4.0f, 1.0f, 0.0f};
    m.collisionCenter = {0.0f, -0.5f, 0.0f};
    h.put(bridge, m);
    CHECK(collidersAlong(*h.world.splines().curve(h.world, way), m).size() == 5);  // straight: 8 m each
    const EntityId on = h.ball({120, 7, 1.5f}), beside = h.ball({120, 7, 3.0f});
    h.run(2.0f);
    CHECK(std::abs(h.at(on).y - 5.4f) < 0.05f && h.at(beside).y < 0.0f);
    RaycastHit hit;
    CHECK(h.physics.raycast({130, 20, 0}, {0, -1, 0}, 100.0f, hit) && hit.entity == bridge && std::abs(hit.distance - 15.0f) < 0.02f);
    CHECK(!h.physics.raycast({141, 20, 0}, {0, -1, 0}, 100.0f, hit) && !h.physics.raycast({130, 20, 2.2f}, {0, -1, 0}, 100.0f, hit));

    // the curve's entity moves: the bridge too
    h.world.get<Transform>(way)->position.y = 8.0f;
    h.world.destroy(on);
    h.run(0.1f);
    CHECK(h.physics.raycast({130, 20, 0}, {0, -1, 0}, 100.0f, hit) && std::abs(hit.distance - 12.0f) < 0.02f);

    // posts: capsules and boxes, only where objects stand
    const EntityId posts = h.entity({});
    SplineObjects o;
    o.spline = way;
    o.spacing = 10.0f;
    o.offset = {10.0f, 0.0f, 0.0f};  // right of the way to +X is +Z
    o.collision = static_cast<uint32_t>(SplineCollision::Capsule);
    o.collisionSize = {1.0f, 4.0f, 0.0f};
    o.collisionCenter = {0.0f, 2.0f, 0.0f};
    h.put(posts, o);
    h.run(0.1f);
    CHECK(h.physics.raycast({110, 20, 10}, {0, -1, 0}, 100.0f, hit) && hit.entity == posts && std::abs(hit.distance - 8.0f) < 0.02f);
    CHECK(!h.physics.raycast({115, 20, 10}, {0, -1, 0}, 100.0f, hit) && !h.physics.raycast({110.45f, 11.9f, 9.0f}, {0, 0, 1}, 5.0f, hit));
    h.world.get<SplineObjects>(posts)->collision = static_cast<uint32_t>(SplineCollision::Box);
    h.run(0.1f);
    CHECK(h.physics.raycast({110.45f, 11.9f, 9.9f}, {0, -1, 0}, 5.0f, hit) == false);  // (a box without depth has none)
    h.world.get<SplineObjects>(posts)->collisionSize.z = 1.0f;
    h.run(0.1f);
    CHECK(h.physics.raycast({110.45f, 11.9f, 9.0f}, {0, 0, 1}, 5.0f, hit) && std::abs(hit.distance - 0.5f) < 0.02f);
    h.world.destroy(posts);
    h.run(0.1f);
    CHECK(!h.physics.raycast({110.45f, 11.9f, 9.0f}, {0, 0, 1}, 5.0f, hit));

    // on a bend the boxes follow it closely: no hole along the middle, and none is long
    const auto bend = curveOf(kWay);
    SplineMesh rail;
    rail.collision = static_cast<uint32_t>(SplineCollision::Box);
    rail.collisionSize = {0.3f, 0.3f, 0.0f};
    rail.collisionCenter = {};
    const std::vector<StaticCapsule> boxes = collidersAlong(*bend, rail);
    CHECK(boxes.size() > 10 && boxes.size() < 200);
    for (float d = 0.0f; d <= bend->length(); d += 0.1f) {
        const Vec3 p = bend->at(d).position;
        CHECK(std::any_of(boxes.begin(), boxes.end(), [&](const StaticCapsule& c) {
            const Vec3 q = rotate(conjugate(c.rotation), p - c.foot) - Vec3{0.0f, c.box.y, 0.0f};
            return std::abs(q.x) <= c.box.x && std::abs(q.y) <= c.box.y && std::abs(q.z) <= c.box.z + 1e-3f;
        }));
    }
}

void testNavigation() {
    std::printf("navigation\n");
    Host h(true);
    const EntityId floor = h.entity({0, 0, 0});
    Collider c;
    c.shape = static_cast<uint32_t>(ColliderShape::Box);
    c.size = {40.0f, 1.0f, 40.0f};
    c.center = {0.0f, -0.5f, 0.0f};
    h.put(floor, c);
    // a bridge at 5 m over the floor, and posts that stand on it
    const EntityId way = h.curve({{-15, 5, 0}, {15, 5, 0}});
    SplineMesh m;
    m.collision = static_cast<uint32_t>(SplineCollision::Box);
    m.collisionSize = {4.0f, 0.5f, 0.0f};
    m.collisionCenter = {0.0f, -0.25f, 0.0f};
    h.put(way, m);
    const EntityId posts = h.entity({});
    SplineObjects o;
    o.spline = h.curve({{-10, 0, 10}, {10, 0, 10}});
    o.spacing = 10.0f;
    o.collision = static_cast<uint32_t>(SplineCollision::Box);
    o.collisionSize = {2.0f, 3.0f, 2.0f};
    o.collisionCenter = {0.0f, 1.5f, 0.0f};
    h.put(posts, o);
    const nav::BakeInput in = nav::gatherBakeInput(h.world, NavigationSettings{}, nullptr);
    nav::NavMeshBake bake;
    nav::BakeProgress progress;
    CHECK(in.placed.size() == 1 && nav::bakeNavMesh(in, nullptr, bake, &progress));
    if (bake.agents.empty()) return;
    const nav::NavMeshPtr mesh = nav::createNavMesh(bake.agents[0], bake.tileSize, 0);
    nav::NavQuery query;
    CHECK(mesh && query.init(mesh.get()));
    nav::NavPoint at;
    CHECK(query.samplePosition({0, 5, 0}, 0.5f, nav::AreaFilter{}, at));     // on the bridge
    CHECK(query.samplePosition({0, 0, 0}, 0.5f, nav::AreaFilter{}, at));     // and under it
    CHECK(!query.samplePosition({0, 0, 10}, 0.5f, nav::AreaFilter{}, at));   // not in a post
    CHECK(!query.samplePosition({0, 3, 10}, 0.5f, nav::AreaFilter{}, at));   // nor on it
    CHECK(query.samplePosition({5, 0, 10}, 0.5f, nav::AreaFilter{}, at));    // but between them
    const uint64_t stamp = nav::bakeInputStamp(h.world, NavigationSettings{}, nullptr);
    CHECK(stamp == nav::bakeInputStamp(h.world, NavigationSettings{}, nullptr));
    h.world.get<SplineObjects>(posts)->spacing = 5.0f;
    CHECK(stamp != nav::bakeInputStamp(h.world, NavigationSettings{}, nullptr));
}

// ================================================================================ followers

void testDistances() {
    std::printf("followers: where they are\n");
    const auto line = curveOf(kStraight);
    const auto distance = [&](SplineFollow s, float time) {
        s.time = time;
        return followedDistance(*line, s);
    };
    const auto near = [](float a, float b) { return std::abs(a - b) < 1e-3f; };
    SplineFollow s;
    s.speed = 2.0f;
    CHECK(near(distance(s, 1), 2) && near(distance(s, 6), 2));  // round again
    s.mode = static_cast<uint32_t>(SplineFollowMode::PingPong);
    CHECK(near(distance(s, 4), 8) && near(distance(s, 6), 8) && near(distance(s, 9), 2) && near(distance(s, 11), 2));
    s.mode = static_cast<uint32_t>(SplineFollowMode::Once);
    CHECK(near(distance(s, 4), 8) && near(distance(s, 60), 10) && near(distance(s, -3), 0));
    s.speed = -2.0f;  // from the end to the start
    CHECK(near(distance(s, 0), 10) && near(distance(s, 1), 8) && near(distance(s, 9), 0));
    s.mode = static_cast<uint32_t>(SplineFollowMode::Loop);
    CHECK(near(distance(s, 1), 8) && near(distance(s, 6), 8));
    s.duration = 4.0f;
    CHECK(near(distance(s, 1), 2.5f) && near(distance(s, 5), 2.5f));
    s.progress = internCurve(Curve::eased({{0.0f, 0.0f}, {1.0f, 1.0f}}));
    CHECK(near(distance(s, 2), 5) && distance(s, 0.4f) < 0.5f);
    s.duration = NAN;
    s.speed = NAN;
    CHECK(near(distance(s, 1), 0) && near(distance(SplineFollow{}, NAN), 0));
}

void testFollowers() {
    std::printf("followers\n");
    Host server(true), client(false);
    for (Host* h : {&server, &client}) {
        const EntityId way = h->curve(kStraight, {0, 3, 0});
        const EntityId a = h->entity({}), b = h->entity({}), target = h->entity({5, 3, -2});
        SplineFollow s;
        s.spline = way;
        s.mode = static_cast<uint32_t>(SplineFollowMode::Once);
        h->put(a, s);
        s.run = static_cast<uint32_t>(SplineFollowRun::Clients);
        s.offset = {0.0f, 1.0f, 0.0f};
        h->put(b, s);
        h->run(1.0f);
        const bool serves = h == &server;
        // each side moves its own, nobody the other's
        CHECK(apart(h->at(a), serves ? Vec3{0, 3, -2} : Vec3{}) < 0.02f && apart(h->at(b), serves ? Vec3{} : Vec3{0, 4, -2}) < 0.02f);
        const EntityId mine = serves ? a : b;
        auto* follow = h->world.get<SplineFollow>(mine);
        CHECK(std::abs(follow->time - 1.0f) < 1e-3f && h->driven.contains(b) == !serves);
        follow->paused = 1;
        h->run(1.0f);
        CHECK(std::abs(h->at(mine).z + 2.0f) < 0.02f);
        follow->paused = 0;
        follow->lookAt = target;
        follow->offset = {};
        h->paused = true;
        h->run(1.0f);
        CHECK(std::abs(h->at(mine).z + 2.0f) < 0.02f);
        h->paused = false;
        follow->time = 1.0f - kTick;
        h->run(kTick);
        CHECK(apart(forwardOf(h->world.get<Transform>(mine)->rotation), {1, 0, 0}) < 0.02f);  // to the right
        h->run(20.0f);
        CHECK(apart(h->at(mine), {0, 3, -10}) < 1e-3f);
        if (!serves) {
            CHECK(h->driven[b]);
            h->world.get<SplineFollow>(b)->run = 0;
            h->run(kTick);
            CHECK(!h->driven[b]);
        }
        // its own curve would go with it: nothing happens
        const EntityId own = h->curve(kStraight);
        h->put(own, SplineFollow{});
        h->world.get<SplineFollow>(own)->run = serves ? 0 : 1;
        h->run(1.0f);
        CHECK(apart(h->at(own), {}) < 1e-6f);
    }
    // something lies on a platform that goes up
    const EntityId lift = server.entity({}), way = server.curve({{50, 0, 0}, {50, 10, 0}});
    Collider c;
    c.shape = static_cast<uint32_t>(ColliderShape::Box);
    c.size = {4.0f, 0.5f, 4.0f};
    c.center = {0.0f, -0.25f, 0.0f};
    server.put(lift, c);
    RigidBody body;
    body.motion = 1;
    server.put(lift, body);
    SplineFollow s;
    s.spline = way;
    s.align = static_cast<uint32_t>(SplineAlign::Keep);
    s.mode = static_cast<uint32_t>(SplineFollowMode::Once);
    server.put(lift, s);
    server.run(kTick);
    const EntityId rider = server.ball({50, 0.5f, 0});
    server.run(6.0f);
    CHECK(std::abs(server.at(lift).y - 10.0f) < 0.01f && std::abs(server.at(rider).y - 10.4f) < 0.1f);
}

// 1000 km from the origin, where a float has steps of 6 cm: as smooth and as solid as anywhere else.
void testFarAway() {
    std::printf("far away\n");
    Host h(true);
    const WorldPosition far = WorldPosition::at(1.0e6 + 0.02, 5.0, -1.0e6 - 0.01);
    const EntityId way = h.curve({{0, 0, 0}, {0, 0, -20}});
    h.world.get<Transform>(way)->position = far;
    const EntityId rider = h.entity({}), bridge = h.entity({});
    SplineFollow s;
    s.spline = way;
    s.speed = 0.3f;  // 1 cm a tick
    h.put(rider, s);
    SplineMesh m;
    m.spline = way;
    m.collision = static_cast<uint32_t>(SplineCollision::Box);
    m.collisionCenter = {0.0f, -0.5f, 0.0f};
    h.put(bridge, m);
    const EntityId ball = h.entity({});
    h.world.get<Transform>(ball)->position = far + Vec3{0.45f, 1.0f, -10.0f};
    Collider c;
    c.shape = static_cast<uint32_t>(ColliderShape::Sphere);
    c.radius = 0.4f;
    c.center = {};
    h.put(ball, c);
    RigidBody b;
    b.angularDamping = 1000.0f;
    h.put(ball, b);
    for (int i = 0; i < 60; ++i) {
        const WorldPosition before = h.world.get<Transform>(rider)->position;
        h.run(kTick);
        if (i > 0) CHECK(std::abs((before - h.world.get<Transform>(rider)->position).z - 0.01f) < 1e-3f);
    }
    CHECK(std::abs((h.world.get<Transform>(ball)->position - far).y - 0.4f) < 0.05f);  // on the edge, 5 cm from the side
}

}  // namespace

int main() {
    const std::unique_ptr<Package> package = createSplinesPackage();  // (what stands along curves collides)
    testObjects();
    testBentMesh();
    testCollision();
    testNavigation();
    testDistances();
    testFollowers();
    testFarAway();
    return me::testing::report();
}
