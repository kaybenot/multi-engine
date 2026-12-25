// Collision of a large world of terrains: only what is needed is in memory (PhysicsSettings::terrainCollisionMemory),
// and everything collides and answers as if all of it were. docs/design/terrain-streaming.md
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <thread>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/Math.h"
#include "me/physics/HeightFieldCollision.h"
#include "me/physics/JoltPhysics.h"
#include "me/physics/SoftBodies.h"
#include "me/world/Builtins.h"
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

namespace {

constexpr float kDt = 1.0f / 30.0f;

float length(Vec3 v) { return std::sqrt(lengthSq(v)); }

constexpr int kSide = 16;         // terrains a side
constexpr uint32_t kSamples = 129;
constexpr float kCell = 2.0f;
constexpr float kSize = (kSamples - 1) * kCell;  // 256 m: a world of 4 x 4 km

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

float ground(float x, float z) { return 12.0f * std::sin(x * 0.011f) * std::cos(z * 0.013f) + 3.0f * std::sin(x * 0.05f + z * 0.03f); }
uint64_t assetOf(int x, int z) { return 1000 + static_cast<uint64_t>(z * kSide + x); }

void writeTerrains(const AssetDatabase& assets, float lift = 0.0f, int onlyX = -1) {
    HeightFieldCollision hf;
    hf.samples = kSamples;
    hf.cellSize = kCell;
    hf.heights.resize(size_t{kSamples} * kSamples);
    for (int tz = 0; tz < kSide; ++tz)
        for (int tx = 0; tx < kSide; ++tx) {
            if (onlyX >= 0 && tx != onlyX) continue;
            for (uint32_t z = 0; z < kSamples; ++z)
                for (uint32_t x = 0; x < kSamples; ++x)
                    hf.heights[z * kSamples + x] = lift + ground(static_cast<float>(tx) * kSize + static_cast<float>(x) * kCell, static_cast<float>(tz) * kSize + static_cast<float>(z) * kCell);
            std::string error;
            CHECK(writeHeightFieldCollision(assets.importedPath(assetOf(tx, tz), ".hcol"), hf, &error));
        }
}

struct Scene {
    explicit Scene(uint32_t megabytes, PhysicsWorld::Role role = PhysicsWorld::Role::Server) : world(registry()), physics(role, settings(megabytes)) {
        for (int z = 0; z < kSide; ++z)
            for (int x = 0; x < kSide; ++x) {
                const EntityId e = world.create();
                world.add<Transform>(e)->position = {static_cast<float>(x) * kSize, 0, static_cast<float>(z) * kSize};
                world.add<Terrain>(e)->data = assetOf(x, z);
            }
        physics.sync(world, kDt);
    }
    static PhysicsSettings settings(uint32_t megabytes) {
        PhysicsSettings s;
        s.terrainCollisionMemory = megabytes;
        return s;
    }
    EntityId ball(Vec3 position, Vec3 velocity = {}) {
        const EntityId e = world.create();
        world.add<Transform>(e)->position = position;
        Collider c;
        c.shape = static_cast<uint32_t>(ColliderShape::Sphere);
        c.radius = 0.5f;
        c.center = {};
        *world.add<Collider>(e) = c;
        RigidBody rb;
        rb.mass = 10;
        rb.velocity = velocity;
        rb.continuous = 1;
        rb.friction = 1.0f;
        rb.angularDamping = 5.0f;
        *world.add<RigidBody>(e) = rb;
        return e;
    }
    void tick() {
        physics.sync(world, kDt);
        physics.step(world, kDt);
        world.events().endFrame();
    }
    Vec3 position(EntityId e) { return world.get<Transform>(e)->position; }
    size_t terrains() { return physics.bodyCount() - others; }
    size_t others = 0;
    World world;
    JoltPhysicsWorld physics;
};

bool same(const RaycastHit& a, const RaycastHit& b) {
    return a.entity == b.entity && std::abs(a.distance - b.distance) < 1e-3f && length(a.point - b.point) < 1e-3f && length(a.normal - b.normal) < 1e-3f;
}

// A sphere cast that grazes a hill at the seam of two terrains (about one in 10 000) stops at a different place depending on
// which of the two it looked at first: it skims the ground for meters. Both answers are right when the sphere touches the
// ground at both places and does not sink into it on the way from one to the other.
bool sameCast(Vec3 from, Vec3 dir, float radius, const RaycastHit& a, const RaycastHit& b) {
    if (same(a, b)) return true;
    const Vec3 way = normalize(dir);
    const float first = std::min(a.distance, b.distance), last = std::max(a.distance, b.distance);
    // Jolt solves for the sphere's way in floats: distance^2 against radius^2, so a cast of kilometers is decimeters off
    const float exact = 0.05f + 6e-7f * last * last / (2.0f * radius);
    for (const RaycastHit* h : {&a, &b})
        if (std::abs(length(from + way * h->distance - h->point) - radius) > exact || std::abs(h->point.y - ground(h->point.x, h->point.z)) > 0.05f) return false;
    for (float d = first; d < last; d += 0.5f) {
        const Vec3 center = from + way * d;
        for (float z = -radius; z <= radius; z += 0.25f)
            for (float x = -radius; x <= radius; x += 0.25f) {
                const Vec3 below{center.x + x, ground(center.x + x, center.z + z), center.z + z};
                if (below.y > center.y || length(below - center) < radius - exact) return false;
            }
    }
    return true;
}

void testFiles(const AssetDatabase& assets) {
    HeightFieldCollision hf;
    std::string error;
    const std::filesystem::path file = assets.importedPath(assetOf(0, 0), ".hcol");
    CHECK(readHeightFieldCollision(file, hf, &error, true) && hf.samples == kSamples && hf.heights.empty() && hf.minHeight > -16.0f && hf.maxHeight < 16.0f && hf.minHeight < hf.maxHeight);
    // a file of an older engine (version 1): no heights in the header
    const std::filesystem::path old = file.parent_path() / "old.hcol";
    {
        std::ofstream out(old, std::ios::binary);
        const char magic[7] = {'M', 'E', 'H', 'C', 'O', 'L', 1};
        const uint32_t samples = 2;
        const float values[5] = {4.0f, 1, 2, 3, kHeightFieldHole};
        out.write(magic, 7);
        out.write(reinterpret_cast<const char*>(&samples), 4);
        out.write(reinterpret_cast<const char*>(values), sizeof(values));
    }
    CHECK(readHeightFieldCollision(old, hf, &error) && hf.cellSize == 4.0f && hf.heights == std::vector<float>({1, 2, 3, kHeightFieldHole}) && hf.minHeight == -FLT_MAX);
    CHECK(writeHeightFieldCollision(old, hf, &error) && readHeightFieldCollision(old, hf, &error) && hf.minHeight == 1.0f && hf.maxHeight == 3.0f);
}

void testQueries() {
    Scene all(0), some(1);
    CHECK(all.terrains() == kSide * kSide);
    CHECK(some.terrains() == 0);
    std::mt19937 random(7);
    std::uniform_real_distribution<float> at(0.0f, kSide * kSize), up(20.0f, 200.0f), way(-1.0f, 1.0f), far(10.0f, 3000.0f);
    // straight down: one terrain is enough
    RaycastHit a, b;
    CHECK(some.physics.raycast({300, 100, 300}, {0, -1, 0}, 1000, b) && all.physics.raycast({300, 100, 300}, {0, -1, 0}, 1000, a) && same(a, b));
    CHECK(some.terrains() == 1);
    // a level ray above every hill needs none
    CHECK(!some.physics.raycast({1, 50, 1}, {1, 0, 1}, 6000, b));
    CHECK(some.terrains() == 1);
    // a long ray that hits soon does not load what is behind the hit
    CHECK(some.physics.raycast({300, 60, 300}, {0.3f, -1, 0.2f}, 5000, b) && some.terrains() <= 2);
    int hits = 0;
    for (int i = 0; i < 400; ++i) {
        const Vec3 from{at(random), up(random), at(random)}, dir{way(random), way(random) * 0.2f - 0.1f, way(random)};
        const float distance = far(random);
        const bool ha = all.physics.raycast(from, dir, distance, a), hb = some.physics.raycast(from, dir, distance, b);
        CHECK(ha == hb && (!ha || same(a, b)));
        hits += ha;
        const bool sa = all.physics.sphereCast(from, 2.0f, dir, distance, a), sb = some.physics.sphereCast(from, 2.0f, dir, distance, b);
        CHECK(sa == sb && (!sa || sameCast(from, dir, 2.0f, a, b)));
        RaycastHit la[32], lb[32];
        const size_t na = all.physics.raycastAll(from, dir, distance, la, 32), nb = some.physics.raycastAll(from, dir, distance, lb, 32);
        CHECK(na == nb);
        for (size_t k = 0; k < std::min(na, nb); ++k) CHECK(same(la[k], lb[k]));
        EntityId ea[32], eb[32];
        const Vec3 center{from.x, ground(from.x, from.z), from.z};
        const size_t oa = all.physics.overlapSphere(center, 40, ea, 32), ob = some.physics.overlapSphere(center, 40, eb, 32);
        CHECK(oa == ob && oa > 0 && std::equal(ea, ea + std::min(oa, ob), eb));
        if (i % 10 == 0) some.tick();
    }
    CHECK(hits > 100);
    // odd questions
    CHECK(!some.physics.raycast({0, 0, 0}, {1, 0, 0}, 0, b));
    some.physics.raycast({-1e8f, 10, 0}, {1, 0, 0}, 1e30f, b);
    some.physics.raycast({NAN, 10, 0}, {1, 0, 0}, 100, b);
    // what was asked about long ago goes away
    for (int i = 0; i < 200; ++i) some.tick();
    CHECK(some.terrains() < 60 && some.terrains() > 0);
}

void testThreads() {
    Scene all(0), some(1);
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&, t] {
            std::mt19937 random(static_cast<unsigned>(t));
            std::uniform_real_distribution<float> at(0.0f, kSide * kSize), way(-1.0f, 1.0f);
            for (int i = 0; i < 300; ++i) {
                const Vec3 from{at(random), 60, at(random)}, dir{way(random), -0.2f, way(random)};
                RaycastHit a, b;
                const bool ha = all.physics.raycast(from, dir, 500, a), hb = some.physics.raycast(from, dir, 500, b);
                if (ha != hb || (ha && !same(a, b))) ++wrong;
            }
        });
    for (std::thread& t : threads) t.join();
    CHECK(wrong == 0);
}

