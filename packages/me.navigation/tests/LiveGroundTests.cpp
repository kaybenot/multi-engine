// Navigation meshes made while the game runs: on terrain generated around players, where game code digs, on a baked map
// whose ground changes, and where something is built.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/assets/GeneratedAssets.h"
#include "me/navigation/NavMeshBuild.h"
#include "me/navigation/NavigationComponents.h"
#include "me/navigation/NavigationSystem.h"
#include "me/physics/JoltPhysics.h"
#include "me/physics/PhysicsComponents.h"
#include "me/terrain/TerrainChanges.h"
#include "me/terrain/TerrainGenerator.h"
#include "me/terrain/TerrainStore.h"
#include "me/terrain/TerrainTiles.h"
#include "me/terrain/TerrainWorldSystem.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

using namespace me;
namespace fs = std::filesystem;

namespace {

constexpr float kDt = 0.05f;

// Gentle waves: everything can be walked on.
class Meadow final : public TerrainGenerator {
public:
    const char* type() const override { return "test.meadow"; }
    const char* displayName() const override { return "Meadow"; }
    const char* assetExtension() const override { return ".meadow"; }
    bool generate(const TerrainGeneratorRequest& r, TerrainGeneratorResult& out) override {
        const float cell = r.size / static_cast<float>(r.resolution - 1);
        out.heights.resize(size_t{r.resolution} * r.resolution);
        for (uint32_t z = 0; z < r.resolution; ++z)
            for (uint32_t x = 0; x < r.resolution; ++x)
                out.heights[size_t{z} * r.resolution + x] =
                    3.0f * std::sin((r.origin.x + static_cast<float>(x) * cell) * 0.04f) + 2.0f * std::cos((r.origin.z + static_cast<float>(z) * cell) * 0.05f);
        return true;
    }
};

struct StaticTag {
    uint8_t unused = 0;
};

class Game final : public WorldHost {
public:
    Game(const ComponentRegistry& registry, std::shared_ptr<const nav::NavMeshSet> baked = nullptr, NavigationSettings settings = {})
        : world(registry), terrains(*this), changes(*this), navigation(world, settings, std::move(baked)) {}
    World& hostWorld() override { return world; }
    const World& hostWorld() const override { return world; }
    bool hostIsServer() const override { return true; }
    double hostTime() const override { return 0.0; }
    bool hostPaused() const override { return false; }
    bool hostTransform(EntityId, Transform&) const override { return false; }
    PhysicsWorld* hostPhysics() const override { return nullptr; }
    void addHostSystem(std::unique_ptr<HostSystem>) override {}
    const SystemSchedule& hostSystems() const override { return schedule_; }

