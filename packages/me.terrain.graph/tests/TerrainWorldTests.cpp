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

#include <nlohmann/json.hpp>

#include "TerrainGraph.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/assets/AssetAliases.h"
#include "me/assets/GeneratedAssets.h"
#include "me/assets/Scene.h"
#include "me/core/JobSystem.h"
#include "me/packages/Package.h"
#include "me/physics/JoltPhysics.h"
#include "me/terrain/GeneratedTerrain.h"
#include "me/terrain/LiveTerrains.h"
#include "me/terrain/TerrainChanges.h"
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
    Host(const ComponentRegistry& registry, bool server) : world(registry), physics(server ? PhysicsWorld::Role::Server : PhysicsWorld::Role::Client), system(*this), changes(*this), server_(server) {}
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
        changes.update(world, kDt);
        physics.sync(world, kDt);
        physics.step(world, kDt);
        world.events().endFrame();
    }

    World world;
    JoltPhysicsWorld physics;
    TerrainWorldSystem system;
    TerrainChanges changes;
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

EntityId addBall(World& world, const WorldPosition& position, Vec3 velocity) {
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

// What replication does: the patches of the server as they are now, with the same ids.
void copyPatches(const World& from, World& to) {
    std::vector<EntityId> gone;
    to.forEachWith(to.registry().idOf(kTerrainPatchName), [&](EntityId e, const void*) {
        if (!from.alive(e)) gone.push_back(e);
    });
    for (const EntityId e : gone) to.destroy(e);
    from.forEachWith(from.registry().idOf(kTerrainPatchName), [&](EntityId e, const void* patch) {
        if (!to.alive(e)) to.createWithId(e);
        *to.add<Transform>(e) = *from.get<Transform>(e);
        std::memcpy(to.add<TerrainPatch>(e), patch, sizeof(TerrainPatch));
    });
}

float groundOf(Host& host, float x, float z) {
    RaycastHit hit;
    const TerrainSample s = sampleTerrain(host.world, {x, 0, z}, false);
    return s.found && host.physics.raycast({x, s.height + 200.0f, z}, {0, -1, 0}, 600.0f, hit) ? hit.point.y : NAN;
}

float heightOf(const Host& host, float x, float z) { return sampleTerrain(host.world, {x, 0, z}, false).height; }

int edit(Host& server, TerrainEdit::Kind kind, Vec3 at, float radius, float amount, float softness = 0.5f, int layer = 0) {
    TerrainEdit e;
    e.kind = kind;
    e.position = at;
    e.radius = radius;
    e.amount = amount;
    e.softness = softness;
    e.layer = layer;
    return static_cast<int>(std::lround(server.changes.edit(server.world, e)));
}

void digging(const ComponentRegistry& registry, uint64_t graph) {
    using Kind = TerrainEdit::Kind;
    std::printf("digging: the server, what stands on the ground, and a client\n");
    Host server(registry, true), client(registry, false);
    addGround(server.world, graph, 256.0f, 129, 200.0f);
    const EntityId clientGround = client.world.create();  // (ids of its own beyond the server's)
    client.world.destroy(clientGround);
    client.world.useLocalIdRange();
    addGround(client.world, graph, 256.0f, 129, 200.0f);
    // on the corner of four terrains
    const Vec3 corner{256.0f, 0.0f, 256.0f};
    const EntityId player = server.world.create();
    *server.world.add<Transform>(player) = Transform{};
    server.world.get<Transform>(player)->position = corner;
    server.players = {player};
    const EntityId own = client.world.create();
    *client.world.add<Transform>(own) = Transform{};
    client.world.get<Transform>(own)->position = corner;
    client.players = {own};
    server.tick();
    client.tick();
    const float before = heightOf(server, 256, 256);
    const float farBefore = heightOf(server, 300, 256);
    const EntityId ball = addBall(server.world, {256.0f, before + 0.5f, 256.0f}, {});
    for (int i = 0; i < 120; ++i) server.tick();  // it lies, and falls asleep
    server.world.get<Transform>(ball)->position = {256.0f, before + 0.5f, 256.0f};
    server.tick();

    const int moved = edit(server, Kind::Raise, corner, 12.0f, -6.0f, 0.5f);
    CHECK(moved < -500 && moved > -2715);  // (between the flat middle and a whole cylinder)
    CHECK(std::abs(heightOf(server, 256, 256) - (before - 6.0f)) < 0.01f);  // at once
    CHECK(heightOf(server, 300, 256) == farBefore);
    for (const float x : {255.99f, 256.0f, 256.01f})  // the edges of the four fit
        for (const float z : {255.99f, 256.01f}) CHECK(std::abs(heightOf(server, x, z) - (before - 6.0f)) < 0.1f);
    for (int i = 0; i < 90; ++i) server.tick();
    const Vec3 lies = server.world.get<Transform>(ball)->position;
    CHECK(lies.y < before - 4.0f);  // the ball fell into it
    CHECK(std::abs(lies.y - 0.5f - heightOf(server, lies.x, lies.z)) < 0.4f);
    // (Jolt keeps a height in 1/255 of the range its block of 4 x 4 samples has: `cliff`, where that range is hundreds of meters)
    const auto collides = [&](Host& host, const char* what, float most = 0.03f) {
        float worst = 0.0f;
        for (float x = 240.0f; x <= 272.0f; x += 1.7f)
            for (float z = 240.0f; z <= 272.0f; z += 1.7f) {
                const TerrainSample s = sampleTerrain(host.world, {x, 0, z}, false);
                const float at = groundOf(host, x, z);
                bool hole = false;  // (nothing to stand on up to the next sample)
                for (const float ox : {-2.0f, 0.0f, 2.0f})
                    for (const float oz : {-2.0f, 0.0f, 2.0f}) hole |= sampleTerrain(host.world, {x + ox, 0, z + oz}, false).hole;
                const float d = std::isnan(at) ? (hole ? 0.0f : 1000.0f) : std::abs(at - s.height);
                worst = std::max(worst, d);
            }
        std::printf("  collision of the %s: %.3f m off at most\n", what, static_cast<double>(worst));
        CHECK(worst < most);
    };
    server.world.destroy(ball);
    server.tick();
    collides(server, "server");

    copyPatches(server.world, client.world);
    client.tick();
    const auto same = [&] {
        for (float x = 230.0f; x <= 282.0f; x += 1.3f)
            for (float z = 230.0f; z <= 282.0f; z += 1.3f)
                if (heightOf(server, x, z) != heightOf(client, x, z)) return false;
        return true;
    };
    CHECK(same());
    collides(client, "client");

    std::printf("building up, flattening, smoothing, in turns\n");
    edit(server, Kind::Raise, {250, 0, 262}, 7.0f, 3.5f);
    edit(server, Kind::Smooth, {256, 0, 256}, 9.0f, 0.7f);
    edit(server, Kind::Flatten, {262, before + 40.0f, 250}, 5.0f, 1.0f, 0.0f);
    CHECK(std::abs(heightOf(server, 262, 250) - (before + 40.0f)) < 0.01f);
    edit(server, Kind::Raise, {244, 0, 244}, 6.0f, -300.0f, 0.2f);  // deeper than the finest steps reach, and than collision had room for
    CHECK(heightOf(server, 244, 244) < before - 250.0f);
    server.tick();
    copyPatches(server.world, client.world);
    client.tick();
    CHECK(same());
    constexpr float cliff = 0.7f;
    collides(server, "server", cliff);
    collides(client, "client", cliff);

    std::printf("holes and paint\n");
    CHECK(edit(server, Kind::Hole, {270, 0, 270}, 4.0f, 1.0f, 0.0f) > 0);
    CHECK(edit(server, Kind::Paint, {240, 0, 262}, 5.0f, 1.0f, 0.3f, 6) > 0);
    server.tick();
    CHECK(sampleTerrain(server.world, {270, 0, 270}).hole);
    CHECK(std::isnan(groundOf(server, 270, 270)));
    const TerrainSample painted = sampleTerrain(server.world, {240, 0, 262});
    CHECK(painted.weights[6] > 0.9f || painted.layer != 6);
    copyPatches(server.world, client.world);
    client.tick();
    CHECK(sampleTerrain(client.world, {270, 0, 270}).hole);
    CHECK(std::isnan(groundOf(client, 270, 270)));
    TerrainTile tile;
    CHECK(terrainTileAt(client.world, 240, 262, tile));
    float weights[TerrainData::kMaxLayers];
    TerrainStore::instance().data(tile.terrain.data)->paintWeights(240 - tile.origin.x, 262 - tile.origin.z, weights);
    std::printf("  painted %.2f (server %.2f)\n", static_cast<double>(weights[6]), static_cast<double>(painted.weights[6]));
    CHECK(weights[6] > 0.95f);
    // the coarser copies say the same as copies made now
    for (uint32_t level = 1; level < tile.info.lods; ++level) {
        const auto lod = TerrainStore::instance().lod(tile.terrain.data, level);
        edit(server, Kind::Raise, {248, 0, 270}, 6.0f, 0.5f);
        copyPatches(server.world, client.world);
        client.tick();
        const TerrainData fresh = TerrainStore::instance().data(tile.terrain.data)->lod(level);
        CHECK(lod && lod->heights() == fresh.heights() && lod->derived() == fresh.derived() && const_cast<TerrainData&>(*lod).finalPaint() == const_cast<TerrainData&>(fresh).finalPaint());
    }

    std::printf("a saved game has the changes and not the terrains\n");
    const nlohmann::json saved = scene::saveWorld(server.world, true, true);
    size_t patches = 0, tiles = 0;
    for (const auto& e : saved["entities"]) {
        patches += e["components"].contains(kTerrainPatchName);
        tiles += e["components"].contains(kTerrainName);
    }
    CHECK(patches == server.world.entitiesWith(registry.idOf(kTerrainPatchName)).size() && patches > 0);
    CHECK(tiles == 1);  // (the world's own)
    std::printf("  %zu patches, %zu KB of JSON\n", patches, saved.dump().size() / 1024);
    Host loaded(registry, true);
    scene::loadWorld(loaded.world, saved, nullptr, nullptr, true);
    loaded.players = {player};
    loaded.tick();
    bool equal = true;
    for (float x = 230.0f; x <= 282.0f; x += 1.3f)
        for (float z = 230.0f; z <= 282.0f; z += 1.3f) equal &= heightOf(server, x, z) == heightOf(loaded, x, z);
    CHECK(equal);
    collides(loaded, "loaded game", cliff);

    std::printf("left and come back: the changes are still there\n");
    const float dug = heightOf(server, 244, 244);
    server.world.get<Transform>(player)->position = {9000, 0, 9000};
    server.tick();
    CHECK(!sampleTerrain(server.world, {244, 0, 244}, false).found);
    server.world.get<Transform>(player)->position = corner;
    server.tick();
    CHECK(heightOf(server, 244, 244) == dug);
    collides(server, "server", cliff);

    std::printf("restored: as it was, and nothing to save\n");
    edit(server, Kind::Restore, corner, 60.0f, 1.0f, 0.0f);
    CHECK(server.world.entitiesWith(registry.idOf(kTerrainPatchName)).empty());
    CHECK(heightOf(server, 256, 256) == before && !sampleTerrain(server.world, {270, 0, 270}).hole);
    server.tick();
    collides(server, "server");
    copyPatches(server.world, client.world);
    client.tick();
    CHECK(same());
    CHECK(edit(client, Kind::Raise, corner, 5.0f, 1.0f) == 0);  // never on a client
}

void measureDigging(const ComponentRegistry& registry, uint64_t graph) {
    Host server(registry, true);
    addGround(server.world, graph, 1024.0f, 1025, 300.0f);
    const EntityId player = server.world.create();
    *server.world.add<Transform>(player) = Transform{};
    server.world.get<Transform>(player)->position = {500, 0, 500};
    server.players = {player};
    server.tick();
    double t = now();
    edit(server, TerrainEdit::Kind::Raise, {500, 0, 500}, 3.0f, -0.1f);
    const double first = now() - t;
    t = now();
    server.physics.sync(server.world, kDt);
    const double firstCollision = now() - t;
    t = now();
    double collision = 0;
    constexpr int kTimes = 200;
    for (int i = 0; i < kTimes; ++i) {
        edit(server, TerrainEdit::Kind::Raise, {500.0f + static_cast<float>(i % 7), 0, 500}, 3.0f, -0.02f);
        const double c = now();
        server.physics.sync(server.world, kDt);
        collision += now() - c;
    }
    const double each = (now() - t - collision) / kTimes;
    std::printf("digging in a terrain of 1025 x 1025 samples: the first time %.1f ms + collision %.1f ms, then %.3f ms + collision %.3f ms\n", first * 1000, firstCollision * 1000,
                each * 1000, collision / kTimes * 1000);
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

    ComponentRegistry registry;
    registerBuiltins(registry);
    registerPhysicsComponents(registry);
    registerTerrainComponents(registry);
    registry.finalize();
    if (argc > 1 && std::strcmp(argv[1], "--measure") == 0) {
        measureDigging(registry, plain->id);
        measure("default graph", plain->id);
        measure("sample graph (Mountains)", mountains->id);
        return me::testing::report();
    }

    digging(registry, plain->id);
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
    {
        std::printf("1200 km from the origin\n");
        Host server(registry, true);
        addGround(server.world, mountains->id, 256.0f, 129, 200.0f);
        const WorldPosition start = WorldPosition::at(1000000.3, 0, -700000.7);
        const EntityId ball = addBall(server.world, start, {});
        server.players = {ball};
        server.system.update(server.world, kDt);
        // half a centimeter at a time (a float has steps of 6 cm here): the ground follows without steps, and physics has the same
        float last = NAN, jump = 0, collision = 0;
        int missing = 0;
        for (int i = 0; i < 400; ++i) {
            const WorldPosition p = start + Vec3{static_cast<float>(i) * 0.005f, 0, 0};
            server.world.get<Transform>(ball)->position = p;
            if (i % 20 == 0) server.tick();
            const TerrainSample s = sampleTerrain(server.world, p, false);
            RaycastHit hit;
            if (!s.found || !server.physics.raycast(p + Vec3{0, s.height + 5.0f, 0}, {0, -1, 0}, 10.0f, hit, ball)) {
                ++missing;
                continue;
            }
            if (!std::isnan(last)) jump = std::max(jump, std::abs(s.height - last));
            collision = std::max(collision, std::abs(static_cast<float>(hit.point.y) - s.height));
            last = s.height;
        }
        std::printf("  steps of the ground: %.1f mm, collision %.1f mm off at most\n", jump * 1000.0f, collision * 1000.0f);
        CHECK(missing == 0 && jump < 0.02f && collision < 0.05f);
    }
    CHECK(GeneratedAssets::instance().count() == 0);
    AssetManager::instance().waitIdle();
    TerrainStore::instance().clear();
    TerrainStore::unregisterLoaders();
    setActiveAssets(nullptr);
    return me::testing::report();
}
