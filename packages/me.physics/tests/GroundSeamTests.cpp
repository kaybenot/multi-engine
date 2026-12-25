// Ground made of pieces: wheels, balls, boxes, cars and characters cross the seams of meshes whose Collider is seamless and of
// terrains side by side as if they were one, while curbs, cliffs and ledges stay what they are. docs/design/ground-seams.md
//   ground_seam_tests [--print]
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/Math.h"
#include "me/physics/CollisionMesh.h"
#include "me/physics/HeightFieldCollision.h"
#include "me/physics/JoltPhysics.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

using namespace me;

static int g_failures = 0;
static bool g_print = false;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

namespace {

constexpr float kDt = 1.0f / 60.0f;
constexpr float kPiece = 16.0f;  // m a side of a piece of ground
constexpr float kRadius = 0.35f;

// What physics looks for in package me.terrain's component.
struct Terrain {
    uint64_t data = 0;
    uint32_t collision = 1;
    float friction = 0.6f;
};

const ComponentRegistry& registry() {
    static const ComponentRegistry* reg = [] {
        auto* r = new ComponentRegistry();
        registerBuiltins(*r);
        registerPhysicsComponents(*r);
        r->add<Terrain>("MultiEngine.Terrain", {
                                                   ME_FIELD_ASSET(Terrain, data, Reliable, ME_ASSET_TYPE(Unknown)),
                                                   ME_FIELD(Terrain, collision, UInt, None),
                                                   ME_FIELD(Terrain, friction, Float, None),
                                               });
        r->finalize();
        return r;
    }();
    return *reg;
}

enum Asset : uint64_t { kFlat = 1, kFlatSplit, kFlatBothSides, kLong, kCurb, kCurbSplit, kUp, kDown, kFlatTerrain, kHillTerrain };

using Height = std::function<float(float, float)>;

// A piece of ground from (0, 0): 2 m triangles. `split`: every triangle has vertices of its own, as at hard edges.
CollisionMesh piece(float size, const Height& height, bool split = false, const std::vector<float>& extraX = {}) {
    std::vector<float> xs, zs;
    for (float v = 0.0f; v <= size; v += 2.0f) xs.push_back(v), zs.push_back(v);
    xs.insert(xs.end(), extraX.begin(), extraX.end());
    std::sort(xs.begin(), xs.end());
    CollisionMesh m;
    const auto nx = static_cast<uint32_t>(xs.size());
    for (const float z : zs)
        for (const float x : xs) m.vertices.push_back({x, height(x, z), z});
    for (uint32_t z = 0; z + 1 < zs.size(); ++z)
        for (uint32_t x = 0; x + 1 < nx; ++x) {
            const uint32_t a = z * nx + x, b = a + 1, c = a + nx, d = c + 1;
            m.indices.insert(m.indices.end(), {a, c, b, b, c, d});
        }
    if (split) {
        CollisionMesh own;
        for (const uint32_t i : m.indices) {
            own.indices.push_back(static_cast<uint32_t>(own.vertices.size()));
            own.vertices.push_back(m.vertices[i]);
        }
        return own;
    }
    return m;
}

float curb(float x, float) { return x > 8.0005f ? 0.2f : 0.0f; }  // a step of 20 cm (almost upright) in the middle

void writeAssets(const AssetDatabase& assets) {
    const auto flat = [](float, float) { return 0.0f; };
    const auto write = [&](uint64_t id, const CollisionMesh& m) { CHECK(writeCollisionMesh(assets.importedPath(id, ".col"), m)); };
    write(kFlat, piece(kPiece, flat));
    write(kFlatSplit, piece(kPiece, flat, true));
    CollisionMesh both = piece(kPiece, flat);
    for (size_t i = 0, n = both.indices.size(); i < n; i += 3)
        for (const size_t k : {0, 2, 1}) both.indices.push_back(both.indices[i + k]);
    write(kFlatBothSides, both);
    write(kLong, piece(256.0f, flat));
    write(kCurb, piece(kPiece, curb, false, {8.001f}));
    write(kCurbSplit, piece(kPiece, curb, true, {8.001f}));
    write(kUp, piece(kPiece, [](float x, float) { return 0.1f * x; }));
    write(kDown, piece(kPiece, [](float x, float) { return 0.1f * (kPiece - x); }));
    HeightFieldCollision hf;
    hf.samples = 9;
    hf.cellSize = 2.0f;
    hf.heights.assign(81, 0.0f);
    CHECK(writeHeightFieldCollision(assets.importedPath(kFlatTerrain, ".hcol"), hf));
    for (size_t z = 0; z < 9; ++z)
        for (size_t x = 0; x < 9; ++x) hf.heights[z * 9 + x] = x == 4 ? 1.0f : 0.0f;  // a ridge inside, level at its border
    CHECK(writeHeightFieldCollision(assets.importedPath(kHillTerrain, ".hcol"), hf));
}

struct Ride {
    float up = 0.0f;       // the fastest it moved up or down (m/s)
    float high = -1.0e9f;  // m above and below where it began
    float low = 1.0e9f;
    float slowest = 1.0e9f;  // m/s along x
    Vec3 end;
};

struct Scene {
    World world{registry()};
    JoltPhysicsWorld physics{PhysicsWorld::Role::Server};

