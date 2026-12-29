// Collision shapes made in the background (Collider.background, preloadCollision): what a tick waits for and what comes later.
// docs/design/collision-loading.md
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/JobSystem.h"
#include "me/core/Math.h"
#include "me/physics/CollisionMesh.h"
#include "me/physics/JoltPhysics.h"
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

// While it lives nothing is loaded in the background: every worker of the job system is busy.
class BusyWorkers {
public:
    BusyWorkers() {
        JobSystem::instance().ensureWorkers(1);  // (they start with the first job)
        const unsigned count = JobSystem::instance().workers();
        for (unsigned i = 0; i < count; ++i)
            jobs_.push_back(JobSystem::instance().run([this] {
                ++busy_;
                while (!done_) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }));
        while (busy_ < count) std::this_thread::yield();
    }
    ~BusyWorkers() {
        done_ = true;
        for (const JobSystem::Handle& job : jobs_) JobSystem::instance().wait(job);
    }

private:
    std::atomic<unsigned> busy_{0};
    std::atomic<bool> done_{false};
    std::vector<JobSystem::Handle> jobs_;
};

const AssetDatabase* g_assets = nullptr;
uint64_t g_nextId = 5000;

// A flat square of ground around the entity's origin (or `offset` from it), of side * side * 2 triangles.
uint64_t ground(float size, int side = 8, Vec3 offset = {}) {
    CollisionMesh mesh;
    for (int z = 0; z <= side; ++z)
        for (int x = 0; x <= side; ++x)
            mesh.vertices.push_back(offset + Vec3{(static_cast<float>(x) / static_cast<float>(side) - 0.5f) * size, 0.05f * std::sin(static_cast<float>(x * 7 + z * 3)),
                                                  (static_cast<float>(z) / static_cast<float>(side) - 0.5f) * size});
    const auto at = [&](int x, int z) { return static_cast<uint32_t>(z * (side + 1) + x); };
    for (int z = 0; z < side; ++z)
        for (int x = 0; x < side; ++x)
            for (const uint32_t i : {at(x, z), at(x, z + 1), at(x + 1, z), at(x + 1, z), at(x, z + 1), at(x + 1, z + 1)}) mesh.indices.push_back(i);
    const uint64_t id = g_nextId++;
    std::string error;
    CHECK(writeCollisionMesh(g_assets->importedPath(id, ".col"), mesh, &error));
    return id;
}

struct Scene {
    explicit Scene(PhysicsWorld::Role role = PhysicsWorld::Role::Server) : world(registry()), physics(role) {}
    EntityId mesh(Vec3 position, uint64_t id, uint32_t background = 1) {
        const EntityId e = world.create();
        world.add<Transform>(e)->position = position;
        Collider c;
        c.shape = static_cast<uint32_t>(ColliderShape::Mesh);
        c.mesh = id;
        c.background = background;
        *world.add<Collider>(e) = c;
        return e;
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
        *world.add<RigidBody>(e) = rb;
        return e;
    }
    EntityId character(Vec3 position) {
        const EntityId e = world.create();
        world.add<Transform>(e)->position = position;
        *world.add<CharacterController>(e) = CharacterController{};
        return e;
    }
    void tick() {
        physics.sync(world, kDt);
        physics.step(world, kDt);
        world.events().dispatch();
        world.events().endFrame();
    }
    // What a ray straight down from 5 m above finds.
    EntityId below(Vec3 at) {
        RaycastHit hit;
        return physics.raycast(at + Vec3{0, 5, 0}, {0, -1, 0}, 20.0f, hit) ? hit.entity : kInvalidEntity;
    }
    World world;
    JoltPhysicsWorld physics;
};