    void tick() {
        terrains.update(world, kDt);
        changes.update(world, kDt);
        navigation.update(world, kDt);
        world.events().endFrame();
        most = std::max(most, navigation.stats().msLive);
    }
    // Until every tile is made (a tile is seen to be needed a few ticks after the ground changed).
    void settle() {
        int quiet = 0;
        const auto start = std::chrono::steady_clock::now();
        const auto step = [&] {
            tick();
            quiet = terrains.stats().making + terrains.stats().waiting + navigation.stats().liveWaiting == 0 ? quiet + 1 : 0;
            if (!quiet) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        };
        for (int i = 0; i < 8000 && quiet < 8; ++i) step();
        CHECK(quiet >= 8);
        if (quiet >= 8) return;
        // It happened once, on a macOS machine of CI: what is missing, and is it stuck or only slow?
        const auto seconds = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
        const auto say = [&](const char* when) {
            const TerrainWorldSystem::Stats t = terrains.stats();
            const NavigationSystem::Stats n = navigation.stats();
            std::printf("  %s, %.1f s: terrains %u there, %u being made, %u waiting, %u failed; ", when, seconds(), t.terrains, t.making, t.waiting, t.failed);
            std::printf("navigation tiles %u there, %u waiting, %.1f ms each; assets being read: %zu\n", n.liveTiles, n.liveWaiting,
                        static_cast<double>(n.msPerLiveTile), static_cast<size_t>(AssetManager::instance().stats().loading));
        };
        say("not settled");
        for (const double end = seconds() + 60.0; quiet < 8 && seconds() < end;) step();
        say(quiet >= 8 ? "settled later" : "still not settled");
    }
    EntityId place(Vec3 position) {
        const EntityId e = world.create();
        *world.add<Transform>(e) = Transform{};
        world.get<Transform>(e)->position = position;
        return e;
    }
    EntityId ground(uint64_t source) {
        const EntityId e = place({});
        Terrain t;
        std::strcpy(t.generator, "test.meadow");
        t.generatorAsset = source;
        *world.add<Terrain>(e) = t;
        TerrainWorld w;
        w.size = 128.0f;
        w.resolution = 129;
        w.serverDistance = 180.0f;
        *world.add<TerrainWorld>(e) = w;
        return e;
    }
    EntityId box(Vec3 center, Vec3 size) {
        const EntityId e = place(center);
        Collider c;
        c.size = size;
        c.center = {};
        *world.add<Collider>(e) = c;
        world.add<StaticTag>(e);
        return e;
    }
    float height(float x, float z) const { return sampleTerrain(world, {x, 0, z}, false).height; }
    Vec3 at(float x, float z) const { return {x, height(x, z), z}; }
    bool walkable(Vec3 p) {
        nav::NavQuery* q = navigation.gameplayQuery(0);
        nav::NavPoint out;
        return q && q->samplePosition(p, 0.5f, navigation.filter(0, ~0u), out);
    }
    // Length of the way in meters; < 0: there is none.
    float way(Vec3 from, Vec3 to) {
        nav::NavQuery* q = navigation.gameplayQuery(0);
        if (!q) return -1.0f;
        WorldPosition corners[128];
        nav::PathResult result = nav::PathResult::None;
        const int n = q->findPath(from, to, navigation.filter(0, ~0u), corners, 128, &result);
        if (result != nav::PathResult::Complete) return -1.0f;
        float length = 0.0f;
        for (int i = 1; i < n; ++i) length += std::hypot(corners[i].x - corners[i - 1].x, corners[i].z - corners[i - 1].z);
        return length;
    }
    EntityId walker(Vec3 from, Vec3 to) {
        const EntityId e = place(from);
        *world.add<NavAgent>(e) = NavAgent{};
        NavDestination d;
        d.target = to;
        d.version = 1;
        *world.add<NavDestination>(e) = d;
        return e;
    }
    // Ticks until it is there (or gave up). The farthest it got from the straight line along z = `line`.
    bool walk(EntityId e, float line = 0.0f, float* widest = nullptr) {
        for (int i = 0; i < 2000; ++i) {
            tick();
            const NavAgentState s = *world.get<NavAgentState>(e);
            if (widest) *widest = std::max(*widest, std::abs(world.get<Transform>(e)->position.z - line));
            if (s.status == static_cast<uint32_t>(NavStatus::Arrived)) return s.failReason == 0;
            if (s.status == static_cast<uint32_t>(NavStatus::Failed)) return false;
            // as long as a tick of a game: an agent waits a number of ticks for its ground, and a busy machine needs that time to make it
            if (navigation.stats().liveWaiting) std::this_thread::sleep_for(std::chrono::duration<float>(kDt));
        }
        return false;
    }
    void dig(Vec3 at, float radius, float amount, TerrainEdit::Kind kind = TerrainEdit::Kind::Raise) {
        TerrainEdit e;
        e.kind = kind;
        e.position = at;
        e.radius = radius;
        e.amount = amount;
        e.softness = 0.0f;
        CHECK(changes.edit(world, e) != 0.0f);
    }