void testBodies() {
    Scene all(0), some(1);
    // one falls on every other terrain, one is as fast as a bullet, one is teleported
    std::vector<EntityId> a, b;
    for (int i = 0; i < 12; ++i) {
        const Vec3 at{100.0f + static_cast<float>(i) * 300.0f, 40, 2000}, speed{i % 3 == 0 ? 150.0f : 0.0f, 0, i % 4 == 1 ? -90.0f : 0.0f};
        a.push_back(all.ball(at, speed));
        b.push_back(some.ball(at, speed));
    }
    all.others = some.others = 12;
    for (int i = 0; i < 600; ++i) {
        all.tick();
        some.tick();
        if (i == 300) {
            all.world.get<Transform>(a[5])->position = {700, 30, 300};
            some.world.get<Transform>(b[5])->position = {700, 30, 300};
        }
        if (i > 300 && i % 60 == 0)
            for (size_t k = 0; k < b.size(); ++k) {
                const Vec3 p = some.position(b[k]);
                if (p.x > 0 && p.x < kSide * kSize) CHECK(p.y > ground(p.x, p.z) - 0.5f);
            }
    }
    for (size_t k = 0; k < a.size(); ++k) {
        const Vec3 pa = all.position(a[k]), pb = some.position(b[k]);
        CHECK(length(pa - pb) < 5.0f);  // (the order of bodies differs, and balls on hills roll their own way)
    }
    CHECK(some.terrains() < 40);
}