void testComesLater() {
    Scene s;
    const uint64_t id = ground(40);
    const EntityId waits = s.mesh({500, 0, 0}, ground(40), 0);
    EntityId later = kInvalidEntity;
    {
        const BusyWorkers busy;
        later = s.mesh({0, 0, 0}, id);
        for (int i = 0; i < 5; ++i) s.tick();
        CHECK(s.below({500, 0, 0}) == waits);  // as without the field: there after the first tick
        CHECK(s.below({0, 0, 0}) == kInvalidEntity);
        CHECK(!collisionLoaded(id));
    }
    AssetManager::instance().waitIdle();
    CHECK(collisionLoaded(id));
    s.tick();
    CHECK(s.below({0, 0, 0}) == later);
    // its entity goes away while the shape is made
    {
        const BusyWorkers busy;
        const EntityId gone = s.mesh({0, 0, 200}, ground(40));
        s.tick();
        s.world.destroy(gone);
        s.tick();
    }
    AssetManager::instance().waitIdle();
    s.tick();
    CHECK(s.below({0, 0, 200}) == kInvalidEntity);
    // no collision file: a box, as without the field
    const EntityId none = s.mesh({0, 0, 400}, g_nextId++);
    s.tick();
    AssetManager::instance().waitIdle();
    s.tick();
    CHECK(s.below({0, 0, 400}) == none);
}

void testWaitsWhereNeeded() {
    const uint64_t under = ground(40), away = ground(40), far = ground(40, 8, {300, 0, 0}), ahead = ground(10);
    {
        Scene s;
        const BusyWorkers busy;
        const EntityId walker = s.character({0, 0.1f, 0});
        const EntityId a = s.mesh({0, 0, 0}, under);
        s.mesh({100, 0, 0}, away);
        s.tick();
        CHECK(s.below({5, 0, 0}) == a);  // at the character: at once
        CHECK(s.below({100, 0, 0}) == kInvalidEntity);
        for (int i = 0; i < 30; ++i) {
            const auto* cc = s.world.get<CharacterController>(walker);
            s.physics.moveCharacter(walker, *cc, {}, kDt);
            s.tick();
        }
        CHECK(!collisionLoaded(away));
        CHECK(s.physics.characterState(walker).position.y > -0.2f);
    }
    {  // a mesh that reaches far from its entity: known a tick later
        Scene s;
        const BusyWorkers busy;
        const EntityId ball = s.ball({0, 0.6f, 0});
        const EntityId a = s.mesh({-300, 0, 0}, far);
        s.tick();
        s.tick();
        CHECK(s.below({0, 1, 0}) == ball);
        RaycastHit hit;
        CHECK(s.physics.raycast(Vec3{3, 5, 0}, {0, -1, 0}, 20.0f, hit) && hit.entity == a);
        for (int i = 0; i < 60; ++i) s.tick();
        CHECK(s.world.get<Transform>(ball)->position.y > 0.3f);
    }
    {  // fast: before it gets there
        Scene s;
        const BusyWorkers busy;
        const EntityId ball = s.ball({0, 30, 200}, {0, -40, 0});
        s.mesh({0, 0, 200}, ahead);
        s.tick();
        CHECK(!collisionLoaded(ahead));
        for (int i = 0; i < 60; ++i) s.tick();
        CHECK(collisionLoaded(ahead));
        CHECK(s.world.get<Transform>(ball)->position.y > 0.0f);
    }
    {  // turned and scaled: 10 m along x become 40 m along z
        Scene s;
        const BusyWorkers busy;
        const uint64_t id = ground(10);
        s.ball({0, 0.6f, 18});
        const EntityId a = s.mesh({0, 0, 0}, id);
        s.world.get<Transform>(a)->rotation = axisAngle({0, 1, 0}, 3.14159265f / 2.0f);
        s.world.get<Transform>(a)->scale = {4, 1, 1};
        s.tick();
        CHECK(collisionLoaded(id));
    }
}

