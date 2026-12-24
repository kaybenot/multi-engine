// Endless terrain from a terrain graph as games use it: the package's generator, a TerrainWorld on a server and a client,
// and physics on the ground that appears.
//
//   terrain_world_tests [--measure]   (how long terrains of the sample graph and of the default graph take)
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <thread>

#include "TerrainGraph.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/assets/GeneratedAssets.h"
#include "me/core/JobSystem.h"
#include "me/packages/Package.h"
#include "me/physics/JoltPhysics.h"
#include "me/terrain/GeneratedTerrain.h"
#include "me/terrain/TerrainStore.h"
#include "me/terrain/TerrainTiles.h"
#include "me/terrain/TerrainWorldSystem.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

using namespace me;

namespace me {
std::unique_ptr<Package> createTerrainGraphPackage();
}

namespace {

namespace fs = std::filesystem;
constexpr float kDt = 1.0f / 30.0f;

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

class Host final : public WorldHost {
public:
    Host(const ComponentRegistry& registry, bool server) : world(registry), physics(server ? PhysicsWorld::Role::Server : PhysicsWorld::Role::Client), system(*this), server_(server) {}
    World& hostWorld() override { return world; }
    const World& hostWorld() const override { return world; }
    bool hostIsServer() const override { return server_; }
    double hostTime() const override { return 0.0; }
    bool hostPaused() const override { return false; }
    bool hostTransform(EntityId e, Transform& out) const override {
        const auto* t = world.get<Transform>(e);
        if (t) out = *t;
        return t != nullptr;
    }
    PhysicsWorld* hostPhysics() const override { return const_cast<JoltPhysicsWorld*>(&physics); }
    void hostPlayers(std::vector<Vec3>& out) const override {
        for (const EntityId e : players)
            if (const auto* t = world.get<Transform>(e)) out.push_back(t->position);
    }
    void addHostSystem(std::unique_ptr<HostSystem>) override {}
    const SystemSchedule& hostSystems() const override { return schedule_; }
    void tick() {
        system.update(world, kDt);
        physics.sync(world, kDt);
        physics.step(world, kDt);
        world.events().endFrame();
    }

    World world;
    JoltPhysicsWorld physics;
    TerrainWorldSystem system;
    std::vector<EntityId> players;

private:
    bool server_;
    SystemSchedule schedule_;
};

EntityId addGround(World& world, uint64_t graph, float size, uint32_t resolution, float distance) {
    const EntityId e = world.create();
    *world.add<Transform>(e) = Transform{};
    Terrain t;
    std::strcpy(t.generator, "me.terrain.graph");
    t.generatorAsset = graph;
    *world.add<Terrain>(e) = t;
    TerrainWorld w;
    w.size = size;
    w.resolution = resolution;
    w.serverDistance = w.clientDistance = distance;
    *world.add<TerrainWorld>(e) = w;
    return e;
}

EntityId addBall(World& world, Vec3 position, Vec3 velocity) {
    const EntityId e = world.create();
    *world.add<Transform>(e) = Transform{};
    world.get<Transform>(e)->position = position;
    Collider c;
    c.shape = static_cast<uint32_t>(ColliderShape::Sphere);
    c.radius = 0.5f;
    c.center = {};
    *world.add<Collider>(e) = c;
    RigidBody rb;
    rb.mass = 10;
    rb.velocity = velocity;
    rb.continuous = 1;
    *world.add<RigidBody>(e) = rb;
    return e;
}

void measure(const char* name, uint64_t graph) {
    TerrainRecipe r;
    r.generator = "me.terrain.graph";
    r.source = graph;
    r.seed = 4242;
    std::string error;
    std::vector<uint64_t> ids;
    double t = now();
    ids.push_back(generatedTerrain(r));
    CHECK(makeGeneratedTerrain(ids[0], &error));
    const double one = now() - t;
    t = now();
    JobSystem& jobs = JobSystem::instance();
    std::vector<JobSystem::Handle> handles;
    constexpr int kMany = 8;
    for (int i = 1; i <= kMany; ++i) {
        r.origin.x = static_cast<float>(i) * r.size;
        ids.push_back(generatedTerrain(r));
        handles.push_back(jobs.run([id = ids.back()] { makeGeneratedTerrain(id); }));
    }
    for (const auto& h : handles) jobs.wait(h);
    const double many = now() - t;
    TerrainStore::instance().clear();
    t = now();
    CHECK(TerrainStore::instance().data(ids[1]) != nullptr);
    std::printf("%s: one terrain of %u x %u samples %.0f ms, %d side by side %.0f ms each (%u workers), read again %.0f ms\n", name, r.resolution, r.resolution,
                one * 1000, kMany, many / kMany * 1000, jobs.workers(), (now() - t) * 1000);
    for (const uint64_t id : ids) forgetGeneratedTerrain(id);
}

}  // namespace