    template <class T>
    T& at(EntityId e) { return *world.get<T>(e); }
    EntityId create(Vec3 position) {
        const EntityId e = world.create();
        world.add<Transform>(e)->position = position;
        return e;
    }
    EntityId mesh(uint64_t asset, Vec3 position, bool seamless) {
        const EntityId e = create(position);
        Collider c;
        c.shape = static_cast<uint32_t>(ColliderShape::Mesh);
        c.mesh = asset;
        c.seamless = seamless;
        *world.add<Collider>(e) = c;
        return e;
    }
    EntityId terrain(uint64_t asset, Vec3 position) {
        const EntityId e = create(position);
        world.add<Terrain>(e)->data = asset;
        return e;
    }
    void tiles(uint64_t asset, int count, bool seamless) {
        for (int z = -1; z <= 1; ++z)
            for (int x = 0; x < count; ++x) mesh(asset, {static_cast<float>(x) * kPiece, 0, static_cast<float>(z) * kPiece}, seamless);
    }
    EntityId body(Vec3 position, const Collider& c, Vec3 velocity, float spin = 0.0f) {
        const EntityId e = create(position);
        *world.add<Collider>(e) = c;
        RigidBody rb;
        rb.mass = 20.0f;
        rb.friction = 1.0f;
        rb.linearDamping = rb.angularDamping = 0.0f;
        rb.maxAngularSpeed = 0.0f;
        rb.velocity = velocity;
        rb.angularVelocity = {0, 0, spin};
        rb.smoothContacts = 1;
        *world.add<RigidBody>(e) = rb;
        return e;
    }
    EntityId ball(Vec3 position, float speed) {
        Collider c;
        c.shape = static_cast<uint32_t>(ColliderShape::Sphere);
        c.radius = kRadius;
        c.center = {};
        return body(position, c, {speed, 0, 0}, -speed / kRadius);
    }
    EntityId wheel(Vec3 position, float speed) {
        Collider c;
        c.shape = static_cast<uint32_t>(ColliderShape::Cylinder);
        c.radius = kRadius;
        c.height = 0.25f;
        c.center = {};
        c.rotation = {std::sqrt(0.5f), 0, 0, std::sqrt(0.5f)};
        const EntityId e = body(position, c, {speed, 0, 0}, -speed / kRadius);
        at<RigidBody>(e).lockAxes = 1u << 2 | 1u << 3 | 1u << 4;  // it does not fall over
        return e;
    }
    void tick() {
        physics.sync(world, kDt);
        physics.step(world, kDt);
        world.events().endFrame();
    }
    // Until it is past `x`, or for some seconds.
    Ride ride(EntityId e, float x, float seconds) {
        Ride r;
        const float from = at<Transform>(e).position.y;
        for (int i = 0; i < static_cast<int>(seconds / kDt) && at<Transform>(e).position.x < x; ++i) {
            tick();
            const Vec3 p = at<Transform>(e).position, v = at<RigidBody>(e).velocity;
            r.up = std::max(r.up, std::abs(v.y));
            r.high = std::max(r.high, p.y - from);
            r.low = std::min(r.low, p.y - from);
            r.slowest = std::min(r.slowest, v.x);
            r.end = p;
        }
        return r;
    }
};

void show(const char* what, const Ride& r) {
    if (g_print) std::printf("  %-44s up/down %6.3f m/s, %7.1f .. %7.1f mm, slowest %6.2f m/s, ends at %.2f %.2f %.2f\n", what, r.up, r.low * 1000, r.high * 1000, r.slowest, r.end.x, r.end.y, r.end.z);
}
bool level(const Ride& r, float speed) { return r.up < 0.02f && r.high < 0.001f && r.low > -0.001f && r.slowest > speed - 0.05f; }

// ---------------------------------------------------------------- level ground

void testWheels() {
    using Put = EntityId (Scene::*)(Vec3, float);
    const std::pair<const char*, Put> movers[] = {{"ball", &Scene::ball}, {"wheel", &Scene::wheel}};
    const std::pair<const char*, std::function<void(Scene&)>> grounds[] = {
        {"one mesh", [](Scene& s) { s.mesh(kLong, {0, 0, -120}, false); }},
        {"seamless pieces", [](Scene& s) { s.tiles(kFlat, 16, true); }},
        {"seamless, vertices of their own", [](Scene& s) { s.tiles(kFlatSplit, 16, true); }},
        {"seamless, seen from both sides", [](Scene& s) { s.tiles(kFlatBothSides, 16, true); }},
        {"seamless, every other one mirrored",
         [](Scene& s) {
             for (int z = -1; z <= 1; ++z)
                 for (int x = 0; x < 16; ++x) {
                     const float side = x % 2 ? -1.0f : 1.0f;
                     const EntityId e = s.mesh(kFlat, {static_cast<float>(x + (x % 2)) * kPiece, 0, static_cast<float>(z) * kPiece}, true);
                     s.at<Transform>(e).scale = {side, 1, 1};
                 }
         }},
        {"seamless parts of one body",
         [](Scene& s) {
             const EntityId ground = s.create({});
             *s.world.add<RigidBody>(ground) = RigidBody{};
             s.at<RigidBody>(ground).motion = static_cast<uint32_t>(BodyMotion::Static);
             for (int z = -1; z <= 1; ++z)
                 for (int x = 0; x < 16; ++x) {
                     const EntityId e = s.mesh(kFlat, {}, true);
                     s.at<Collider>(e).body = ground;
                     Attachment a;
                     a.parent = ground;
                     a.localPosition = {static_cast<float>(x) * kPiece, 0, static_cast<float>(z) * kPiece};
                     *s.world.add<Attachment>(e) = a;
                 }
         }},
        {"terrains",
         [](Scene& s) {
             for (int z = -1; z <= 1; ++z)
                 for (int x = 0; x < 16; ++x) s.terrain(kFlatTerrain, {static_cast<float>(x) * kPiece, 0, static_cast<float>(z) * kPiece});
         }},
    };
    for (const auto& [mover, put] : movers)
        for (const auto& [ground, make] : grounds)
            for (const float speed : {5.0f, 15.0f, 40.0f, 60.0f})
                for (const float z : {7.1f, 16.0f}) {  // the second one also rolls along a seam
                    Scene s;
                    make(s);
                    const Ride r = s.ride((s.*put)({5.3f, kRadius, z}, speed), 200.0f, 5.0f);
                    show((std::string(mover) + ", " + ground).c_str(), r);
                    // (inside one mesh Jolt itself leaves a millimeter now and then)
                    const bool good = std::strcmp(ground, "one mesh") == 0 ? r.up < 0.5f && r.high < 0.02f : level(r, speed);
                    CHECK(good);
                    if (!good) std::printf("  %s on %s at %g m/s, z %g\n", mover, ground, speed, z);
                }
    // What it is for: without the option the seams throw them up.
    for (const auto& [mover, put] : movers) {
        Scene s;
        s.tiles(kFlat, 16, false);
        const Ride r = s.ride((s.*put)({5.3f, kRadius, 7.1f}, 40.0f), 200.0f, 5.0f);
        show((std::string(mover) + ", pieces with borders").c_str(), r);
        CHECK(r.high > 0.3f);
    }
    // the option can be changed while the game runs
    Scene s;
    s.tiles(kFlat, 16, false);
    const EntityId ball = s.ball({5.3f, kRadius, 7.1f}, 40.0f);
    s.tick();
    for (const EntityId e : s.world.entitiesWith(registry().idOf(kColliderName)))
        if (e != ball) s.at<Collider>(e).seamless = 1;
    CHECK(level(s.ride(ball, 200.0f, 5.0f), 40.0f));
}

void testUneven() {
    // the next piece is 1 cm higher or lower: no jump
    for (const float step : {0.01f, -0.01f}) {
        Scene s;
        s.mesh(kFlat, {0, 0, 0}, true);
        s.mesh(kFlat, {kPiece, step, 0}, true);
        const Ride r = s.ride(s.ball({5.3f, kRadius, 7.1f}, 20.0f), 30.0f, 3.0f);
        show(step > 0 ? "ball, 1 cm up" : "ball, 1 cm down", r);
        CHECK(r.high < 0.02f && r.low > -0.02f && r.slowest > 19.0f);
    }
    // up a slope and down again: the pieces meet at a ridge, or in a valley. As one mesh does.
    for (const bool ridge : {true, false}) {
        Scene s;
        s.mesh(ridge ? kUp : kDown, {0, 0, 0}, true);
        s.mesh(ridge ? kDown : kUp, {kPiece, 0, 0}, true);
        const Ride r = s.ride(s.ball({5.3f, (ridge ? 0.53f : 1.07f) + kRadius * 1.005f, 7.1f}, 10.0f), 28.0f, 4.0f);
        show(ridge ? "ball over a ridge" : "ball through a valley", r);
        CHECK(r.end.x >= 28.0f && r.slowest > 6.0f);
        const float ground = ridge ? 0.1f * (32.0f - r.end.x) : 0.1f * (r.end.x - 16.0f);
        CHECK(r.end.y > ground + 0.3f && r.high < 1.6f);
    }
}

// A box that stands or slides across a seam.
void testBoxes() {
    Collider c;
    c.size = {1.0f, 0.4f, 1.0f};
    c.center = {};
    {
        Scene s;
        s.tiles(kFlat, 3, true);
        const EntityId box = s.body({16.1f, 0.2f, 0.1f}, c, {});
        for (int i = 0; i < 180; ++i) s.tick();
        const Vec3 p = s.at<Transform>(box).position;
        CHECK(std::abs(p.x - 16.1f) < 0.002f && std::abs(p.y - 0.2f) < 0.01f && std::abs(p.z - 0.1f) < 0.002f);
        BodyState state;
        CHECK(s.physics.bodyState(box, state) && state.sleeping);
    }
    Scene s;
    s.tiles(kFlat, 8, true);
    const EntityId box = s.body({5.3f, 0.2f, 7.1f}, c, {30, 0, 0});
    s.at<RigidBody>(box).friction = 0.0f;
    const Ride r = s.ride(box, 110.0f, 5.0f);
    show("a box sliding", r);
    CHECK(r.high < 0.005f && r.low > -0.025f && r.slowest > 29.5f);
}

// ---------------------------------------------------------------- real edges

void testCurbs() {
    // A curb inside a piece stops a ball that rolls slowly against it and throws a fast one up, with the option as without it.
    for (const uint64_t asset : {kCurb, kCurbSplit}) {
        Ride rides[2][2];
        for (const int seamless : {0, 1})
            for (const int fast : {0, 1}) {
                Scene s;
                s.mesh(asset, {0, 0, 0}, seamless != 0);
                rides[seamless][fast] = s.ride(s.ball({5.3f, kRadius, 7.1f}, fast ? 12.0f : 1.0f), 14.0f, 4.0f);
                show(fast ? "a fast ball at a curb" : "a slow ball at a curb", rides[seamless][fast]);
            }
        for (const int seamless : {0, 1}) {
            CHECK(rides[seamless][0].end.x < 8.0f && rides[seamless][0].slowest < 0.1f);
            CHECK(rides[seamless][1].high > 0.15f && rides[seamless][1].slowest < 11.5f);
        }
        for (const int fast : {0, 1}) {
            CHECK(std::abs(rides[0][fast].end.x - rides[1][fast].end.x) < 0.01f);
            CHECK(std::abs(rides[0][fast].high - rides[1][fast].high) < 0.01f);
        }
    }
    // the ridge of a hill inside a terrain: a ball does not get through
    Scene s;
    for (int i = 0; i < 2; ++i) s.terrain(kHillTerrain, {static_cast<float>(i) * kPiece, 0, 0});
    const Ride r = s.ride(s.ball({11.0f, kRadius, 7.1f}, 3.0f), 40.0f, 3.0f);
    show("a ball at a hill", r);
    CHECK(r.end.x < 24.0f && r.end.y > 0.3f);
}

void testCliffs() {
    // Where nothing goes on, a ball rolls over the edge and falls, a box standing halfway over it stays.
    for (const int kind : {0, 1, 2}) {  // a real border, a seamless one, a terrain
        Scene s;
        if (kind < 2) s.mesh(kFlat, {0, 0, 0}, kind == 1);
        else s.terrain(kFlatTerrain, {0, 0, 0});
        const Ride r = s.ride(s.ball({12.0f, kRadius, 7.1f}, 5.0f), 30.0f, 2.0f);
        show("a ball over a cliff", r);
        CHECK(r.high < 0.005f && r.end.y < -5.0f && r.end.x > 16.4f);

        Collider c;
        c.size = {1.0f, 0.4f, 1.0f};
        c.center = {};
        const EntityId box = s.body({15.7f, 0.2f, 4.0f}, c, {});
        for (int i = 0; i < 180; ++i) s.tick();
        CHECK(std::abs(s.at<Transform>(box).position.y - 0.2f) < 0.01f);
    }
}

// ---------------------------------------------------------------- cars and characters

void testCar() {
    // The engine's own vehicles look for the ground under their wheels in another way (a cast): seams never moved them.
    Ride rides[2];
    for (const int pieces : {0, 1}) {
        Scene s;
        if (pieces) s.tiles(kFlat, 16, false);
        else s.mesh(kLong, {0, 0, -120}, false);
        const EntityId car = s.create({5.3f, 0, 7.1f});
        s.at<Transform>(car).rotation = quatFromYawPitchRoll(-1.5707963f);  // forward (-Z) is +X
        Collider c;
        c.size = {1.8f, 0.5f, 4.0f};
        c.center = {0, 0.55f, 0};
        *s.world.add<Collider>(car) = c;
        RigidBody rb;
        rb.mass = 1400.0f;
        *s.world.add<RigidBody>(car) = rb;
        *s.world.add<Vehicle>(car) = Vehicle{};
        for (int i = 0; i < 4; ++i) {
            const EntityId e = s.create({});
            Attachment a;
            a.parent = car;
            a.localPosition = {i % 2 == 0 ? -0.8f : 0.8f, 0.35f, i < 2 ? -1.35f : 1.35f};
            *s.world.add<Attachment>(e) = a;
            VehicleWheel wheel;
            wheel.drive = i < 2 ? 0.0f : 1.0f;
            *s.world.add<VehicleWheel>(e) = wheel;
        }
        for (int i = 0; i < 60; ++i) s.tick();  // it settles
        s.at<RigidBody>(car).velocity = {40, 0, 0};
        s.tick();
        rides[pieces] = s.ride(car, 200.0f, 6.0f);
        show(pieces ? "a car, pieces" : "a car, one mesh", rides[pieces]);
    }
    CHECK(rides[0].end.x > 150.0f && rides[1].end.x > 150.0f);
    CHECK(rides[1].up < rides[0].up + 0.02f && rides[1].high < rides[0].high + 0.005f);
}

void testCharacter() {
    float oneHigh = 0.0f, oneSlowest = 0.0f;  // on one mesh: it hovers a little over what it stands on
    for (const int kind : {0, 1, 2, 3}) {
        Scene s;
        if (kind == 0) s.mesh(kLong, {0, 0, -120}, false);
        else if (kind < 3) s.tiles(kFlat, 6, kind == 2);
        else
            for (int z = -1; z <= 1; ++z)
                for (int x = 0; x < 6; ++x) s.terrain(kFlatTerrain, {static_cast<float>(x) * kPiece, 0, static_cast<float>(z) * kPiece});
        const EntityId e = s.create({5.3f, 0.0f, 7.1f});
        CharacterController cc;
        cc.moveSpeed = 12.0f;
        *s.world.add<CharacterController>(e) = cc;
        float high = 0.0f, last = 0.0f, slowest = 1.0e9f;
        MoveIntent intent;
        intent.x = 1.0f;
        for (int i = 0; i < 300; ++i) {
            s.physics.sync(s.world, kDt);
            const CharacterState state = s.physics.moveCharacter(e, cc, intent, kDt);
            s.physics.writeCharacter(s.world, e, state, {1, 0, 0});
            const Vec3 p = s.at<Transform>(e).position;
            high = std::max(high, std::abs(p.y));
            if (i > 60) slowest = std::min(slowest, (p.x - last) / kDt);
            last = p.x;
        }
        if (g_print) std::printf("  a character: %.1f mm up or down, slowest %.2f m/s\n", high * 1000.0f, slowest);
        if (kind == 0) oneHigh = high, oneSlowest = slowest;
        CHECK(oneSlowest > 11.0f);
        if (kind != 1) CHECK(std::abs(high - oneHigh) < 0.002f && slowest > oneSlowest - 0.1f);
        else CHECK(high > 0.02f);  // (what it is for)
    }
    // It walks over a ridge and through a valley, stands on the ridge without sinking in, and does not walk through a curb.
    for (const int kind : {0, 1, 2, 3}) {
        Scene s;
        if (kind < 3) {
            s.mesh(kind == 1 ? kDown : kUp, {0, 0, 0}, true);
            s.mesh(kind == 1 ? kUp : kDown, {kPiece, 0, 0}, true);
        } else {
            s.mesh(kFlat, {0, 0, 0}, true);
            s.mesh(kFlat, {kPiece, 0.6f, 0}, true);
            s.mesh(kCurb, {kPiece - 8.0f, 0, 0}, true);
        }
        const float x = kind == 2 ? kPiece : 5.3f;
        const EntityId e = s.create({x, kind == 3 ? 0.0f : kind == 1 ? 0.1f * (kPiece - x) : 0.1f * x, 7.1f});
        CharacterController cc;
        cc.stepHeight = kind == 3 ? 0.1f : cc.stepHeight;
        *s.world.add<CharacterController>(e) = cc;
        MoveIntent intent;
        intent.x = kind == 2 ? 0.0f : 1.0f;
        float worst = 0.0f;
        for (int i = 0; i < 150; ++i) {
            s.physics.sync(s.world, kDt);
            const CharacterState state = s.physics.moveCharacter(e, cc, intent, kDt);
            s.physics.writeCharacter(s.world, e, state, {intent.x, 0, 0});
            const Vec3 p = s.at<Transform>(e).position;
            const float side = std::abs(p.x - kPiece);
            worst = std::max(worst, std::abs(p.y - (kind == 1 ? 0.1f * side : 0.1f * (kPiece - side))));
        }
        const Vec3 p = s.at<Transform>(e).position;
        if (g_print) std::printf("  a character %d: %.1f mm off the ground, ends at %.2f %.2f\n", kind, worst * 1000.0f, p.x, p.y);
        if (kind == 3) CHECK(p.x < kPiece);
        else CHECK(worst < 0.06f && (kind == 2 ? std::abs(p.x - kPiece) < 0.01f : p.x > 19.0f));
    }
}

}  // namespace

int main(int argc, char** argv) {
    g_print = argc > 1 && std::strcmp(argv[1], "--print") == 0;
    const std::filesystem::path root = std::filesystem::temp_directory_path() / ("me_ground_seams_" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(root / "Assets");
    {
        AssetDatabase assets;
        std::string error;
        CHECK(assets.open(root, &error));
        setActiveAssets(&assets);
        writeAssets(assets);
        const std::pair<const char*, void (*)()> tests[] = {{"wheels and balls", testWheels}, {"uneven pieces", testUneven}, {"boxes", testBoxes}, {"curbs", testCurbs},
                                                            {"cliffs", testCliffs},           {"cars", testCar},             {"characters", testCharacter}};
        for (const auto& [name, test] : tests) {
            test();
            std::printf("%s\n", name);
        }
        AssetManager::instance().waitIdle();
        unregisterPhysicsAssetLoaders();
        setActiveAssets(nullptr);
    }
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::printf(g_failures ? "%d checks failed\n" : "all ground seam tests passed\n", g_failures);
    return g_failures ? 1 : 0;
}