// Large pieces of ground: at once there is the part around what moves, and it goes along with it until the whole is there.
void testParts() {
    const uint64_t large = ground(256, 128);  // 32768 triangles, one every 2 m
    {
        // the same roll over the ground, whole from the start and in parts: along the whole piece and past where the first part ends
        Scene whole, parts;
        whole.tick();  // (the events are known then)
        parts.tick();
        const Vec3 start{-50, 0.55f, 3}, push{25, 0, 0};
        const uint64_t copy = ground(256, 128);
        whole.mesh({0, 0, 0}, copy, 0);
        const EntityId a = whole.ball(start, push);
        const EntityId b = parts.ball(start, push);
        parts.world.get<RigidBody>(b)->reportContacts = whole.world.get<RigidBody>(a)->reportContacts = 1;
        int touched[2] = {}, left[2] = {};
        const auto count = [&](World& world, int i) {
            world.events().subscribe<CollisionStarted>([&touched, i](const CollisionStarted&) { ++touched[i]; }, "test");
            world.events().subscribe<CollisionEnded>([&left, i](const CollisionEnded&) { ++left[i]; }, "test");
        };
        count(whole.world, 0);
        count(parts.world, 1);
        EntityId piece = kInvalidEntity;
        float apart = 0.0f, lowest = 1.0f;
        const auto roll = [&](int ticks) {
            for (int i = 0; i < ticks; ++i) {
                whole.tick();
                parts.tick();
                const Vec3 pa = whole.world.get<Transform>(a)->position, pb = parts.world.get<Transform>(b)->position;
                apart = std::max(apart, std::sqrt(lengthSq(pa - pb)));
                lowest = std::min(lowest, pb.y);
            }
        };
        {
            const BusyWorkers busy;
            piece = parts.mesh({0, 0, 0}, large);
            roll(1);
            CHECK(parts.physics.bodyCount() == 2 && !collisionLoaded(large));
            CHECK(parts.below({-54, 0, 3}) == piece);
            CHECK(parts.below({100, 0, 3}) == kInvalidEntity);
            roll(60);
            CHECK(!collisionLoaded(large));
            CHECK(parts.world.get<Transform>(b)->position.x > -20.0f);  // (past the first part)
            CHECK(parts.below({-54, 0, 3}) == kInvalidEntity);
        }
        AssetManager::instance().waitIdle();
        CHECK(collisionLoaded(large));
        roll(60);
        CHECK(parts.below({100, 0, 100}) == piece && parts.below({-54, 0, 3}) == piece);
        CHECK(parts.physics.bodyCount() == 2);
        std::printf("  a ball on parts of the ground: at most %.4f m from where the whole takes it, touched %d/%d times, left %d/%d\n", apart, touched[0], touched[1], left[0],
                    left[1]);
        CHECK(apart < 0.05f && lowest > 0.3f);
        CHECK(touched[1] >= 1 && std::abs(touched[0] - touched[1]) <= 1 && std::abs(left[0] - left[1]) <= 1);
    }
    {  // a character stands on it, scaled and turned; something else on another part of it; nothing where there are no triangles
        Scene s;
        const BusyWorkers busy;
        const uint64_t id = ground(128, 64, {400, 0, 0});  // (its triangles far from its entity)
        const EntityId e = s.mesh({0, 0, 0}, id);
        s.world.get<Transform>(e)->rotation = axisAngle({0, 1, 0}, 3.14159265f / 2.0f);  // x goes to -z
        s.world.get<Transform>(e)->scale = {2, 1, 2};
        const EntityId walker = s.character({20, 0.1f, -800});
        const EntityId ball = s.ball({-60, 0.6f, -750});
        const EntityId flies = s.ball({0, 0.6f, -100});  // beside the ground: falls
        for (int i = 0; i < 30; ++i) {
            const auto* cc = s.world.get<CharacterController>(walker);
            s.physics.moveCharacter(walker, *cc, {}, kDt);
            s.tick();
        }
        CHECK(!collisionLoaded(id));
        CHECK(s.below({24, 0, -800}) == e && s.below({-64, 0, -750}) == e && s.below({100, 0, -700}) == kInvalidEntity);
        CHECK(s.physics.characterState(walker).position.y > -0.2f);
        CHECK(s.world.get<Transform>(ball)->position.y > 0.2f);
        CHECK(s.world.get<Transform>(flies)->position.y < -2.0f);
        // the mesh of a body that has only a part of the old one: the new one when it is there
        const uint64_t other = ground(128, 64, {400, 1, 0});
        s.world.get<Collider>(e)->mesh = other;
        s.tick();
        CHECK(!collisionLoaded(other) && s.below({24, 0, -800}) == e);
    }
    AssetManager::instance().waitIdle();
}