int main(int argc, char** argv) {
    const fs::path root = fs::temp_directory_path() / "me_terrain_world_tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "Assets");
    fs::copy_file(fs::path(ME_TERRAIN_GRAPH_SAMPLE) / "Mountains.terraingraph", root / "Assets" / "Mountains.terraingraph", ec);
    std::string error;
    CHECK(terraingraph::saveGraph(root / "Assets" / "Default.terraingraph", terraingraph::makeDefaultGraph(), &error));
    AssetDatabase assets;
    CHECK(assets.open(root, &error));
    setActiveAssets(&assets);
    GeneratedAssets::instance().setFolder(root / "cache");
    const std::unique_ptr<Package> package = createTerrainGraphPackage();
    const AssetInfo* mountains = assets.findByPath(root / "Assets" / "Mountains.terraingraph");
    const AssetInfo* plain = assets.findByPath(root / "Assets" / "Default.terraingraph");
    CHECK(mountains && plain);
    if (!mountains || !plain) return 1;

    if (argc > 1 && std::strcmp(argv[1], "--measure") == 0) {
        measure("default graph", plain->id);
        measure("sample graph (Mountains)", mountains->id);
        return me::testing::report();
    }

    ComponentRegistry registry;
    registerBuiltins(registry);
    registerPhysicsComponents(registry);
    registerTerrainComponents(registry);
    registry.finalize();
    {
        std::printf("a ball far out, on ground nobody has seen\n");
        Host server(registry, true);
        const EntityId ground = addGround(server.world, mountains->id, 256.0f, 129, 200.0f);
        (void)ground;
        const EntityId ball = addBall(server.world, {5000.0f, 0.0f, -3000.0f}, {});
        server.players = {ball};
        server.system.update(server.world, kDt);  // the ground under it is there before physics looks
        const TerrainSample s = sampleTerrain(server.world, {5000.0f, 0, -3000.0f}, false);
        CHECK(s.found);
        server.world.get<Transform>(ball)->position.y = s.height + 3.0f;
        for (int i = 0; i < 90; ++i) server.tick();
        Vec3 p = server.world.get<Transform>(ball)->position;
        const float under = sampleTerrain(server.world, p, false).height;
        CHECK(std::abs(p.y - under) < 1.5f);

        std::printf("across the edges of terrains\n");
        // it is carried a meter above the ground at 25 m/s for 40 s: there is always something to collide with below
        int missing = 0;
        const Vec3 start = p;
        for (int i = 0; i < 1200; ++i) {
            p = start + Vec3{static_cast<float>(i) * 25.0f * kDt, 0.0f, static_cast<float>(i) * 11.0f * kDt};
            server.world.get<Transform>(ball)->position = p;
            server.tick();
            RaycastHit hit;
            const TerrainSample here = sampleTerrain(server.world, p, false);
            if (!here.found) {
                ++missing;
                continue;
            }
            const bool found = server.physics.raycast({p.x, here.height + 5.0f, p.z}, {0, -1, 0}, 10.0f, hit, ball);
            if (!found || std::abs(hit.point.y - here.height) > 0.05f) ++missing;
        }
        CHECK(missing == 0);

        std::printf("a client computes the same ground\n");
        GeneratedAssets::instance().setFolder(root / "other-cache");  // another computer: nothing is made yet
        TerrainStore::instance().clear();
        Host client(registry, false);
        addGround(client.world, mountains->id, 256.0f, 129, 200.0f);
        const EntityId own = client.world.create();
        *client.world.add<Transform>(own) = Transform{};
        client.world.get<Transform>(own)->position = p;
        client.players = {own};
        client.tick();
        const TerrainSample c = sampleTerrain(client.world, p, false), d = sampleTerrain(server.world, p, false);
        CHECK(c.found && d.found && c.height == d.height);
    }
    CHECK(GeneratedAssets::instance().count() == 0);
    AssetManager::instance().waitIdle();
    TerrainStore::instance().clear();
    TerrainStore::unregisterLoaders();
    setActiveAssets(nullptr);
    return me::testing::report();
}