    World world;
    TerrainWorldSystem terrains;
    TerrainChanges changes;
    NavigationSystem navigation;
    float most = 0.0f;  // ms of one tick on the instance's thread

private:
    SystemSchedule schedule_;
};

void generated(const ComponentRegistry& registry, uint64_t source) {
    std::printf("generated ground: a walk that is asked for before there is any mesh\n");
    Game g(registry);
    g.ground(source);
    const EntityId player = g.place({10.0f, 0.0f, 10.0f});
    g.world.add<TerrainAnchor>(player);
    for (int i = 0; i < 400 && !sampleTerrain(g.world, {-20.0f, 0.0f, 5.0f}).found; ++i) {  // (the ground alone)
        g.terrains.update(g.world, kDt);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const EntityId first = g.walker(g.at(-20, 5), g.at(30, 5));
    float widest = 0.0f;
    CHECK(g.walk(first, 5.0f, &widest) && widest < 8.0f);  // (what is not there yet may send it around)
    g.world.destroy(first);
    g.settle();
    const NavigationSystem::Stats s = g.navigation.stats();
    std::printf("  %u tiles, %.1f ms each in the background, at most %.2f ms of a tick\n", s.liveTiles, static_cast<double>(s.msPerLiveTile), static_cast<double>(g.most));
    CHECK(s.liveTiles > 30 && s.liveTiles < 80);
    CHECK(g.walkable(g.at(60, 60)) && g.way(g.at(-70, -10), g.at(80, 20)) > 0.0f);  // over the edges of tiles and terrains
    CHECK(!g.walkable(g.at(150, 0)));                                              // too far from everyone

    std::printf("a ditch between here and there, then a ring of it, then filled again\n");
    const Vec3 here = g.at(-20, 5), there = g.at(30, 5);
    const float straight = g.way(here, there);
    const EntityId on = g.walker(here, there);
    for (int i = 0; i < 20; ++i) g.tick();
    for (float z = -15.0f; z <= 25.0f; z += 2.0f) g.dig({8.0f, 0.0f, z}, 2.0f, -6.0f);
    CHECK(g.walk(on));  // it was on its way already
    g.world.destroy(on);
    g.settle();
    const float around = g.way(here, there);
    std::printf("  %.1f m straight, %.1f m around the ditch\n", static_cast<double>(straight), static_cast<double>(around));
    CHECK(straight > 0.0f && straight < 52.0f && around > straight + 8.0f);
    for (int i = 0; i < 48; ++i) {
        const float a = static_cast<float>(i) * 6.2831853f / 48.0f;
        g.dig({30.0f + 12.0f * std::cos(a), 0.0f, 5.0f + 12.0f * std::sin(a)}, 2.0f, -6.0f);
    }
    g.settle();
    CHECK(g.way(here, there) < 0.0f && g.walkable(there));
    g.dig({30.0f, 0.0f, 5.0f}, 80.0f, 1.0f, TerrainEdit::Kind::Restore);
    g.settle();
    CHECK(std::abs(g.way(here, there) - straight) < 0.5f);

    std::printf("something is built there, and an obstacle stands in the way\n");
    const EntityId wall = g.box(g.at(8, 5), {2.0f, 6.0f, 20.0f});
    g.settle();
    CHECK(std::abs(g.way(here, there) - straight) < 0.5f);  // nobody said so
    g.navigation.rebuild(g.at(8, 5), 11.0f);
    g.settle();
    CHECK(g.way(here, there) > straight + 2.0f);
    g.world.destroy(wall);
    g.navigation.rebuild(g.at(8, 5), 11.0f);
    g.settle();
    CHECK(std::abs(g.way(here, there) - straight) < 0.5f);
    const EntityId cart = g.place(g.at(-5, 5));
    NavObstacle o;
    o.size = {2.0f, 6.0f, 16.0f};
    o.carve = 1;
    *g.world.add<NavObstacle>(cart) = o;
    g.settle();
    CHECK(!g.walkable(g.at(-5, 5)));
    g.dig(g.at(-12, 5), 2.0f, -6.0f);  // next to it: the tile is made again, with the obstacle in it
    g.settle();
    CHECK(!g.walkable(g.at(-5, 5)) && g.walkable(g.at(-5, 25)) && g.way(here, there) > straight + 1.0f);
    g.world.destroy(cart);
    g.settle();
    CHECK(g.walkable(g.at(-5, 5)));

    std::printf("a long journey\n");
    g.most = 0.0f;
    uint32_t mostTiles = 0;
    Vec3 p{10.0f, 0.0f, 10.0f};
    for (int i = 0; i < 400; ++i) {
        p.x += 5.0f;
        g.world.get<Transform>(player)->position = p;
        g.tick();
        mostTiles = std::max(mostTiles, g.navigation.stats().liveTiles);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    g.settle();
    std::printf("  at most %u tiles at once, at most %.2f ms of a tick\n", mostTiles, static_cast<double>(g.most));
    CHECK(mostTiles < 120 && g.navigation.stats().liveTiles < 80);
    CHECK(g.walkable(g.at(p.x + 40.0f, 10.0f)) && g.way(g.at(p.x - 60.0f, 0.0f), g.at(p.x + 60.0f, 20.0f)) > 0.0f);
    CHECK(g.navigation.meshes()->agents[0].tiles == g.navigation.stats().liveTiles);
    const EntityId later = g.walker(g.at(p.x, 0.0f), g.at(p.x + 50.0f, 0.0f));
    CHECK(g.walk(later));
}

void farAway(const ComponentRegistry& registry, uint64_t source) {
    std::printf("a slow walk 100 km from the origin\n");
    Game g(registry);
    g.ground(source);
    const EntityId player = g.place({100000.0f, 0.0f, 100000.0f});
    g.world.add<TerrainAnchor>(player);
    g.settle();
    // 5 mm in a tick: less than the 8 mm step of a float there
    const EntityId slow = g.walker(g.at(100000, 100005), g.at(100020, 100005));
    g.world.get<NavAgent>(slow)->speed = 0.1f;
    for (int i = 0; i < 40; ++i) g.tick();  // (its way is looked for, and it gets up to speed)
    const WorldPosition from = g.world.get<Transform>(slow)->position;
    for (int i = 0; i < 200; ++i) g.tick();
    const Vec3 went = g.world.get<Transform>(slow)->position - from;
    std::printf("  %.3f m in 10 s\n", static_cast<double>(std::hypot(went.x, went.z)));
    CHECK(std::abs(std::hypot(went.x, went.z) - 1.0f) < 0.05f);
}

void baked(const ComponentRegistry& registry, AssetDatabase& assets, const fs::path& root) {
    std::printf("a baked map whose ground changes\n");
    TerrainData data;
    data.create(129, 128.0f);
    std::string error;
    const fs::path file = root / "Assets" / "Field.terrain";
    CHECK(data.save(file, &error));
    const uint64_t id = assets.ensure(file);
    CHECK(id && data.writeCollision(assets.importedPath(id, ".hcol"), &error));
    const NavigationSettings settings;
    const auto fill = [&](World& world) {
        const EntityId e = world.create();
        *world.add<Transform>(e) = Transform{};
        Terrain t;
        t.data = id;
        *world.add<Terrain>(e) = t;
    };
    World scene(registry);
    fill(scene);
    nav::NavMeshBake bake;
    CHECK(nav::bakeNavMesh(nav::gatherBakeInput(scene, settings, &assets), nullptr, bake));
    const std::shared_ptr<const nav::NavMeshSet> set = nav::createNavMeshSet(bake, &error);
    CHECK(set && set->agents.size() == 1 && set->agents[0].tiles == 16);

    Game g(registry, set, settings), other(registry, set, settings);
    fill(g.world);
    fill(other.world);
    for (int i = 0; i < 10; ++i) g.tick(), other.tick();
    CHECK(g.navigation.meshes() == set.get() && g.navigation.stats().liveTiles == 0);  // nothing changed: the shared mesh
    const Vec3 here{20.0f, 0.0f, 40.0f}, there{60.0f, 0.0f, 40.0f};
    const float straight = g.way(here, there);
    const EntityId on = g.walker(here, there);
    for (int i = 0; i < 20; ++i) g.tick();
    for (float z = 20.0f; z <= 60.0f; z += 2.0f) g.dig({42.0f, 0.0f, z}, 2.0f, -6.0f);
    g.dig({120.0f, 0.0f, 120.0f}, 1.5f, -6.0f);  // far away: only the tiles that touch a change are made again
    CHECK(g.walk(on));
    g.settle();
    std::printf("  %.1f m straight, %.1f m around, %u tiles made again\n", static_cast<double>(straight), static_cast<double>(g.way(here, there)), g.navigation.stats().liveTiles);
    CHECK(straight < 41.0f && g.way(here, there) > straight + 4.0f);
    CHECK(g.navigation.stats().liveTiles >= 3 && g.navigation.stats().liveTiles < 12 && g.navigation.meshes()->agents[0].tiles == 16);
    for (int i = 0; i < 10; ++i) other.tick();
    CHECK(std::abs(other.way(here, there) - straight) < 0.1f && other.navigation.meshes() == set.get());  // another instance of the map
    CHECK(set->agents[0].tiles == 16);

    std::printf("built on a baked map\n");
    other.box({40.0f, 1.0f, 40.0f}, {2.0f, 2.0f, 30.0f});
    other.navigation.rebuild({40.0f, 0.0f, 40.0f}, 16.0f);
    other.settle();
    CHECK(other.way(here, there) > straight + 2.0f && other.navigation.meshes()->agents[0].tiles == 16);

    std::printf("switched off in the settings\n");
    NavigationSettings off = settings;
    off.runtime.liveTiles = false;
    Game still(registry, set, off);
    fill(still.world);
    still.tick();
    still.dig({42.0f, 0.0f, 40.0f}, 4.0f, -6.0f);
    for (int i = 0; i < 20; ++i) still.tick();
    CHECK(still.navigation.meshes() == set.get());
}

}  // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / "me_live_ground_tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "Assets");
    std::ofstream(root / "Assets" / "field.meadow") << "meadow";
    AssetDatabase assets;
    std::string error;
    CHECK(assets.open(root, &error));
    setActiveAssets(&assets);
    GeneratedAssets::instance().setFolder(root / "cache");
    static Meadow meadow;
    TerrainGenerators::instance().add(&meadow);
    ComponentRegistry registry;
    registerBuiltins(registry);
    registerPhysicsComponents(registry);
    registerTerrainComponents(registry);
    registerNavigationComponents(registry);
    registry.add<StaticTag>("MultiEngine.Static", {});
    registry.finalize();
    nav::NavMeshLibrary::registerLoaders();
    generated(registry, assets.ensure(root / "Assets" / "field.meadow"));
    farAway(registry, assets.ensure(root / "Assets" / "field.meadow"));
    baked(registry, assets, root);
    TerrainGenerators::instance().remove(&meadow);
    setActiveAssets(nullptr);
    return me::testing::report();
}