void testChanges() {
    Scene s;
    const uint64_t first = ground(20), second = ground(60), hull = ground(20);
    const EntityId e = s.mesh({0, 0, 0}, first);
    s.tick();
    AssetManager::instance().waitIdle();
    s.tick();
    CHECK(s.below({0, 0, 0}) == e);
    const EntityId crate = s.mesh({200, 10, 0}, hull);
    {
        const BusyWorkers busy;
        s.world.get<Collider>(e)->mesh = second;  // the old shape until the new one is there; it still moves
        s.world.get<Transform>(e)->position.x += 5.0f;
        *s.world.add<RigidBody>(crate) = RigidBody{};  // dynamic, and not there yet: it does not fall either
        for (int i = 0; i < 5; ++i) s.tick();
        CHECK(s.below({13, 0, 0}) == e);
        CHECK(s.below({25, 0, 0}) == kInvalidEntity);
        CHECK(s.world.get<Transform>(crate)->position.y == 10.0f);
    }
    AssetManager::instance().waitIdle();
    s.tick();
    s.tick();
    CHECK(s.below({25, 0, 0}) == e);
    CHECK(s.world.get<Transform>(crate)->position.y < 10.0f);
    // a zone
    const uint64_t zone = ground(20);
    const EntityId z = s.mesh({-200, 0, 0}, zone);
    s.world.get<Collider>(z)->trigger = 1;
    s.ball({-200, 0.2f, 0});
    int entered = 0;
    s.world.events().subscribe<TriggerEntered>([&](const TriggerEntered& event) { entered += event.trigger == z; }, "test");
    s.world.get<RigidBody>(crate)->motion = static_cast<uint32_t>(BodyMotion::Static);
    {
        const BusyWorkers busy;
        s.tick();
        CHECK(entered == 0);
    }
    AssetManager::instance().waitIdle();
    s.tick();
    CHECK(entered == 1);
}

void testPreload() {
    Scene s;
    const uint64_t id = ground(20), hull = ground(20);
    CHECK(!collisionLoaded(id));
    preloadCollision(id);
    preloadCollision(hull, true);
    AssetManager::instance().waitIdle();
    CHECK(collisionLoaded(id) && !collisionLoaded(id, true));
    CHECK(collisionLoaded(hull, true) && !collisionLoaded(hull));
    const BusyWorkers busy;
    const EntityId e = s.mesh({0, 0, 0}, id);
    s.tick();
    CHECK(s.below({0, 0, 0}) == e);
    preloadCollision(0);
    CHECK(!collisionLoaded(0));
}

// What it is for: the tick in which a large mesh appears.
void testTime() {
    constexpr int kPieces = 8;
    double worst[2] = {};
    for (uint32_t background = 0; background < 2; ++background) {
        Scene s;
        s.ball({0, 1, 0});
        for (int i = 0; i < kPieces; ++i) {
            const uint64_t id = ground(50, 100);
            s.mesh({200.0f + 60.0f * static_cast<float>(i), 0, 0}, id, background);
            const auto start = std::chrono::steady_clock::now();
            s.physics.sync(s.world, kDt);
            worst[background] = std::max(worst[background], std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
            AssetManager::instance().waitIdle();
        }
    }
    std::printf("  a tick with a new mesh of 20000 triangles: at most %.2f ms, in the background %.2f ms\n", worst[0], worst[1]);
    // under something that rolls over it
    double under[2] = {};
    for (uint32_t background = 0; background < 2; ++background)
        for (int i = 0; i < kPieces; ++i) {
            Scene s;
            s.ball({0, 0.6f, 0}, {30, 0, 0});
            s.tick();
            s.mesh({0, 0, 0}, ground(400, 100), background);
            for (int t = 0; t < 5; ++t) {
                const auto start = std::chrono::steady_clock::now();
                s.physics.sync(s.world, kDt);
                under[background] = std::max(under[background], std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
                s.physics.step(s.world, kDt);
            }
            AssetManager::instance().waitIdle();
        }
    std::printf("  the same under something that moves: at most %.2f ms, in the background %.2f ms\n", under[0], under[1]);
}

}  // namespace

int main() {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / ("me_collider_loading_" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(root / "Assets");
    {
        AssetDatabase assets;
        std::string error;
        CHECK(assets.open(root, &error));
        setActiveAssets(&assets);
        g_assets = &assets;
        testComesLater();
        std::printf("bodies come when their shapes are ready\n");
        testWaitsWhereNeeded();
        std::printf("the tick waits where something moves\n");
        testParts();
        std::printf("large ground comes in parts\n");
        testChanges();
        std::printf("changed meshes, dynamic bodies, zones\n");
        testPreload();
        std::printf("preloading\n");
        testTime();
        AssetManager::instance().waitIdle();
        unregisterPhysicsAssetLoaders();
        setActiveAssets(nullptr);
    }
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::printf(g_failures ? "%d checks failed\n" : "all collider loading tests passed\n", g_failures);
    return g_failures ? 1 : 0;
}