// Objects spawned all over the map in one step: everything under them is read then, and they land on it.
void testScattered() {
    for (const uint32_t megabytes : {1u, 4u}) {
        Scene s(megabytes);
        std::vector<EntityId> balls;
        for (int z = 0; z < kSide; ++z)
            for (int x = 0; x < kSide; ++x) {
                const Vec3 at{(static_cast<float>(x) + 0.37f) * kSize, 0, (static_cast<float>(z) + 0.61f) * kSize};
                balls.push_back(s.ball({at.x, ground(at.x, at.z) + 1.5f, at.z}));
            }
        for (int i = 0; i < 90; ++i) s.tick();
        int off = 0;
        for (const EntityId e : balls) {
            const Vec3 p = s.position(e);
            const float above = p.y - ground(p.x, p.z);
            if (above < 0.3f || above > 1.0f) ++off;  // (its middle is 0.5 m over a slope, a little more where it hops)
        }
        CHECK(off == 0);
    }
}

void testSleepers() {
    Scene s(1);
    const EntityId ball = s.ball({640, 20, 640});
    s.world.get<Collider>(ball)->shape = static_cast<uint32_t>(ColliderShape::Box);  // (a ball rolls on)
    s.others = 1;
    BodyState state;
    for (int i = 0; i < 900; ++i) {
        s.tick();
        if (s.physics.bodyState(ball, state) && state.sleeping) break;
    }
    CHECK(state.sleeping);
    const Vec3 rest = s.position(ball);
    // the game looks everywhere else, for longer than an unused terrain stays: the ground under it is dropped
    RaycastHit hit;
    for (int i = 0; i < 400; ++i) {
        for (int k = 0; k < 6; ++k) s.physics.raycast({2100.0f + static_cast<float>((i + k) % 7) * kSize, 100, 200.0f + static_cast<float>(i % 15) * kSize}, {0, -1, 0}, 1000, hit);
        s.tick();
    }
    CHECK(s.physics.bodyState(ball, state) && state.sleeping && length(s.position(ball) - rest) < 1e-4f);
    s.physics.push(ball, BodyPush::Impulse, {0, 30, 0});
    for (int i = 0; i < 300; ++i) s.tick();
    CHECK(length(s.position(ball) - rest) < 3.0f && s.position(ball).y > ground(s.position(ball).x, s.position(ball).z));
}

