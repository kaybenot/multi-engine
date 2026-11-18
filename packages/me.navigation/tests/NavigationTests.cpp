// Tests of package me.navigation without a window: baking (a floor, a ramp, stairs, a wall, an island),
// the incremental bake, files and the shared library of loaded meshes, gathering a world, water,
// queries.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include "TestScenes.h"
#include "me/core/Math.h"
#include "me/navigation/NavMesh.h"
#include "me/navigation/NavMeshFiles.h"
#include "me/navigation/NavQuery.h"
#include "me/navigation/NavigationComponents.h"
#include "me/physics/PhysicsComponents.h"
#include "me/world/Builtins.h"
#include "me/world/ComponentRegistry.h"
#include "me/world/World.h"

using namespace me;
namespace fs = std::filesystem;

namespace {
int g_failures = 0, g_checks = 0;
#define CHECK(cond)                                                                 \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!(cond)) {                                                              \
            ++g_failures;                                                           \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                           \
    } while (0)

double msSince(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

fs::path tempFolder(const char* name) {
    const fs::path p = fs::temp_directory_path() / ("me_navigation_tests_" + std::string(name));
    std::error_code ec;
    fs::remove_all(p, ec);
    return p;
}

struct Baked {
    nav::NavMeshBake bake;
    std::shared_ptr<nav::NavMeshSet> set;
};

Baked bake(const nav::BakeInput& in, const nav::NavMeshBake* previous = nullptr, nav::BakeProgress* progress = nullptr) {
    Baked b;
    std::vector<std::string> warnings;
    nav::bakeNavMesh(in, previous, b.bake, progress, {}, &warnings);
    for (const auto& w : warnings) std::printf("  warning: %s\n", w.c_str());
    std::string error;
    b.set = nav::createNavMeshSet(b.bake, &error);
    if (!b.set) std::printf("  createNavMeshSet: %s\n", error.c_str());
    return b;
}

}  // namespace

