// Trunks to bump into: plants with collision in a physics world (package me.physics), made only where something needs them.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <random>
#include <thread>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/JobSystem.h"
#include "me/navigation/NavMeshBuild.h"
#include "me/navigation/NavMesh.h"
#include "me/navigation/NavQuery.h"
#include "me/packages/Package.h"
#include "me/physics/HeightFieldCollision.h"
#include "me/physics/JoltPhysics.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainStore.h"
#include "me/vegetation/PlacedPlants.h"
#include "me/vegetation/VegetationStore.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me {
std::unique_ptr<Package> createVegetationPackage();
}

using namespace me;
namespace fs = std::filesystem;

static int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

namespace {

constexpr float kDt = 1.0f / 30.0f;
constexpr int kSide = 4;
constexpr uint32_t kSamples = 129;
constexpr float kSize = 256.0f;  // a world of 1 x 1 km

float ground(float x, float z) { return 4.0f * std::sin(x * 0.02f) * std::cos(z * 0.017f); }

struct Scene {
    explicit Scene(uint64_t firstTerrain, uint64_t set, PhysicsWorld::Role role = PhysicsWorld::Role::Server) : world(registry()), physics(role, PhysicsSettings{}) {
        for (int i = 0; i < kSide * kSide; ++i) {
            const EntityId e = world.create();
            world.add<Transform>(e)->position = {static_cast<float>(i % kSide) * kSize, 0, static_cast<float>(i / kSide) * kSize};
            world.add<Terrain>(e)->data = firstTerrain + static_cast<uint64_t>(i);
            Vegetation* v = world.add<Vegetation>(e);
            *v = Vegetation{};
            v->set = set;
            terrains.push_back(e);
        }
        physics.sync(world, kDt);
    }
    static const ComponentRegistry& registry() {
        static const ComponentRegistry* reg = [] {
            auto* r = new ComponentRegistry();
            registerBuiltins(*r);
            registerPhysicsComponents(*r);
            registerTerrainComponents(*r);
            registerVegetationComponents(*r);
            r->finalize();
            return r;
        }();
        return *reg;
    }
    void tick(int n = 1) {
        for (int i = 0; i < n; ++i) {
            physics.sync(world, kDt);
            physics.step(world, kDt);
            world.events().endFrame();
        }
    }
    EntityId ball(Vec3 position, Vec3 velocity) {
        const EntityId e = world.create();
        world.add<Transform>(e)->position = position;
        Collider c;
        c.shape = static_cast<uint32_t>(ColliderShape::Sphere);
        c.radius = 0.4f;
        c.center = {};
        *world.add<Collider>(e) = c;
        RigidBody rb;
        rb.mass = 10;
        rb.velocity = velocity;
        rb.continuous = 1;
        rb.angularDamping = 5.0f;
        *world.add<RigidBody>(e) = rb;
        return e;
    }
    Vec3 position(EntityId e) { return world.get<Transform>(e)->position; }
    size_t placed(size_t others = 0) const { return physics.bodyCount() - terrains.size() - others; }
    std::vector<EntityId> terrains;
    World world;
    JoltPhysicsWorld physics;
};

void test(const fs::path& root) {
    fs::create_directories(root / "Assets");
    AssetDatabase assets;
    std::string error;
    CHECK(assets.open(root, &error));
    setActiveAssets(&assets);
    TerrainStore::registerLoaders();
    const std::unique_ptr<Package> package = createVegetationPackage();

    std::vector<uint64_t> ids;
    for (int i = 0; i < kSide * kSide; ++i) {
        const float ox = static_cast<float>(i % kSide) * kSize, oz = static_cast<float>(i / kSide) * kSize;
        TerrainData d;
        d.create(kSamples, kSize, 0.0f);
        for (uint32_t z = 0; z < kSamples; ++z)
            for (uint32_t x = 0; x < kSamples; ++x)
                d.baseHeights()[z * kSamples + x] = ground(ox + static_cast<float>(x) * d.cellSize(), oz + static_cast<float>(z) * d.cellSize());
        d.copyBaseToFinal({0, 0, static_cast<int>(kSamples), static_cast<int>(kSamples)});
        d.finalChangedAll();
        // (files with ids in a row: what a scene names)
        const fs::path file = root / "Assets" / ("t" + std::to_string(i) + ".terrain");
        CHECK(d.save(file, &error));
        ids.push_back(assets.ensure(file));
        HeightFieldCollision hf;
        hf.samples = kSamples;
        hf.cellSize = d.cellSize();
        hf.heights = d.baseHeights();
        CHECK(writeHeightFieldCollision(assets.importedPath(ids.back(), ".hcol"), hf, &error));
    }
    VegetationSet set;
    Plant& tree = set.add(PlantKind::Model, "Tree");
    tree.id = 1475906090;  // the id decides where plants stand: the same forest in every run, with nothing in front of the tree below
    tree.spacing = 12.0f;
    tree.slopeMax = 90.0f;
    tree.collision = true;
    tree.collisionRadius = 0.5f;
    tree.collisionHeight = 6.0f;
    Plant& fern = set.add(PlantKind::Model, "Fern");  // nothing to bump into
    fern.id = 2;
    fern.spacing = 2.0f;
    fern.collision = false;
    CHECK(set.save(root / "Assets" / "forest.vegetation", &error));
    const uint64_t setId = assets.ensure(root / "Assets" / "forest.vegetation");

    Scene s(0, 0);
    for (size_t i = 0; i < ids.size(); ++i) {
        s.world.get<Terrain>(s.terrains[i])->data = ids[i];
        s.world.get<Vegetation>(s.terrains[i])->set = setId;
    }
    s.tick();
    CHECK(s.placed() == 0);  // nobody is there

    // ---- a ray at a tree, and past it
    const PlantHit hit = plantNear(s.world, {300, 0, 300}, 20.0f, true);
    CHECK(hit.found && hit.name == "Tree");
    const float radius = 0.5f * hit.scale;
    RaycastHit r;
    const Vec3 eye = hit.position + Vec3{-3.0f, 2.0f, 0.0f};
    CHECK(s.physics.raycast(eye, {1, 0, 0}, 10.0f, r) && std::abs(r.distance - (3.0f - radius)) < 0.02f && r.entity == hit.entity && r.normal.x < -0.99f);
    CHECK(r.part == hit.entity && s.placed() > 0 && s.placed() < 10);
    const PlantHit found = plantNear(s.world, r.point, 1.0f, true);
    CHECK(found.found && found.key == hit.key);  // what an axe asks
    CHECK(!s.physics.raycast(hit.position + Vec3{-1.5f - radius, 2.0f, 0.0f}, {0, 0, 1}, 0.5f, r));
    EntityId touched[4];
    CHECK(s.physics.overlapSphere(hit.position + Vec3{radius + 0.2f, 3.0f, 0}, 0.4f, touched, 4) == 1 && touched[0] == hit.entity);

    // ---- a ball thrown at it, a character running into it
    const EntityId ball = s.ball(hit.position + Vec3{-8.0f, 2.0f, 0.0f}, {60.0f, 1.0f, 0.0f});
    s.tick(20);
    CHECK(s.position(ball).x < hit.position.x);
    const EntityId hero = s.world.create();
    s.world.add<Transform>(hero)->position = hit.position + Vec3{-4.0f, 0.3f, 0.0f};
    *s.world.add<CharacterController>(hero) = CharacterController{};
    s.tick();
    MoveIntent run;
    run.x = 1.0f;
    Vec3 at;
    for (int i = 0; i < 60; ++i) at = s.physics.moveCharacter(hero, *s.world.get<CharacterController>(hero), run, kDt).position;
    CHECK(at.x > hit.position.x - 4.0f + 1.0f && (at.x < hit.position.x || std::abs(at.z - hit.position.z) > 0.5f));

    // ---- what is far away does not change the answers: rays in a world where everything is there already
    Scene all(0, 0);
    for (size_t i = 0; i < ids.size(); ++i) {
        all.world.get<Terrain>(all.terrains[i])->data = ids[i];
        all.world.get<Vegetation>(all.terrains[i])->set = setId;
    }
    all.tick();
    std::vector<EntityId> everything(64);
    all.physics.overlapBox({512, 0, 512}, {600, 100, 600}, {}, everything.data(), everything.size());
    CHECK(all.placed() > 900);  // 32 x 32 squares, a tree in nearly all of them
    std::mt19937 random(5);
    std::uniform_real_distribution<float> place(20.0f, 1000.0f), turn(0.0f, 6.283f);
    int trees = 0, differ = 0;
    std::vector<std::pair<Vec3, Vec3>> rays;
    for (int i = 0; i < 300; ++i) {
        const float x = place(random), z = place(random), a = turn(random);
        rays.push_back({{x, ground(x, z) + 3.0f, z}, {std::cos(a), i % 3 == 0 ? -0.02f : 0.0f, std::sin(a)}});
    }
    for (const auto& [from, along] : rays) {
        RaycastHit a, b;
        const bool ha = s.physics.raycast(from, along, 1500.0f, a, ball), hb = all.physics.raycast(from, along, 1500.0f, b);
        differ += ha != hb || (ha && (a.entity != b.entity || std::abs(a.distance - b.distance) > 1e-3f));
        trees += ha && std::abs(a.normal.y) < 0.1f;
    }
    std::printf("  300 rays: %d hit trees, %d differ, %zu squares made\n", trees, differ, s.placed(1));
    CHECK(differ == 0 && trees > 100);

    // ---- queries from several threads at once
    Scene threads(0, 0);
    for (size_t i = 0; i < ids.size(); ++i) {
        threads.world.get<Terrain>(threads.terrains[i])->data = ids[i];
        threads.world.get<Vegetation>(threads.terrains[i])->set = setId;
    }
    threads.tick();
    std::atomic<int> wrong{0};
    const auto ask = [&](size_t t) {
        for (size_t i = 0; i < rays.size(); ++i) {
            const auto& [from, along] = rays[(i * 7 + t * 31) % rays.size()];
            RaycastHit a, b;
            const bool ha = threads.physics.raycast(from, along, 1500.0f, a), hb = all.physics.raycast(from, along, 1500.0f, b);
            wrong += ha != hb || (ha && std::abs(a.distance - b.distance) > 1e-3f);
        }
    };
    std::vector<std::thread> workers;
    for (size_t t = 0; t < 4; ++t) {
        if constexpr (kThreads) workers.emplace_back(ask, t);
        else ask(t);  // (the web build has none: one after the other)
    }
    for (std::thread& w : workers) w.join();
    CHECK(wrong == 0);

    // ---- a navigation mesh goes around trunks, and only tiles whose trees changed are built again
    {
        NavigationSettings settings;
        const uint64_t stamp = nav::bakeInputStamp(s.world, settings, &assets);
        const nav::BakeInput in = nav::gatherBakeInput(s.world, settings, &assets);
        CHECK(in.placed.size() == 1 && in.heightFields.size() == ids.size());
        std::vector<StaticCapsule> saved, live;
        const StaticColliderRect part{200, 200, 330, 330};
        for (const auto& [id, source] : staticColliderSources())
            if (const auto field = source(s.world, nullptr)) field->collect(part, live);
        in.placed[0]->collect(part, saved);
        const auto before = [](const StaticCapsule& a, const StaticCapsule& b) { return a.foot.x != b.foot.x ? a.foot.x < b.foot.x : a.foot.z < b.foot.z; };
        std::sort(saved.begin(), saved.end(), before);
        std::sort(live.begin(), live.end(), before);
        CHECK(!saved.empty() && saved.size() == live.size());
        for (size_t i = 0; i < std::min(saved.size(), live.size()); ++i) CHECK(std::abs(saved[i].foot.x - live[i].foot.x) + std::abs(saved[i].foot.y - live[i].foot.y) + std::abs(saved[i].foot.z - live[i].foot.z) < 0.01f && saved[i].radius == live[i].radius);

        nav::NavMeshBake bake, again;
        nav::BakeProgress progress;
        CHECK(nav::bakeNavMesh(in, nullptr, bake, &progress));
        const uint32_t tiles = progress.tilesBuilt;
        const nav::NavMeshPtr mesh = nav::createNavMesh(bake.agents[0], bake.tileSize, 0);
        CHECK(mesh != nullptr);
        if (mesh) {
            nav::NavQuery query;
            CHECK(query.init(mesh.get()));
            const float agent = bake.agents[0].type.radius;
            for (const StaticCapsule& c : saved) {
                nav::NavPoint at;
                CHECK(!query.samplePosition(c.foot, 0.3f * c.radius, nav::AreaFilter{}, at));           // not inside a trunk
                CHECK(query.samplePosition(c.foot, c.radius + agent + 1.5f, nav::AreaFilter{}, at));  // but next to it
            }
        }
        CHECK(nav::bakeNavMesh(nav::gatherBakeInput(s.world, settings, &assets), &bake, again, &progress));
        CHECK(progress.tilesBuilt == 0 && progress.tilesKept == tiles && stamp == nav::bakeInputStamp(s.world, settings, &assets));
        s.world.get<Vegetation>(s.terrains[0])->seed = 77;
        CHECK(stamp != nav::bakeInputStamp(s.world, settings, &assets));
        CHECK(nav::bakeNavMesh(nav::gatherBakeInput(s.world, settings, &assets), &bake, again, &progress));
        CHECK(progress.tilesBuilt > 0 && progress.tilesBuilt < tiles / 8);
        std::printf("  navigation: %u tiles, %u built again after a change of one terrain\n", tiles, progress.tilesBuilt.load());
        s.world.get<Vegetation>(s.terrains[0])->seed = s.world.get<Vegetation>(s.terrains[1])->seed;
    }

    // ---- nobody near for a while: gone, but for those around the sleeping ball's last seconds
    s.world.destroy(ball);
    s.world.destroy(hero);
    s.tick(400);
    CHECK(s.placed() == 0);

    // ---- a stone something lies on is taken away: it falls
    const auto stones = [&](uint32_t collision) {
        for (const EntityId e : s.terrains) s.world.get<Vegetation>(e)->collision = collision;
    };
    const EntityId rider = s.ball(hit.position + Vec3{0.0f, 6.0f * hit.scale + 0.41f, 0.0f}, {});
    s.world.get<RigidBody>(rider)->angularDamping = 1000.0f;
    s.tick(10);
    const float high = s.position(rider).y;
    CHECK(high > hit.position.y + 6.0f * hit.scale);
    stones(0);
    s.tick(60);
    CHECK(s.position(rider).y < hit.position.y + 2.0f && s.placed(1) == 0);

    // ---- trunks a game placed itself, in a world without terrains: the same, for as long as their entity is there
    {
        World world(Scene::registry());
        JoltPhysicsWorld physics(PhysicsWorld::Role::Server, PhysicsSettings{});
        const EntityId piece = world.create(), next = world.create();
        world.add<Transform>(piece)->position = {1000.0f, 10.0f, -500.0f};
        world.add<Transform>(next)->position = {1064.0f, 10.0f, -500.0f};
        std::vector<PlantPlace> places;
        for (int i = 0; i < 64; ++i) places.push_back({{static_cast<float>(i % 8) * 8.0f + 4.0f, 0.0f, static_cast<float>(i / 8) * 8.0f + 4.0f}, {}, 2.0f});
        Plant oak;
        oak.collision = true;
        oak.collisionRadius = 0.25f;
        oak.collisionHeight = 3.0f;
        const uint64_t trees = PlacedPlants::instance().add(world, piece, oak, places);
        PlacedPlants::instance().add(world, next, oak, places);
        oak.collision = false;
        PlacedPlants::instance().add(world, piece, oak, {{{{32.0f, 0.0f, 32.0f}}}});  // nothing to bump into
        physics.sync(world, kDt);
        RaycastHit h;
        const auto ray = [&](float x, float y, float length) {
            physics.sync(world, kDt);
            return physics.raycast({x, y, -496.0f}, {1, 0, 0}, length, h);
        };
        CHECK(ray(1000.0f, 12.0f, 60.0f) && h.entity == piece && std::abs(h.distance - 3.5f) < 0.01f);
        CHECK(ray(1000.0f, 15.5f, 60.0f) && !ray(1000.0f, 16.5f, 60.0f));  // 6 m high
        CHECK(ray(1061.0f, 12.0f, 60.0f) && h.entity == next && std::abs(h.distance - 6.5f) < 0.01f);  // over the border
        physics.sync(world, kDt);
        CHECK(!physics.raycast({1031.0f, 12.0f, -468.0f}, {1, 0, 0}, 2.0f, h));
        world.get<Transform>(piece)->position.y = 110.0f;
        CHECK(!ray(1000.0f, 12.0f, 60.0f) && ray(1000.0f, 112.0f, 60.0f));
        CHECK(PlacedPlants::instance().remove(trees) && !ray(1000.0f, 112.0f, 60.0f) && ray(1061.0f, 12.0f, 60.0f));
        world.destroy(next);
        CHECK(!ray(1061.0f, 12.0f, 60.0f));
        PlacedPlants::instance().forget(world);
    }

    VegetationStore::instance().clear();
    AssetManager::instance().waitIdle();
    setActiveAssets(nullptr);
}

}  // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / "me_vegetation_physics_tests";
    fs::remove_all(root);
    test(root);
    std::error_code ec;
    fs::remove_all(root, ec);
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