// A character runs through the world: the same way, on the server and predicted on a client.
void testCharacter() {
    Scene all(0), some(1), client(1, PhysicsWorld::Role::Client);
    CharacterController cc;
    cc.moveSpeed = 60.0f;
    cc.maxSlope = 89.0f;
    std::vector<Vec3> at[3];
    int n = 0;
    size_t most = 0;
    for (Scene* s : {&all, &some, &client}) {
        const EntityId e = s->world.create();
        s->world.add<Transform>(e)->position = {200, 30, 200};
        *s->world.add<CharacterController>(e) = cc;
        MoveIntent intent;
        intent.x = 0.8f;
        intent.z = 0.6f;
        for (int i = 0; i < 1500; ++i) {
            s->physics.sync(s->world, kDt, nullptr, e);
            const CharacterState state = s->physics.moveCharacter(e, cc, intent, kDt);
            s->physics.writeCharacter(s->world, e, state, {intent.x, 0, intent.z});
            s->physics.step(s->world, kDt);
            at[n].push_back(state.position);
            if (s == &some) most = std::max(most, s->physics.bodyCount());
        }
        ++n;
    }
    CHECK(at[0].back().x > 2000.0f);
    float apart = 0, apartClient = 0;
    for (size_t i = 0; i < at[0].size(); ++i) {
        apart = std::max(apart, length(at[0][i] - at[1][i]));
        apartClient = std::max(apartClient, length(at[0][i] - at[2][i]));
    }
    CHECK(apart < 1e-3f && apartClient < 1e-3f);
    CHECK(most < 50);
}

// Sculpted while the world runs: the new ground is there, streamed or not.
void testChanged(const AssetDatabase& assets) {
    for (const uint32_t limit : {0u, 1u}) {
        writeTerrains(assets);
        AssetManager::instance().invalidateAll();
        Scene s(limit);
        RaycastHit before, after;
        CHECK(s.physics.raycast({300, 100, 300}, {0, -1, 0}, 1000, before));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        writeTerrains(assets, 5.0f, 1);
        s.tick();
        CHECK(s.physics.raycast({300, 100, 300}, {0, -1, 0}, 1000, after) && std::abs(after.point.y - before.point.y - 5.0f) < 0.02f);
    }
}

// A square cloth of kPoints x kPoints particles, 20 cm apart.
std::shared_ptr<SoftBodyShape> clothShape(int kPoints) {
    auto shape = std::make_shared<SoftBodyShape>();
    shape->id = 1;
    for (int z = 0; z < kPoints; ++z)
        for (int x = 0; x < kPoints; ++x) shape->particles.push_back({static_cast<float>(x) * 0.2f, 0.0f, static_cast<float>(z) * 0.2f});
    const auto side = static_cast<uint32_t>(kPoints);
    for (uint32_t z = 0; z + 1 < side; ++z)
        for (uint32_t x = 0; x + 1 < side; ++x) {
            const uint32_t a = z * side + x, b = a + 1, c = a + side, d = c + 1;
            for (const uint32_t i : {a, c, b, b, c, d}) shape->triangles.push_back(i);
        }
    return shape;
}