int main() {
    std::printf("bake: floor, ramp, stairs, wall, island\n");
    navtest::BasicScene scene = navtest::basicScene();
    Baked basic;
    {
        const auto t0 = std::chrono::steady_clock::now();
        nav::BakeProgress progress;
        basic = bake(scene.input, nullptr, &progress);
        std::printf("  %u tiles in %.0f ms\n", progress.tilesTotal.load(), msSince(t0));
        CHECK(basic.set && basic.set->agents.size() == 1);
        CHECK(progress.tilesBuilt == progress.tilesTotal && progress.tilesKept == 0);
    }
    if (basic.set && !basic.set->agents.empty()) {
        const nav::LoadedAgentMesh& humanoid = basic.set->agents[0];
        std::printf("  %u tiles, %llu polygons, %llu bytes\n", humanoid.tiles, static_cast<unsigned long long>(humanoid.polygons),
                    static_cast<unsigned long long>(humanoid.bytes));
        CHECK(humanoid.tiles >= 4 && humanoid.polygons > 10);
        nav::NavQuery q;
        CHECK(q.init(humanoid.mesh.get()));
        nav::AreaFilter all;
        all.setAreas(scene.input.settings, ~0u);
        nav::NavPoint p;
        CHECK(q.samplePosition(scene.floor, 1.0f, all, p) && std::abs(p.position.y) < 0.3f && p.area == kNavAreaWalkable);
        CHECK(q.samplePosition(scene.rampTop, 1.0f, all, p) && std::abs(p.position.y - 3.0f) < 0.3f);
        CHECK(q.samplePosition(scene.stairsTop, 1.0f, all, p) && std::abs(p.position.y - 2.0f) < 0.3f);
        CHECK(q.samplePosition(scene.island, 1.0f, all, p) && std::abs(p.position.y - 10.0f) < 0.3f);
        // reachable: up the ramp, up the stairs, around the wall; not: the island
        CHECK(q.isReachable(scene.floor, scene.rampTop, all));
        CHECK(q.isReachable(scene.floor, scene.stairsTop, all));
        CHECK(!q.isReachable(scene.floor, scene.island, all));
        Vec3 corners[64];
        nav::PathResult result;
        const int n = q.findPath(scene.wallA, scene.behindWall, all, corners, 64, &result);
        float length = 0.0f;
        for (int i = 1; i < n; ++i) {
            const Vec3 d = corners[i] - corners[i - 1];
            length += std::sqrt(dot(d, d));
        }
        std::printf("  around the wall: %d corners, %.1f m (straight %.1f m)\n", n, length, std::sqrt(dot(scene.behindWall - scene.wallA, scene.behindWall - scene.wallA)));
        CHECK(n >= 3 && result == nav::PathResult::Complete && length > 20.0f);
        // the island: a partial path ends somewhere on the floor
        q.findPath(scene.floor, scene.island, all, corners, 64, &result);
        CHECK(result == nav::PathResult::Partial);
        // a straight line through the wall stops at it
        nav::NavHit hit;
        CHECK(q.linecast(scene.wallA, scene.wallB, all, hit) && hit.position.z > -13.0f && hit.position.z < -11.0f);
        CHECK(!q.linecast(scene.floor, Vec3{5.0f, 0.0f, 5.0f}, all, hit));
    }

    std::printf("incremental bake\n");
    {
        // one more box near a corner: only the tiles around it are built again
        navtest::BasicScene moved = navtest::basicScene();
        nav::MeshSource m;
        nav::appendBox(m, {-20.0f, 0.5f, 20.0f}, {1.0f, 0.5f, 1.0f}, Quat{});
        nav::finishSource(m);
        moved.input.meshes.push_back(m);
        nav::BakeProgress progress;
        const Baked again = bake(moved.input, &basic.bake, &progress);
        std::printf("  %u tiles: %u built, %u kept\n", progress.tilesTotal.load(), progress.tilesBuilt.load(), progress.tilesKept.load());
        CHECK(progress.tilesBuilt >= 1 && progress.tilesBuilt <= 2 && progress.tilesKept + progress.tilesBuilt == progress.tilesTotal);
        // the kept tiles are the same bytes
        size_t same = 0;
        for (const nav::TileData& t : again.bake.agents[0].tiles)
            if (const nav::TileData* old = basic.bake.agents[0].find(t.x, t.z); old && old->mesh == t.mesh) ++same;
        CHECK(same == progress.tilesKept);
        // another agent type rebuilds everything of its own
        navtest::BasicScene two = navtest::basicScene();
        NavAgentType big;
        big.name = "Big";
        big.radius = 1.6f;
        big.height = 3.0f;
        two.input.settings.agentTypes.push_back(big);
        nav::BakeProgress p2;
        const Baked both = bake(two.input, &basic.bake, &p2);
        std::printf("  with a second agent type: %u built, %u kept\n", p2.tilesBuilt.load(), p2.tilesKept.load());
        CHECK(both.set && both.set->agents.size() == 2 && p2.tilesKept == progress.tilesTotal);
        // the big agent does not fit up the stairs (3 m wide, it is 3.2 m) but walks the floor
        if (both.set && both.set->agents.size() == 2) {
            nav::NavQuery q;
            q.init(both.set->agents[1].mesh.get());
            nav::AreaFilter all;
            nav::NavPoint p;
            CHECK(q.samplePosition(scene.floor, 1.0f, all, p));
            CHECK(!q.isReachable(scene.floor, scene.stairsTop, all));
        }
    }

    std::printf("files and the shared library\n");
    {
        const fs::path folder = tempFolder("files");
        std::string error;
        CHECK(nav::writeNavMeshFolder(folder, basic.bake, &error));
        nav::NavMeshBake read;
        CHECK(nav::readNavMeshFolder(folder, read, true, &error));
        CHECK(read.agents.size() == 1 && read.agents[0].tiles.size() == basic.bake.agents[0].tiles.size());
        bool sameData = !read.agents.empty();
        for (size_t i = 0; sameData && i < read.agents[0].tiles.size(); ++i) {
            const nav::TileData &a = read.agents[0].tiles[i], &b = basic.bake.agents[0].tiles[i];
            sameData = a.x == b.x && a.z == b.z && a.hash == b.hash && a.mesh == b.mesh && a.layers == b.layers;
        }
        CHECK(sameData);
        auto first = nav::NavMeshLibrary::instance().acquire(folder, &error);
        auto second = nav::NavMeshLibrary::instance().acquire(folder, &error);
        CHECK(first && first == second);  // one copy per process, shared by every instance of the map
        // baked again: new users get the new meshes, old ones keep theirs
        std::filesystem::last_write_time(folder / nav::kNavMeshIndexFile,
                                         std::filesystem::last_write_time(folder / nav::kNavMeshIndexFile) + std::chrono::seconds(2));
        auto third = nav::NavMeshLibrary::instance().acquire(folder, &error);
        CHECK(third && third != first && first->agents.size() == 1);
        // a streaming map: tiles in files per map cell
        nav::NavMeshBake cells = basic.bake;
        cells.mapCellSize = 32.0f;
        const fs::path cellFolder = tempFolder("cells");
        CHECK(nav::writeNavMeshFolder(cellFolder, cells, &error));
        std::vector<nav::TileData> cell;
        CHECK(nav::readNavMeshCell(cellFolder, "Humanoid", 0, 0, cell, &error) && !cell.empty());
        nav::NavMeshBake back;
        CHECK(nav::readNavMeshFolder(cellFolder, back, false, &error) && back.agents.size() == 1 &&
              back.agents[0].tiles.size() == basic.bake.agents[0].tiles.size());
        std::error_code ec;
        fs::remove_all(folder, ec);
        fs::remove_all(cellFolder, ec);
    }

    std::printf("gathering a world\n");
    {
        ComponentRegistry reg;
        registerBuiltins(reg);
        reg.add<Collider>(kColliderName, {ME_FIELD(Collider, shape, UInt, None), ME_FIELD(Collider, layer, UInt, None)});
        struct StaticTag {
            uint8_t unused = 0;
        };
        reg.add<StaticTag>("MultiEngine.Static", {});
        registerNavigationComponents(reg);
        reg.finalize();
        World world(reg);
        auto collider = [&](Vec3 pos, Vec3 size, bool isStatic, uint32_t layer = 0) {
            const EntityId e = world.create();
            Transform* t = world.add<Transform>(e);
            t->position = pos;
            t->scale = {1, 1, 1};
            Collider* c = world.add<Collider>(e);
            c->shape = 0;
            c->size = size;
            c->center = {0, 0, 0};
            c->layer = layer;
            if (isStatic) world.add(reg.idOf("MultiEngine.Static"), e);
            return e;
        };
        collider({0, -0.5f, 0}, {30, 1, 30}, true);
        collider({5, 1, 5}, {2, 2, 2}, false);   // not Static: skipped
        collider({-5, 1, 5}, {2, 2, 2}, true, 3);
        const EntityId link = world.create();
        world.add<Transform>(link)->scale = {1, 1, 1};
        world.add<NavLink>(link)->end = {0, 0, 4};
        NavigationSettings settings;
        settings.bake.physicsLayers = ~0u & ~(1u << 3);  // layer 3 is not walked on
        nav::BakeInput in = nav::gatherBakeInput(world, settings, nullptr);
        CHECK(in.meshes.size() == 1 && in.skippedNotStatic == 1 && in.links.size() == 1);
        CHECK(std::abs(in.bounds.max[0] - 15.0f) < 0.01f && std::abs(in.bounds.max[1]) < 0.01f);
    }

    std::printf("water\n");
    {
        // a seabed 3 m under an ocean, a beach rising out of it
        nav::BakeInput in;
        nav::MeshSource bed, beach;
        nav::appendBox(bed, {0.0f, -3.5f, 0.0f}, {20.0f, 0.5f, 20.0f}, Quat{});
        nav::finishSource(bed);
        nav::appendBox(beach, {15.0f, -0.5f, 0.0f}, {5.0f, 1.0f, 20.0f}, Quat{});  // top at y = 0.5
        nav::finishSource(beach);
        in.meshes = {bed, beach};
        in.bounds.add(bed.bounds);
        in.bounds.add(beach.bounds);
        nav::WaterSource ocean;
        ocean.ocean = true;
        ocean.height = 0.0f;
        in.waters.push_back(ocean);
        NavAgentType swimmer;
        swimmer.name = "Swimmer";
        swimmer.swim = true;
        in.settings.agentTypes.push_back(swimmer);
        const Baked b = bake(in);
        CHECK(b.set && b.set->agents.size() == 2);
        if (b.set && b.set->agents.size() == 2) {
            nav::NavQuery walker, swims;
            walker.init(b.set->agents[0].mesh.get());
            swims.init(b.set->agents[1].mesh.get());
            nav::AreaFilter all;
            nav::NavPoint p;
            // the walker: nothing in deep water (neither the bed nor the surface), the beach is fine
            CHECK(!walker.samplePosition({0.0f, -3.0f, 0.0f}, 0.5f, all, p) && !walker.samplePosition({0.0f, 0.0f, 0.0f}, 0.5f, all, p));
            CHECK(walker.samplePosition({15.0f, 0.5f, 0.0f}, 0.5f, all, p) && p.area == kNavAreaWalkable);
            // the swimmer: the surface, area Water
            CHECK(swims.samplePosition({0.0f, 0.0f, 0.0f}, 0.5f, all, p) && std::abs(p.position.y) < 0.3f && p.area == kNavAreaWater);
            // a swimmer that may not use Water stays on the beach
            nav::AreaFilter dry;
            dry.setMask(~(1u << kNavAreaWater));
            CHECK(!swims.samplePosition({0.0f, 0.0f, 0.0f}, 0.5f, dry, p));
        }
    }

    std::printf("modifier volumes\n");
    {
        navtest::BasicScene s = navtest::basicScene();
        // a road of area 4 across the floor and a hole cut into it
        nav::VolumeSource road;
        road.shape = static_cast<uint32_t>(NavShape::Box);
        road.center = {0.0f, 0.0f, 6.0f};
        road.halfSize = {20.0f, 1.0f, 1.5f};
        road.area = 4;
        road.bounds.add(Vec3{-20.0f, -1.0f, 4.5f});
        road.bounds.add(Vec3{20.0f, 1.0f, 7.5f});
        road.hash = 1;
        nav::VolumeSource hole = road;
        hole.shape = static_cast<uint32_t>(NavShape::Cylinder);
        hole.center = {-8.0f, 0.0f, -6.0f};
        hole.halfSize = {2.0f, 1.0f, 0.0f};
        hole.area = kNavAreaNotWalkable;
        hole.bounds = nav::Bounds{};
        hole.bounds.add(Vec3{-10.0f, -1.0f, -8.0f});
        hole.bounds.add(Vec3{-6.0f, 1.0f, -4.0f});
        hole.hash = 2;
        s.input.volumes = {road, hole};
        const Baked b = bake(s.input);
        if (b.set && !b.set->agents.empty()) {
            nav::NavQuery q;
            q.init(b.set->agents[0].mesh.get());
            nav::AreaFilter all;
            nav::NavPoint p;
            CHECK(q.samplePosition({0.0f, 0.0f, 6.0f}, 0.3f, all, p) && p.area == 4);
            CHECK(!q.samplePosition({-8.0f, 0.0f, -6.0f}, 0.5f, all, p));
            // a filter without area 4: the road is a wall
            nav::AreaFilter noRoad;
            noRoad.setMask(~(1u << 4));
            nav::NavHit hit;
            CHECK(q.linecast({0.0f, 0.0f, 9.0f}, {0.0f, 0.0f, 3.0f}, noRoad, hit) && hit.position.z > 7.0f);
        } else {
            CHECK(false);
        }
    }

    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