// Cloth that falls far from everything else: the ground under it is there, on the map and in a client's own simulation.
void testSoftBodies() {
    const auto shape = clothShape(6);
    for (const PhysicsWorld::Role role : {PhysicsWorld::Role::Server, PhysicsWorld::Role::Client}) {
        Scene s(1, role);
        const Vec3 start{2811.0f, ground(2811.0f, 1290.0f) + 4.0f, 1290.0f};
        const EntityId e = s.world.create();
        s.world.add<Transform>(e)->position = start;
        SoftBodyDesc desc;
        desc.shape = shape;
        SoftBodies& soft = s.physics.softBodies();
        CHECK(soft.put(e, desc, start, Quat{}));
        for (int i = 0; i < 120; ++i) {
            s.tick();
            soft.step(kDt);
        }
        std::vector<WorldPosition> p;
        CHECK(soft.positions(e, p) && p.size() == shape->particles.size());
        float worst = 0.0f;
        for (const Vec3& at : p) worst = std::max(worst, std::abs(at.y - ground(at.x, at.z)));
        std::printf("  cloth on the %s: at most %.3f m from the ground\n", role == PhysicsWorld::Role::Server ? "map" : "client", worst);
        CHECK(worst < 0.25f);
    }
}

// Cloth high over a valley, but lower than the hills around it: its particles do not search the ground far below them, so it
// takes about as long as cloth near the ground. A round valley: all of its ground is about as far away, the most to search.
void testSoftBodiesFarAbove(const AssetDatabase& assets) {
    constexpr uint64_t kValley = 900;
    constexpr float kRadius = 150.0f, kHigh = 130.0f;
    HeightFieldCollision hf;
    hf.samples = kSamples;
    hf.cellSize = kCell;
    for (uint32_t z = 0; z < kSamples; ++z)
        for (uint32_t x = 0; x < kSamples; ++x) {
            const float dx = static_cast<float>(x) * kCell - 0.5f * kSize, dz = static_cast<float>(z) * kCell - 0.5f * kSize;
            hf.heights.push_back(kRadius - std::sqrt(std::max(0.0f, kRadius * kRadius - dx * dx - dz * dz)));
        }
    std::string error;
    CHECK(writeHeightFieldCollision(assets.importedPath(kValley, ".hcol"), hf, &error));
    struct Cloth {
        World world{registry()};
        JoltPhysicsWorld physics{PhysicsWorld::Role::Client, Scene::settings(64)};
        EntityId entity{};
        double best = 1e9;
        explicit Cloth(float y) {
            const EntityId terrain = world.create();
            world.add<Transform>(terrain);
            world.add<Terrain>(terrain)->data = kValley;
            entity = world.create();
            const Vec3 at{kSize * 0.5f, y, kSize * 0.5f};
            world.add<Transform>(entity)->position = at;
            SoftBodyDesc desc;
            desc.shape = clothShape(16);
            desc.tuning.gravityScale = 0.0f;
            CHECK(physics.softBodies().put(entity, desc, at, Quat{}));
        }
        void step() {
            physics.sync(world, kDt);
            SoftBodies& soft = physics.softBodies();
            soft.addImpulse(entity, {0.01f, 0, 0});  // (or it falls asleep)
            const auto start = std::chrono::steady_clock::now();
            soft.step(kDt);
            best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        }
    };
    // in turns: a machine that gets busy halfway slows down both
    Cloth low(2.0f), high(kHigh);
    for (int i = 0; i < 60; ++i) {
        low.step();
        high.step();
    }
    CHECK(!low.physics.softBodies().sleeping(low.entity) && !high.physics.softBodies().sleeping(high.entity));
    const double near = low.best, far = high.best;
    std::printf("  a step of cloth 2 m above the ground: %.3f ms, %.0f m above it: %.3f ms\n", near, kHigh, far);
    CHECK(far < near * 3.0);
}

}  // namespace

int main() {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / ("me_terrain_bodies_" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(root / "Assets");
    {
        AssetDatabase assets;
        std::string error;
        CHECK(assets.open(root, &error));
        setActiveAssets(&assets);
        writeTerrains(assets);
        testFiles(assets);
        std::printf("files\n");
        testQueries();
        std::printf("queries\n");
        testThreads();
        std::printf("queries from several threads\n");
        testBodies();
        testScattered();
        std::printf("bodies\n");
        testSoftBodies();
        testSoftBodiesFarAbove(assets);
        std::printf("soft bodies\n");
        testSleepers();
        std::printf("sleeping bodies\n");
        testCharacter();
        std::printf("characters\n");
        testChanged(assets);
        std::printf("changed files\n");
        AssetManager::instance().waitIdle();
        unregisterPhysicsAssetLoaders();
        setActiveAssets(nullptr);
    }
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::printf(g_failures ? "%d checks failed\n" : "all terrain collision tests passed\n", g_failures);
    return g_failures ? 1 : 0;
}
