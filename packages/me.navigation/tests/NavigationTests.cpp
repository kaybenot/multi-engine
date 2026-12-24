// Tests of package me.navigation without a window: baking (a floor, a ramp, stairs, a wall, an island),
// the incremental bake, files and the shared library of loaded meshes, gathering a world, water,
// queries.
#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <tuple>

#include "CrashReport.h"
#include "TestHost.h"
#include "TestScenes.h"
#include "me/navigation/NavHierarchy.h"
#include "me/core/Math.h"
#include "me/navigation/NavMesh.h"
#include "me/navigation/NavMeshFiles.h"
#include "me/navigation/NavMeshStreamer.h"
#include "me/navigation/NavQuery.h"
#include "me/navigation/NavigationComponents.h"
#include "me/navigation/NavigationSystem.h"
#include "me/replication/SimulationCells.h"
#include "me/replication/WorkerPool.h"
#include "me/physics/ConvexHull.h"
#include "me/physics/JoltPhysics.h"
#include "me/physics/PhysicsComponents.h"
#include "me/world/Builtins.h"
#include "me/world/ComponentRegistry.h"
#include "me/world/World.h"
#include "me/testing/Check.h"

using namespace me;
namespace fs = std::filesystem;

namespace {

float length(Vec3 v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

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

// The C functions C# calls (NavigationExports.cpp).
extern "C" {
int32_t meNavSamplePosition(void*, int32_t, const float*, float, uint32_t, uint32_t, float*, uint64_t*, uint32_t*);
int32_t meNavRaycast(void*, int32_t, const float*, const float*, float, uint32_t, uint32_t, float*, float*, uint64_t*, uint32_t*);
int32_t meNavLinecast(void*, int32_t, const float*, const float*, uint32_t, uint32_t, float*, float*, uint64_t*, uint32_t*);
int32_t meNavFindPath(void*, int32_t, const float*, const float*, uint32_t, uint32_t, float*, int32_t, int32_t*);
int32_t meNavRandomPoint(void*, int32_t, const float*, float, uint32_t, uint32_t, uint32_t, float*, uint64_t*, uint32_t*);
int32_t meNavError(void*, int32_t, uint32_t, char*, int32_t);
}

namespace {

void testExports(std::shared_ptr<nav::NavMeshSet> meshes) {
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNavigationComponents(reg);
    reg.finalize();
    navtest::NullHost host;
    MapInstance instance(host, 1, "Test", reg, ServerSettings{});
    NavigationSettings settings;
    instance.addSystem(std::make_unique<NavigationSystem>(instance.world(), settings, meshes));
    void* h = &instance;
    // (positions: the six floats of a WorldPosition)
    const float onRamp[6] = {12.0f, 3.0f, 0.0f};
    float point[6], hit[4];
    uint64_t poly = 0;
    uint32_t area = 0;
    CHECK(meNavSamplePosition(h, 1, onRamp, 1.0f, 0, ~0u, point, &poly, &area) == 1 && poly != 0 && std::abs(point[1] - 2.1f) < 0.3f);
    const float up[6] = {12.0f, 30.0f, 0.0f}, down[3] = {0.0f, -1.0f, 0.0f};
    CHECK(meNavRaycast(h, 1, up, down, 100.0f, 0, ~0u, point, hit, &poly, &area) == 1 && std::abs(point[1] - 2.1f) < 0.35f &&
          std::abs(hit[3] - (30.0f - point[1])) < 1e-3f);
    const float a[6] = {-6.0f, 0.0f, -10.0f}, b[6] = {-6.0f, 0.0f, -16.0f};
    CHECK(meNavLinecast(h, 1, a, b, 0, ~0u, point, hit, &poly, &area) == 1);
    const float from[6] = {-20.0f, 0.0f, -20.0f}, to[6] = {17.0f, 3.0f, 0.0f};
    float corners[6 * 32];
    int32_t complete = 0;
    const int32_t n = meNavFindPath(h, 1, from, to, 0, ~0u, corners, 32, &complete);
    CHECK(n >= 2 && complete == 1 && std::abs(corners[6 * (n - 1) + 1] - 3.0f) < 0.4f);
    CHECK(meNavRandomPoint(h, 1, from, 5.0f, 0, ~0u, 77, point, &poly, &area) == 1);
    // an agent type the map has no mesh for: -1, and a reason C# turns into an exception
    char message[256];
    CHECK(meNavSamplePosition(h, 1, onRamp, 1.0f, 3, ~0u, point, &poly, &area) == -1);
    const int32_t len = meNavError(h, 1, 3, message, 256);
    CHECK(len > 10 && std::string(message, static_cast<size_t>(len)).find("agent type") != std::string::npos);
    // a client without the mesh (no NavigationClient): -1 too
    CHECK(meNavSamplePosition(nullptr, 0, onRamp, 1.0f, 0, ~0u, point, &poly, &area) == -1);
}

// A world with the navigation components (and Transform), for agents without physics.
struct AgentWorld {
    ComponentRegistry reg;
    std::unique_ptr<World> world;
    AgentWorld() {
        registerBuiltins(reg);
        registerNavigationComponents(reg);
        reg.finalize();
        world = std::make_unique<World>(reg);
    }
    EntityId agent(Vec3 position, NavAgent a = NavAgent{}) {
        const EntityId e = world->create();
        Transform* t = world->add<Transform>(e);
        t->position = position;
        t->scale = {1, 1, 1};
        *world->add<NavAgent>(e) = a;
        return e;
    }
    void go(EntityId e, Vec3 target) {
        NavDestination* d = world->add<NavDestination>(e);
        d->target = target;
        d->mode = 0;
        ++d->version;
    }
};

void testDirectAgents(std::shared_ptr<nav::NavMeshSet> meshes) {
    const navtest::BasicScene scene = navtest::basicScene();
    AgentWorld w;
    World& world = *w.world;
    NavigationSettings settings;
    NavigationSystem system(world, settings, meshes);
    std::vector<EntityId> arrived, failed;
    world.events().subscribe<NavArrived>([&](const NavArrived& e) { arrived.push_back(e.entity); }, "test");
    world.events().subscribe<NavFailed>([&](const NavFailed& e) { failed.push_back(e.entity); }, "test");
    const EntityId up = w.agent({-20.0f, 0.0f, -5.0f}), stairs = w.agent({8.0f, 0.0f, 8.0f}), around = w.agent(scene.wallA);
    const EntityId island = w.agent({3.0f, 0.0f, 3.0f}), unknown = w.agent({0.0f, 0.0f, 0.0f}, [] {
        NavAgent a;
        a.agentType = 5;  // no such agent type
        return a;
    }());
    const EntityId idle = w.agent({6.0f, 0.0f, -6.0f});
    w.go(up, scene.rampTop);
    w.go(stairs, scene.stairsTop);
    w.go(around, scene.behindWall);
    w.go(island, scene.island);
    w.go(unknown, scene.floor);
    const float dt = 0.05f;
    int ticks = 0;
    for (; ticks < 1200; ++ticks) {
        system.update(world, dt);
        world.events().endFrame();
        if (arrived.size() >= 4) break;
    }
    std::printf("  %zu arrived after %.1f s, %zu failed; %zu paths in use\n", arrived.size(), ticks * dt, failed.size(), system.stats().pathsInUse);
    auto state = [&](EntityId e) { return *world.get<NavAgentState>(e); };
    auto pos = [&](EntityId e) { return world.get<Transform>(e)->position; };
    auto near = [&](EntityId e, Vec3 target, float tolerance) {
        const Vec3 d = pos(e) - target;
        return std::sqrt(d.x * d.x + d.z * d.z) < tolerance && std::abs(d.y) < 0.5f;
    };
    CHECK(state(up).status == static_cast<uint32_t>(NavStatus::Arrived) && near(up, scene.rampTop, 0.3f));
    CHECK(state(stairs).status == static_cast<uint32_t>(NavStatus::Arrived) && near(stairs, scene.stairsTop, 0.3f));
    CHECK(state(around).status == static_cast<uint32_t>(NavStatus::Arrived) && near(around, scene.behindWall, 0.3f));
    // the island: as close as it gets (under it, on the floor), "arrived" with the reason Partial
    CHECK(state(island).status == static_cast<uint32_t>(NavStatus::Arrived) && state(island).failReason == static_cast<uint32_t>(NavFailReason::Partial));
    CHECK(std::abs(pos(island).y) < 0.3f && std::abs(pos(island).z - 17.0f) < 5.0f);
    CHECK(state(unknown).status == static_cast<uint32_t>(NavStatus::Failed) && state(unknown).failReason == static_cast<uint32_t>(NavFailReason::NoNavMesh));
    CHECK(std::count(failed.begin(), failed.end(), unknown) == 1 && std::count(arrived.begin(), arrived.end(), up) == 1);
    CHECK(state(idle).status == static_cast<uint32_t>(NavStatus::Idle) && near(idle, {6.0f, 0.0f, -6.0f}, 0.01f));
    // the agents face where they walked (yaw towards the ramp: +X)
    CHECK(forwardOf(world.get<Transform>(up)->rotation).x > 0.5f);

    // a new destination while walking, then Stop
    w.go(up, scene.floor);
    for (int i = 0; i < 20; ++i) system.update(world, dt);
    CHECK(state(up).status == static_cast<uint32_t>(NavStatus::Moving) && length(state(up).velocity) > 1.0f);
    {
        NavDestination* d = world.get<NavDestination>(up);
        d->mode = static_cast<uint32_t>(NavDestinationMode::Stop);
        ++d->version;
    }
    for (int i = 0; i < 30; ++i) system.update(world, dt);
    CHECK(state(up).status == static_cast<uint32_t>(NavStatus::Idle) && length(state(up).velocity) < 0.01f);

    // a warp: somewhere else at once, the path goes on from there
    w.go(around, scene.rampTop);
    system.update(world, dt);
    system.warp(around, {20.0f, 0.0f, -20.0f});
    for (int i = 0; i < 600 && state(around).status != static_cast<uint32_t>(NavStatus::Arrived); ++i) system.update(world, dt);
    CHECK(state(around).status == static_cast<uint32_t>(NavStatus::Arrived) && near(around, scene.rampTop, 0.3f));

    // removing an entity frees its path
    const size_t before = system.stats().pathsInUse;
    world.destroy(stairs);
    world.remove(world.registry().idOf(kNavAgentName), island);  // no longer an agent (the entity stays)
    system.update(world, dt);
    std::printf("  paths in use: %zu -> %zu\n", before, system.stats().pathsInUse);
    CHECK(system.stats().pathsInUse == before - 2 && system.stats().agents == 4);

    // many agents to random points: every request is served within the per-tick budget
    for (int i = 0; i < 60; ++i) {
        const EntityId e = w.agent({-20.0f + static_cast<float>(i % 10) * 4.0f, 0.0f, -8.0f + static_cast<float>(i / 10) * 2.5f});
        w.go(e, {static_cast<float>((i * 7) % 40) - 20.0f, 0.0f, static_cast<float>((i * 13) % 20) - 4.0f});
    }
    uint32_t mostNodes = 0;
    for (int i = 0; i < 40; ++i) {
        system.update(world, dt);
        mostNodes = std::max(mostNodes, system.stats().nodes);
    }
    std::printf("  60 requests: most A* nodes in a tick %u (budget %u), %u still waiting\n", mostNodes, settings.runtime.nodesPerTick,
                system.stats().queued + system.stats().searching);
    CHECK(mostNodes <= settings.runtime.nodesPerTick + 16 * settings.runtime.querySlots && system.stats().queued == 0);
}

// A crowd swapping places across a circle; returns the final positions and the closest two agents came.
std::vector<Vec3> crowdSwap(std::shared_ptr<nav::NavMeshSet> meshes, int count, float radius, float& closest, int& arrived, int ticks = 900) {
    AgentWorld w;
    World& world = *w.world;
    NavigationSettings settings;
    NavigationSystem system(world, settings, meshes);
    std::vector<EntityId> agents;
    const Vec3 center{0.0f, 0.0f, 3.0f};
    for (int i = 0; i < count; ++i) {
        const float a = 6.2831853f * static_cast<float>(i) / static_cast<float>(count);
        const Vec3 p = center + Vec3{std::cos(a) * radius, 0.0f, std::sin(a) * radius};
        NavAgent cfg;
        cfg.avoidancePriority = static_cast<uint8_t>(i % 3 * 30);
        agents.push_back(w.agent(p, cfg));
        w.go(agents.back(), center + Vec3{-std::cos(a) * radius, 0.0f, -std::sin(a) * radius});
    }
    closest = 1e9f;
    for (int t = 0; t < ticks; ++t) {
        system.update(world, 0.05f);
        world.events().endFrame();
        for (size_t i = 0; i < agents.size(); ++i)
            for (size_t j = i + 1; j < agents.size(); ++j) {
                const Vec3 d = world.get<Transform>(agents[i])->position - world.get<Transform>(agents[j])->position;
                closest = std::min(closest, std::sqrt(d.x * d.x + d.z * d.z));
            }
    }
    arrived = 0;
    std::vector<Vec3> out;
    for (EntityId e : agents) {
        out.push_back(world.get<Transform>(e)->position);
        arrived += world.get<NavAgentState>(e)->status == static_cast<uint32_t>(NavStatus::Arrived);
    }
    return out;
}

void testAvoidance(std::shared_ptr<nav::NavMeshSet> meshes) {
    // two agents head-on along one line: they pass each other without touching
    {
        AgentWorld w;
        World& world = *w.world;
        NavigationSettings settings;
        NavigationSystem system(world, settings, meshes);
        const EntityId a = w.agent({-10.0f, 0.0f, 5.0f}), b = w.agent({10.0f, 0.0f, 5.0f});
        w.go(a, {10.0f, 0.0f, 5.0f});
        w.go(b, {-10.0f, 0.0f, 5.0f});
        float closest = 1e9f;
        for (int t = 0; t < 400; ++t) {
            system.update(world, 0.05f);
            const Vec3 d = world.get<Transform>(a)->position - world.get<Transform>(b)->position;
            closest = std::min(closest, std::sqrt(d.x * d.x + d.z * d.z));
        }
        std::printf("  head-on: closest %.2f m (radii 0.8 m), %s\n", closest,
                    world.get<NavAgentState>(a)->status == 3 && world.get<NavAgentState>(b)->status == 3 ? "both arrived" : "not arrived");
        CHECK(closest > 0.7f && world.get<NavAgentState>(a)->status == 3 && world.get<NavAgentState>(b)->status == 3);
    }
    // a crowd of 24 swapping places across a circle
    float closest = 0.0f;
    int arrived = 0;
    const auto t0 = std::chrono::steady_clock::now();
    const std::vector<Vec3> one = crowdSwap(meshes, 24, 9.0f, closest, arrived);
    std::printf("  crowd of 24: closest %.2f m, %d arrived (%.0f ms)\n", closest, arrived, msSince(t0));
    CHECK(closest > 0.6f && arrived >= 22);

    std::printf("determinism: 1 and 8 threads\n");
    std::vector<Vec3> many;
    {
        WorkerPool pool(7);
        WorkerPool::Scope scope(&pool);
        float c2 = 0.0f;
        int a2 = 0;
        many = crowdSwap(meshes, 24, 9.0f, c2, a2);
    }
    const bool same = one.size() == many.size() && std::memcmp(one.data(), many.data(), one.size() * sizeof(Vec3)) == 0;
    std::printf("  final positions %s\n", same ? "identical (bit for bit)" : "DIFFERENT");
    CHECK(same);
}

void testSleepingCells(std::shared_ptr<nav::NavMeshSet> meshes) {
    AgentWorld w;
    World& world = *w.world;
    SimulationSettings simulation;
    simulation.cellSize = 64.0f;
    simulation.sleepDelay = 0.0f;
    SimulationCells cells(simulation, 50.0f);
    NavigationSettings settings;
    NavigationSystem system(world, settings, meshes, &cells);
    const EntityId e = w.agent({-20.0f, 0.0f, 20.0f});
    w.go(e, {20.0f, 0.0f, 20.0f});
    double time = 0.0;
    // nobody near (a viewer 5 km away): the cell sleeps, the agent stands
    for (int t = 0; t < 40; ++t, time += 0.05) {
        cells.update({Vec3{5000.0f, 0.0f, 5000.0f}}, time);
        system.update(world, 0.05f);
    }
    const Vec3 slept = world.get<Transform>(e)->position;
    CHECK(std::abs(slept.x + 20.0f) < 0.01f && world.get<NavAgentState>(e)->status != static_cast<uint32_t>(NavStatus::Arrived));
    // its path is found while it sleeps? no: it is not simulated; a player comes: the cell wakes and the agent
    // is where it would be by now (it slept 2 s, before its path even existed: so it starts walking now)
    for (int t = 0; t < 40; ++t, time += 0.05) {
        cells.update({Vec3{-20.0f, 0.0f, 20.0f}}, time);
        system.update(world, 0.05f);
    }
    const Vec3 walking = world.get<Transform>(e)->position;
    CHECK(walking.x > -18.0f);
    // asleep again for 4 s while walking, then woken: it catches up ~speed x 4 s along its path at once
    for (int t = 0; t < 80; ++t, time += 0.05) {
        cells.update({Vec3{5000.0f, 0.0f, 5000.0f}}, time);
        system.update(world, 0.05f);
    }
    const Vec3 before = world.get<Transform>(e)->position;
    cells.update({Vec3{-20.0f, 0.0f, 20.0f}}, time);
    system.update(world, 0.05f);
    const Vec3 after = world.get<Transform>(e)->position;
    std::printf("  slept 4 s: %.1f m caught up at once (speed 3.5 m/s)\n", after.x - before.x);
    CHECK(std::abs(before.x - walking.x) < 0.5f && after.x - before.x > 10.0f);
}

// Areas and links: a scene of its own (the basic scene + a mud field, a door in the wall's gap, a gap with a link).
void testAreasAndLinks() {
    navtest::BasicScene scene = navtest::basicScene();
    nav::BakeInput& in = scene.input;
    in.settings.areas.push_back({"Mud", 10.0f, 0});   // 4
    in.settings.areas.push_back({"Door", 1.0f, 0});   // 5
    auto volume = [&](Vec3 center, Vec3 half, uint32_t area) {
        nav::VolumeSource v;
        v.shape = static_cast<uint32_t>(NavShape::Box);
        v.center = center;
        v.halfSize = half;
        v.area = area;
        v.bounds.add(center - half);
        v.bounds.add(center + half);
        v.hash = static_cast<uint64_t>(area) * 977;
        in.volumes.push_back(v);
    };
    volume({0.0f, 0.0f, -5.0f}, {3.0f, 1.0f, 5.0f}, 4);    // mud: x -3..3, z -10..0
    volume({21.0f, 0.0f, -13.0f}, {3.0f, 1.0f, 1.0f}, 5);  // the door: the wall's gap (x 18..24)
    // a separate floor across a 3 m gap, reachable only over a link (a jump)
    nav::MeshSource far;
    nav::appendBox(far, {0.0f, -0.5f, 33.0f}, {10.0f, 0.5f, 5.0f}, Quat{});  // z 28..38 (the main floor ends at z = 24)
    nav::finishSource(far);
    in.meshes.push_back(far);
    in.bounds.add(far.bounds);
    nav::LinkSource link;
    link.entity = 4242;
    link.start = {0.0f, 0.0f, 23.0f};
    link.end = {0.0f, 0.0f, 29.0f};
    link.width = 1.0f;
    link.bidirectional = true;
    link.bounds.add(link.start);
    link.bounds.add(link.end);
    link.hash = 4242;
    in.links.push_back(link);
    nav::NavMeshBake bake;
    nav::bakeNavMesh(in, nullptr, bake);
    auto meshes = nav::createNavMeshSet(bake);
    CHECK(meshes && meshes->agents.size() == 1);
    if (!meshes) return;
    nav::NavQuery q;
    q.init(meshes->agents[0].mesh.get());

    std::printf("  area costs\n");
    nav::AreaFilter costs;
    costs.setAreas(in.settings, ~0u);
    WorldPosition corners[64];
    nav::PathResult result;
    auto crossesMud = [&](int n) {
        for (int i = 1; i < n; ++i)
            for (int k = 1; k < 20; ++k) {
                const Vec3 p = corners[i - 1] + (corners[i] - corners[i - 1]) * (static_cast<float>(k) / 20.0f);
                if (p.x > -2.5f && p.x < 2.5f && p.z > -9.5f && p.z < -0.5f) return true;
            }
        return false;
    };
    int n = q.findPath({-10.0f, 0.0f, -5.0f}, {10.0f, 0.0f, -5.0f}, costs, corners, 64, &result);
    CHECK(n >= 3 && result == nav::PathResult::Complete && !crossesMud(n));  // around the expensive mud
    nav::AreaFilter cheap;  // the same areas at cost 1: straight through
    n = q.findPath({-10.0f, 0.0f, -5.0f}, {10.0f, 0.0f, -5.0f}, cheap, corners, 64, &result);
    CHECK(n >= 2 && crossesMud(n));
    nav::AreaFilter noMud;  // an agent that may not walk on mud at all
    noMud.setMask(~(1u << 4));
    n = q.findPath({-10.0f, 0.0f, -5.0f}, {10.0f, 0.0f, -5.0f}, noMud, corners, 64, &result);
    CHECK(n >= 3 && !crossesMud(n));

    std::printf("  links\n");
    AgentWorld w;
    World& world = *w.world;
    NavigationSettings settings = in.settings;
    NavigationSystem system(world, settings, meshes);
    // the link's entity (as the bake saw it: id 4242 = what the server finds by the scene's id)
    EntityId linkEntity = kInvalidEntity;
    while ((linkEntity = world.create()) < 4242) world.destroy(linkEntity);
    world.add<Transform>(linkEntity)->scale = {1, 1, 1};
    world.add<NavLink>(linkEntity)->autoTraverse = 1;
    std::vector<NavLinkReached> reached;
    world.events().subscribe<NavLinkReached>([&](const NavLinkReached& e) { reached.push_back(e); }, "test");
    const EntityId jumper = w.agent({0.0f, 0.0f, 15.0f});
    NavAgent waits;
    waits.autoTraverseLinks = 0;
    const EntityId waiter = w.agent({2.0f, 0.0f, 15.0f}, waits);
    w.go(jumper, {0.0f, 0.0f, 34.0f});
    w.go(waiter, {2.0f, 0.0f, 34.0f});
    bool sawOnLink = false;
    for (int t = 0; t < 400; ++t) {
        system.update(world, 0.05f);
        world.events().endFrame();
        sawOnLink |= world.get<NavAgentState>(waiter)->status == static_cast<uint32_t>(NavStatus::OnLink);
    }
    const auto& sj = *world.get<NavAgentState>(jumper);
    const auto& sw = *world.get<NavAgentState>(waiter);
    std::printf("    jumper %s at z %.1f; waiter status %u at z %.1f; %zu link events\n", sj.status == 3 ? "arrived" : "not arrived",
                world.get<Transform>(jumper)->position.z, sw.status, world.get<Transform>(waiter)->position.z, reached.size());
    CHECK(sj.status == static_cast<uint32_t>(NavStatus::Arrived) && world.get<Transform>(jumper)->position.z > 33.0f);
    CHECK(sawOnLink && sw.status == static_cast<uint32_t>(NavStatus::OnLink) && sw.link == linkEntity && world.get<Transform>(waiter)->position.z < 24.0f);
    CHECK(reached.size() == 2 && reached[0].link == linkEntity && std::abs(reached[0].end.z - 29.0f) < 0.5f);
    system.completeLink(waiter);
    for (int t = 0; t < 200; ++t) system.update(world, 0.05f);
    CHECK(world.get<NavAgentState>(waiter)->status == static_cast<uint32_t>(NavStatus::Arrived) && world.get<Transform>(waiter)->position.z > 33.0f);

    std::printf("  a door switched off and on (SetAreaEnabled)\n");
    const EntityId door = world.create();
    Transform* dt = world.add<Transform>(door);
    dt->position = {21.0f, 0.0f, -13.0f};
    dt->scale = {1, 1, 1};
    NavModifier* dm = world.add<NavModifier>(door);
    dm->shape = static_cast<uint32_t>(NavShape::Box);
    dm->size = {6.0f, 2.0f, 2.0f};
    dm->area = 5;
    const EntityId walker = w.agent({0.0f, 0.0f, -8.0f});
    system.setAreaEnabled(door, false);
    CHECK(!system.areaEnabled(door));
    w.go(walker, {0.0f, 0.0f, -18.0f});  // behind the wall: only through the door
    for (int t = 0; t < 300; ++t) system.update(world, 0.05f);
    const auto& closed = *world.get<NavAgentState>(walker);
    std::printf("    door closed: status %u reason %u at z %.1f\n", closed.status, closed.failReason, world.get<Transform>(walker)->position.z);
    CHECK(closed.status == static_cast<uint32_t>(NavStatus::Arrived) && closed.failReason == static_cast<uint32_t>(NavFailReason::Partial) &&
          world.get<Transform>(walker)->position.z > -13.0f);
    // the gameplay query of this instance skips the door too; the shared mesh does not
    nav::NavPoint onDoor;
    CHECK(!system.gameplayQuery(0)->samplePosition({21.0f, 0.0f, -13.0f}, 0.4f, system.filter(0, ~0u), onDoor));
    CHECK(q.samplePosition({21.0f, 0.0f, -13.0f}, 0.4f, cheap, onDoor) && onDoor.area == 5);
    system.setAreaEnabled(door, true);
    w.go(walker, {0.0f, 0.0f, -18.0f});
    system.update(world, 0.05f);
    CHECK(system.gameplayQuery(0)->samplePosition({21.0f, 0.0f, -13.0f}, 0.4f, system.filter(0, ~0u), onDoor) && world.get<NavAgentState>(walker)->status != 3);  // the new destination is on its way
    for (int t = 0; t < 600 && world.get<NavAgentState>(walker)->status != static_cast<uint32_t>(NavStatus::Arrived); ++t) system.update(world, 0.05f);
    const auto& open = *world.get<NavAgentState>(walker);
    std::printf("    door open: status %u reason %u at z %.1f\n", open.status, open.failReason, world.get<Transform>(walker)->position.z);
    CHECK(open.status == static_cast<uint32_t>(NavStatus::Arrived) && open.failReason == 0 && world.get<Transform>(walker)->position.z < -17.0f);
}

// What game code changes while agents walk: destinations on a link, one-way links with a crowd, areas switched off
// next to an obstacle that cuts the mesh, an agent's type, where it faces.
void testChangesWhileWalking() {
    std::printf("changes while walking\n");
    navtest::BasicScene scene = navtest::basicScene();
    nav::BakeInput& in = scene.input;
    in.settings.areas.push_back({"Mud", 1.0f, 0});   // 4
    in.settings.areas.push_back({"Door", 1.0f, 0});  // 5
    nav::VolumeSource v;
    v.shape = static_cast<uint32_t>(NavShape::Box);
    v.center = {21.0f, 0.0f, -13.0f};
    v.halfSize = {3.0f, 1.0f, 1.0f};  // the door: the wall's gap
    v.area = 5;
    v.bounds.add(v.center - v.halfSize);
    v.bounds.add(v.center + v.halfSize);
    v.hash = 5;
    in.volumes.push_back(v);
    nav::MeshSource far;  // a floor across a gap (z 28..38; the main one ends at 24)
    nav::appendBox(far, {0.0f, -0.5f, 33.0f}, {10.0f, 0.5f, 5.0f}, Quat{});
    nav::finishSource(far);
    in.meshes.push_back(far);
    in.bounds.add(far.bounds);
    nav::LinkSource link;  // one way: from the far floor to the main one
    link.entity = 4242;
    link.start = {0.0f, 0.0f, 29.0f};
    link.end = {0.0f, 0.0f, 23.0f};
    link.width = 1.0f;
    link.bidirectional = false;
    link.bounds.add(link.start);
    link.bounds.add(link.end);
    link.hash = 4242;
    in.links.push_back(link);
    const Baked baked = bake(in);
    CHECK(baked.set != nullptr);
    if (!baked.set) return;
    const auto status = [](const World& world, EntityId e) { return static_cast<NavStatus>(world.get<NavAgentState>(e)->status); };

    // a crowd and a one-way link: down it, never up
    for (const bool down : {true, false}) {
        AgentWorld w;
        World& world = *w.world;
        NavigationSettings settings = in.settings;
        settings.runtime.sharedTargetAgents = 6;
        NavigationSystem system(world, settings, baked.set);
        std::vector<EntityId> crowd;
        for (int i = 0; i < 8; ++i) crowd.push_back(w.agent({-6.0f + static_cast<float>(i) * 1.5f, 0.0f, down ? 34.0f : 16.0f}));
        system.update(world, 0.05f);
        for (const EntityId e : crowd) w.go(e, {0.0f, 0.0f, down ? 12.0f : 34.0f});
        system.update(world, 0.05f);
        const uint32_t fromField = system.stats().fromFields;
        for (int t = 0; t < 400; ++t) system.update(world, 0.05f);
        int across = 0;
        for (const EntityId e : crowd) across += (world.get<Transform>(e)->position.z > 26.0f) != down;
        std::printf("  a crowd %s a one-way link: %u ways from the flow field, %d of 8 across\n", down ? "down" : "up", fromField, across);
        CHECK(down ? fromField == 8 && across == 8 : across == 0);
    }

    // a new destination while it crosses: it lands first, no jump; Stop: the same
    for (const bool stop : {false, true}) {
        AgentWorld w;
        World& world = *w.world;
        NavigationSystem system(world, in.settings, baked.set);
        const EntityId e = w.agent({0.0f, 0.0f, 34.0f});
        w.go(e, {0.0f, 0.0f, 10.0f});
        float longest = 0.0f;
        bool changed = false;
        Vec3 before = world.get<Transform>(e)->position;
        for (int t = 0; t < 500; ++t) {
            system.update(world, 0.05f);
            const Vec3 now = world.get<Transform>(e)->position;
            longest = std::max(longest, length(now - before));
            before = now;
            if (!changed && status(world, e) == NavStatus::OnLink && now.z < 27.0f) {
                changed = true;
                if (stop) {
                    NavDestination* d = world.get<NavDestination>(e);
                    d->mode = static_cast<uint32_t>(NavDestinationMode::Stop);
                    ++d->version;
                } else {
                    w.go(e, {8.0f, 0.0f, 16.0f});
                }
            }
        }
        std::printf("  %s while crossing a link: longest step %.2f m, ends at %.1f %.1f\n", stop ? "stopped" : "sent elsewhere", longest, before.x, before.z);
        CHECK(changed && longest < 0.5f);
        CHECK(stop ? status(world, e) == NavStatus::Idle && before.z < 24.0f && before.z > 21.0f : status(world, e) == NavStatus::Arrived && before.x > 7.0f);
    }

    // a closed door stays closed when the tiles around it are made again
    {
        AgentWorld w;
        World& world = *w.world;
        NavigationSystem system(world, in.settings, baked.set);
        const EntityId door = world.create();
        Transform* dt = world.add<Transform>(door);
        dt->position = {21.0f, 0.0f, -13.0f};
        dt->scale = {1, 1, 1};
        NavModifier* dm = world.add<NavModifier>(door);
        dm->shape = static_cast<uint32_t>(NavShape::Box);
        dm->size = {6.0f, 2.0f, 2.0f};
        dm->area = 5;
        system.setAreaEnabled(door, false);
        system.update(world, 0.05f);
        nav::NavPoint p;
        const auto open = [&] { return system.gameplayQuery(0)->samplePosition({21.0f, 0.0f, -13.0f}, 0.4f, system.filter(0, ~0u), p); };
        CHECK(!open());
        const EntityId crate = world.create();
        Transform* ct = world.add<Transform>(crate);
        ct->position = {21.0f, 0.5f, -9.0f};
        ct->scale = {1, 1, 1};
        NavObstacle* co = world.add<NavObstacle>(crate);
        co->shape = static_cast<uint32_t>(NavShape::Box);
        co->size = {1.0f, 1.0f, 1.0f};
        co->carve = 1;
        uint32_t rebuilt = 0;
        for (int t = 0; t < 30; ++t) {
            system.update(world, 0.05f);
            rebuilt += system.stats().tilesRebuilt;
        }
        CHECK(rebuilt > 0 && !open());
        world.destroy(crate);
        for (int t = 0; t < 30; ++t) system.update(world, 0.05f);
        CHECK(!open());
        system.setAreaEnabled(door, true);
        system.update(world, 0.05f);
        CHECK(open());
    }

    // it turns from where it faces; another type while its path is searched fails cleanly
    {
        AgentWorld w;
        World& world = *w.world;
        NavigationSettings settings = in.settings;
        settings.runtime.nodesPerTick = 16;  // searches take many ticks
        NavigationSystem system(world, settings, baked.set);
        const EntityId e = w.agent({-10.0f, 0.0f, 5.0f}), other = w.agent({-10.0f, 0.0f, 8.0f});
        const float facing = -1.5707963f;  // along +x, where it goes
        world.get<Transform>(e)->rotation = quatFromYawPitchRoll(facing);
        w.go(e, {10.0f, 0.0f, 5.0f});
        float most = 0.0f;
        for (int t = 0; t < 60; ++t) {
            system.update(world, 0.05f);
            most = std::max(most, std::abs(yawOf(world.get<Transform>(e)->rotation) - facing));
        }
        std::printf("  facing its way when it starts: turned by %.2f at most\n", most);
        CHECK(most < 0.1f && world.get<Transform>(e)->position.x > -9.0f);
        w.go(other, {0.0f, 0.0f, -18.0f});
        system.update(world, 0.05f);
        world.get<NavAgent>(other)->agentType = 7;
        for (int t = 0; t < 20; ++t) system.update(world, 0.05f);
        CHECK(status(world, other) == NavStatus::Failed && world.get<NavAgentState>(other)->failReason == static_cast<uint32_t>(NavFailReason::NoNavMesh));
    }

    // a ray without an end
    nav::NavQuery q;
    q.init(baked.set->agents[0].mesh.get());
    nav::AreaFilter all;
    nav::NavHit hit;
    CHECK(q.raycast({5.0f, 50.0f, 5.0f}, {0.0f, -1.0f, 0.0f}, FLT_MAX, all, hit) && std::abs(hit.distance - 50.0f) < 0.5f);
    CHECK(!q.raycast({5.0f, 50.0f, 5.0f}, {0.0f, 1.0f, 0.0f}, FLT_MAX, all, hit));
    CHECK(!q.raycast({5.0f, 50.0f, 5.0f}, {1.0f, 0.0f, 0.0f}, INFINITY, all, hit));
}

// Carving obstacles: the instance's own copy of the mesh, tiles rebuilt around the obstacle, others untouched.
void testCarving(std::shared_ptr<nav::NavMeshSet> meshes) {
    AgentWorld w, other;
    World& world = *w.world;
    NavigationSettings settings;
    settings.runtime.tileRebuildsPerTick = 2;
    NavigationSystem system(world, settings, meshes);
    NavigationSystem otherInstance(*other.world, settings, meshes);  // another instance of the same map
    // a cart across the straight way along z = 5
    const EntityId cart = world.create();
    Transform* ct = world.add<Transform>(cart);
    ct->position = {0.0f, 1.0f, 5.0f};
    ct->scale = {1, 1, 1};
    NavObstacle* co = world.add<NavObstacle>(cart);
    co->shape = static_cast<uint32_t>(NavShape::Box);
    co->size = {2.0f, 2.0f, 6.0f};
    co->carve = 1;
    uint32_t rebuilt = 0, mostPerTick = 0;
    double carveMs = 0.0;
    for (int t = 0; t < 30; ++t) {
        system.update(world, 0.05f);
        rebuilt += system.stats().tilesRebuilt;
        mostPerTick = std::max(mostPerTick, system.stats().tilesRebuilt);
        carveMs += system.stats().msCarve;
    }
    std::printf("  obstacle: %u tile rebuilds (at most %u per tick), %.2f ms in all, private mesh %.1f kB\n", rebuilt, mostPerTick, carveMs,
                static_cast<double>(system.stats().privateMeshBytes) / 1024.0);
    CHECK(system.stats().obstacles == 1 && rebuilt >= 1 && mostPerTick <= 2);
    nav::NavPoint p;
    CHECK(!system.gameplayQuery(0)->samplePosition({0.0f, 0.0f, 5.0f}, 0.3f, system.filter(0, ~0u), p));         // cut out here
    CHECK(otherInstance.gameplayQuery(0)->samplePosition({0.0f, 0.0f, 5.0f}, 0.3f, otherInstance.filter(0, ~0u), p));  // not in the other instance
    CHECK(otherInstance.stats().privateMeshBytes == 0);
    // an agent along z = 5 goes around it
    auto walk = [&](Vec3 from, Vec3 to, float& widest) {
        const EntityId a = w.agent(from);
        w.go(a, to);
        widest = 0.0f;
        system.update(world, 0.05f);  // (the system adds NavAgentState)
        for (int t = 0; t < 600 && world.get<NavAgentState>(a)->status != static_cast<uint32_t>(NavStatus::Arrived); ++t) {
            system.update(world, 0.05f);
            widest = std::max(widest, std::abs(world.get<Transform>(a)->position.z - 5.0f));
        }
        const bool arrived = world.get<NavAgentState>(a)->status == static_cast<uint32_t>(NavStatus::Arrived);
        world.destroy(a);  // (it would stand in the next one's destination)
        return arrived;
    };
    float widest = 0.0f;
    CHECK(walk({-12.0f, 0.0f, 5.0f}, {12.0f, 0.0f, 5.0f}, widest) && widest > 2.5f);
    std::printf("  around the obstacle: %.1f m off the straight line\n", widest);
    // an agent already walking around it when it goes away: the restored tiles change its corridor, it plans again
    const EntityId walker = w.agent({-12.0f, 0.0f, 5.0f});
    w.go(walker, {12.0f, 0.0f, 5.0f});
    for (int t = 0; t < 30; ++t) system.update(world, 0.05f);
    world.destroy(cart);
    float after = 0.0f;
    for (int t = 0; t < 600 && world.get<NavAgentState>(walker)->status != static_cast<uint32_t>(NavStatus::Arrived); ++t) {
        system.update(world, 0.05f);
        if (std::abs(world.get<Transform>(walker)->position.x) < 1.0f) after = std::abs(world.get<Transform>(walker)->position.z - 5.0f);
    }
    std::printf("  obstacle removed while walking: passes x = 0 at %.1f m off the line (status %u, reason %u, at %.1f %.1f)\n", after,
                world.get<NavAgentState>(walker)->status, world.get<NavAgentState>(walker)->failReason, world.get<Transform>(walker)->position.x,
                world.get<Transform>(walker)->position.z);
    CHECK(world.get<NavAgentState>(walker)->status == static_cast<uint32_t>(NavStatus::Arrived) && after < 1.5f);
    world.destroy(walker);
    CHECK(system.gameplayQuery(0)->samplePosition({0.0f, 0.0f, 5.0f}, 0.3f, system.filter(0, ~0u), p));  // back (the baked tile)
    float straight = 0.0f;
    CHECK(walk({-12.0f, 0.0f, 5.0f}, {12.0f, 0.0f, 5.0f}, straight) && straight < 1.0f);
}

// Open worlds: a shared destination (a flow field), and a long way over the hierarchical graph.
void testOpenWorld(std::shared_ptr<nav::NavMeshSet> basicMeshes) {
    std::printf("  flow field\n");
    {
        AgentWorld w;
        World& world = *w.world;
        NavigationSettings settings;
        settings.runtime.sharedTargetAgents = 8;
        NavigationSystem system(world, settings, basicMeshes);
        std::vector<EntityId> crowd;
        for (int i = 0; i < 12; ++i) crowd.push_back(w.agent({-20.0f + static_cast<float>(i % 6) * 2.0f, 0.0f, 10.0f + static_cast<float>(i / 6) * 2.0f}));
        system.update(world, 0.05f);  // on the mesh
        for (EntityId e : crowd) w.go(e, {15.0f, 0.0f, -8.0f});
        system.update(world, 0.05f);
        std::printf("    12 agents to one place: %u paths, %u of them from the flow field, %u A* nodes\n", system.stats().completed,
                    system.stats().fromFields, system.stats().nodes);
        CHECK(system.stats().fromFields == 12 && system.stats().queued == 0);
        int near = 0;
        for (int t = 0; t < 600; ++t) system.update(world, 0.05f);
        for (EntityId e : crowd) {
            const Vec3 d = world.get<Transform>(e)->position - Vec3{15.0f, 0.0f, -8.0f};
            near += std::sqrt(d.x * d.x + d.z * d.z) < 4.0f;
        }
        std::printf("    after 30 s: %d of 12 within 4 m of it\n", near);
        CHECK(near >= 10);
    }
    std::printf("  a long way over the hierarchical graph\n");
    {
        const auto t0 = std::chrono::steady_clock::now();
        nav::BakeInput in = navtest::openWorld(600.0f, 150, 3);
        nav::NavMeshBake bake;
        nav::bakeNavMesh(in, nullptr, bake);
        auto meshes = nav::createNavMeshSet(bake);
        CHECK(meshes && bake.agents[0].graph && !bake.agents[0].graph->empty());
        if (!meshes || !bake.agents[0].graph) return;
        const nav::NavHierarchy& graph = *bake.agents[0].graph;
        std::printf("    600 m world: %zu tiles, graph %zu portals / %zu edges, baked in %.1f s\n", bake.agents[0].tiles.size(), graph.nodes.size(),
                    graph.to.size(), msSince(t0) / 1000.0);
        // the graph's plan between two far corners
        nav::NavQuery q;
        q.init(meshes->agents[0].mesh.get(), 4096);
        nav::AreaFilter all;
        nav::NavPoint a, b;
        const bool placed = q.samplePosition({-250.0f, -14.0f, -250.0f}, 20.0f, all, a) && q.samplePosition({250.0f, -14.0f, 250.0f}, 20.0f, all, b);
        CHECK(placed);
        if (!placed) return;
        std::vector<WorldPosition> waypoints;
        uint32_t expanded = 0;
        CHECK(nav::planOverHierarchy(graph, *meshes->agents[0].mesh, *q.detour(), all.detour(), a.position, a.poly, b.position, b.poly, waypoints, &expanded));
        std::printf("    plan over the graph: %zu waypoints, %u graph nodes\n", waypoints.size(), expanded);
        // an agent walks it: searched exactly a few tiles at a time
        AgentWorld w;
        World& world = *w.world;
        NavigationSettings settings;
        settings.runtime.maxSearchNodes = 512;  // small searches: without the graph a 700 m path would wander
        NavigationSystem system(world, settings, meshes);
        NavAgent fast;
        fast.speed = 12.0f;
        fast.acceleration = 20.0f;
        const EntityId e = w.agent(a.position, fast);
        w.go(e, b.position);
        float walked = 0.0f;
        Vec3 last = a.position;
        int ticks = 0;
        system.update(world, 0.05f);
        for (; ticks < 4000 && world.get<NavAgentState>(e)->status != static_cast<uint32_t>(NavStatus::Arrived); ++ticks) {
            system.update(world, 0.05f);
            const Vec3 p = world.get<Transform>(e)->position;
            walked += std::sqrt(dot(p - last, p - last));
            last = p;
        }
        const float straight = std::sqrt(dot(b.position - a.position, b.position - a.position));
        const Vec3 off = world.get<Transform>(e)->position - b.position;
        const float miss = std::sqrt(off.x * off.x + off.z * off.z);
        std::printf("    walked %.0f m (straight %.0f m) in %.0f s, %.1f m from the goal\n", walked, straight, ticks * 0.05f, miss);
        CHECK(world.get<NavAgentState>(e)->status == static_cast<uint32_t>(NavStatus::Arrived) && miss < 2.0f && walked < straight * 1.5f);
    }
}

void testCharacterAgents() {
    // a world of colliders (the same scene), baked from the world, with Jolt physics moving characters
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerPhysicsComponents(reg);
    registerNavigationComponents(reg);
    reg.finalize();
    navtest::NullHost host;
    ServerSettings server;
    server.simulation.sleep = false;  // nobody is watching: still simulate
    MapInstance instance(host, 1, "Test", reg, server);
    World& world = instance.world();
    EntityId firstBox = kInvalidEntity;
    for (const navtest::Box& b : navtest::basicBoxes()) {
        const EntityId e = world.create();
        if (firstBox == kInvalidEntity) firstBox = e;
        Transform* t = world.add<Transform>(e);
        t->position = b.center;
        t->rotation = b.rotation;
        t->scale = {1, 1, 1};
        Collider* c = world.add<Collider>(e);
        c->shape = static_cast<uint32_t>(ColliderShape::Box);
        c->size = b.size;
        c->center = {0, 0, 0};
    }
    NavigationSettings settings;
    nav::BakeInput in = nav::gatherBakeInput(world, settings, nullptr);
    CHECK(in.meshes.size() == navtest::basicBoxes().size());
    // the input's stamp (what the editor asks instead of gathering again): the same until something the bake reads changes
    {
        const uint64_t stamp = nav::bakeInputStamp(world, settings, nullptr);
        CHECK(stamp == nav::bakeInputStamp(world, settings, nullptr));
        Transform* moved = world.get<Transform>(firstBox);
        const float y = moved->position.y;
        moved->position.y = y + 1.0f;
        CHECK(stamp != nav::bakeInputStamp(world, settings, nullptr));
        moved->position.y = y;
        CHECK(stamp == nav::bakeInputStamp(world, settings, nullptr));
        NavigationSettings coarser = settings;
        coarser.bake.cellSize *= 2.0f;
        CHECK(stamp != nav::bakeInputStamp(world, coarser, nullptr));
    }
    nav::NavMeshBake bake;
    nav::bakeNavMesh(in, nullptr, bake);
    auto meshes = nav::createNavMeshSet(bake);
    instance.setPhysics(std::make_unique<JoltPhysicsWorld>(PhysicsWorld::Role::Server));
    instance.addSystem(std::make_unique<NavigationSystem>(world, settings, meshes, &instance.simulation()));
    const navtest::BasicScene scene = navtest::basicScene();
    const EntityId npc = world.create();
    Transform* t = world.add<Transform>(npc);
    t->position = {0.0f, 0.0f, 3.0f};
    t->scale = {1, 1, 1};
    world.add<CharacterController>(npc);
    *world.get<CharacterController>(npc) = CharacterController{};
    NavAgent a;
    a.motion = static_cast<uint32_t>(NavMotion::CharacterController);
    a.speed = 4.0f;
    *world.add<NavAgent>(npc) = a;
    NavDestination* d = world.add<NavDestination>(npc);
    d->target = scene.stairsTop;
    d->version = 1;
    instance.start();
    int ticks = 0;
    float highest = 0.0f;
    for (; ticks < 600; ++ticks) {
        instance.tick();
        highest = std::max(highest, world.get<Transform>(npc)->position.y);
        if (world.get<NavAgentState>(npc)->status == static_cast<uint32_t>(NavStatus::Arrived)) break;
    }
    const Vec3 p = world.get<Transform>(npc)->position;
    std::printf("  up the stairs: %s after %.1f s at %.2f %.2f %.2f\n", world.get<NavAgentState>(npc)->status == 3 ? "arrived" : "not arrived",
                ticks * instance.tickInterval(), p.x, p.y, p.z);
    CHECK(world.get<NavAgentState>(npc)->status == static_cast<uint32_t>(NavStatus::Arrived));
    CHECK(std::abs(p.y - 2.0f) < 0.2f && std::abs(p.x - scene.stairsTop.x) < 0.6f && std::abs(p.z - scene.stairsTop.z) < 0.6f);
}

// ---- hundreds of kilometers from the origin

nav::BakeInput movedBy(nav::BakeInput in, Vec3 offset) {
    const auto move = [&](nav::Bounds& b) {
        for (int i = 0; i < 3; ++i) {
            const double d = i == 0 ? offset.x : i == 1 ? offset.y : offset.z;
            b.min[i] += d;
            b.max[i] += d;
        }
    };
    move(in.bounds);
    for (nav::MeshSource& m : in.meshes) m.origin += offset, nav::finishSource(m);
    for (nav::HeightFieldSource& h : in.heightFields) h.origin += offset, move(h.bounds);
    for (nav::VolumeSource& v : in.volumes) v.center += offset, move(v.bounds);
    for (nav::LinkSource& l : in.links) l.start += offset, l.end += offset, move(l.bounds);
    for (nav::WaterSource& w : in.waters) w.center += offset, move(w.bounds);
    return in;
}

// The basic scene with a road, a pond and a link up to the island.
nav::BakeInput richScene() {
    const navtest::BasicScene scene = navtest::basicScene();
    nav::BakeInput in = scene.input;
    nav::VolumeSource road;
    road.center = {0.0f, 0.0f, 6.0f};
    road.halfSize = {3.0f, 1.0f, 1.5f};
    road.yaw = 0.3f;
    road.area = 4;
    road.bounds.add(Vec3{-4.0f, -1.0f, 2.0f});
    road.bounds.add(Vec3{4.0f, 1.0f, 10.0f});
    in.volumes.push_back(road);
    nav::WaterSource pond;
    pond.ocean = false;
    pond.center = {-18.0f, 0.2f, 12.0f};
    pond.height = 0.2f;
    pond.halfX = pond.halfZ = 2.0f;
    pond.depth = 3.0f;
    pond.bounds.add(Vec3{-20.0f, -2.8f, 10.0f});
    pond.bounds.add(Vec3{-16.0f, 0.2f, 14.0f});
    in.waters.push_back(pond);
    nav::LinkSource link;
    link.entity = 4242;
    link.start = {8.0f, 0.0f, 17.0f};
    link.end = {3.0f, 10.0f, 17.0f};
    link.bounds.add(link.start);
    link.bounds.add(link.end);
    in.links.push_back(link);
    return in;
}

// Agents on a mesh that was moved by `offset`: where they are after every tick, from there.
std::vector<Vec3> walksAt(std::shared_ptr<nav::NavMeshSet> meshes, Vec3 offset, int& arrived) {
    const navtest::BasicScene scene = navtest::basicScene();
    const WorldPosition o = offset;
    AgentWorld w;
    World& world = *w.world;
    NavigationSystem system(world, NavigationSettings{}, meshes);
    // something to walk around, cut out of the mesh
    const EntityId cart = world.create();
    Transform* t = world.add<Transform>(cart);
    t->position = o + Vec3{8.0f, 1.0f, -6.0f};
    t->scale = {1, 1, 1};
    NavObstacle* obstacle = world.add<NavObstacle>(cart);
    obstacle->size = {2.0f, 2.0f, 5.0f};
    obstacle->carve = 1;
    const std::pair<Vec3, Vec3> ways[] = {{{-20.0f, 0.0f, -5.0f}, scene.rampTop}, {{2.0f, 0.0f, -6.0f}, {14.0f, 0.0f, -6.0f}}, {scene.wallA, scene.behindWall}, {{12.0f, 0.0f, 12.0f}, scene.island}};
    std::vector<EntityId> agents;
    for (const auto& [from, to] : ways) {
        agents.push_back(w.agent(o + from));
        NavDestination* d = world.add<NavDestination>(agents.back());
        d->target = o + to;
        d->version = 1;
    }
    std::vector<Vec3> at;
    for (int i = 0; i < 500; ++i) {
        system.update(world, 0.05f);
        world.events().endFrame();
        for (const EntityId e : agents) at.push_back(world.get<Transform>(e)->position - o);
    }
    arrived = 0;
    for (const EntityId e : agents) arrived += world.get<NavAgentState>(e)->status == static_cast<uint32_t>(NavStatus::Arrived) && world.get<NavAgentState>(e)->failReason == 0;
    return at;
}

float farthest(const std::vector<Vec3>& a, const std::vector<Vec3>& b) {
    float most = a.size() == b.size() ? 0.0f : 1e9f;
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) most = std::max(most, length(a[i] - b[i]));
    return most;
}

void testFarAway() {
    // whole tiles away: the same mesh, there
    const Vec3 offset{800000.0f, 0.0f, -640000.0f};
    const WorldPosition o = offset;
    const nav::BakeInput input = richScene();
    const Baked near = bake(input), far = bake(movedBy(input, offset));
    CHECK(near.set && far.set && near.set->agents.size() == 1 && far.set->agents.size() == 1);
    if (!near.set || !far.set) return;
    {
        const nav::DebugMesh a = nav::debugMesh(*near.set->agents[0].mesh), b = nav::debugMesh(*far.set->agents[0].mesh);
        CHECK(a.polygons.size() == b.polygons.size() && a.tiles.size() == b.tiles.size() && a.links.size() == 1 && b.links.size() == 1);
        // (Detour may keep the tiles in another order)
        const auto corners = [](const nav::DebugMesh& m, const WorldPosition& from) {
            std::vector<Vec3> out;
            for (const nav::DebugPolygon& p : m.polygons)
                for (uint32_t i = 0; i < p.count; ++i) out.push_back(p.verts[i] - from);
            std::sort(out.begin(), out.end(), [](Vec3 l, Vec3 r) {
                const auto key = [](Vec3 v) { return std::tuple(std::lround(v.x * 8.0f), std::lround(v.z * 8.0f), std::lround(v.y * 16.0f)); };
                return key(l) < key(r);
            });
            return out;
        };
        const float most = farthest(corners(a, WorldPosition{}), corners(b, o));
        std::printf("  %zu polygons, vertices at most %.6f m from where they are at the origin\n", b.polygons.size(), most);
        CHECK(most < 1e-4f);
    }
    const nav::AreaFilter all;
    nav::NavQuery qa, qb;
    qa.init(near.set->agents[0].mesh.get());
    qb.init(far.set->agents[0].mesh.get());
    const navtest::BasicScene scene = navtest::basicScene();
    for (const Vec3 to : {scene.rampTop, scene.stairsTop, scene.behindWall}) {
        WorldPosition ca[64], cb[64];
        nav::PathResult ra, rb;
        const int na = qa.findPath(scene.floor, to, all, ca, 64, &ra), nb = qb.findPath(o + scene.floor, o + to, all, cb, 64, &rb);
        CHECK(na == nb && ra == nav::PathResult::Complete && rb == ra);
        for (int i = 0; i < std::min(na, nb); ++i) CHECK(length((cb[i] - o) - static_cast<Vec3>(ca[i])) < 1e-3f);
    }
    nav::NavPoint pa, pb;
    nav::NavHit ha, hb;
    // a point between the steps of floats there (6 cm)
    const Vec3 fine{3.013f, 0.0f, 2.027f};
    CHECK(qb.samplePosition(o + fine, 0.2f, all, pb) && length((pb.position - o) - Vec3{fine.x, (pb.position - o).y, fine.z}) < 1e-4f);
    CHECK(qa.raycast({12.0f, 20.0f, 0.3f}, {0.1f, -1.0f, 0.0f}, 100.0f, all, ha) && qb.raycast(o + Vec3{12.0f, 20.0f, 0.3f}, {0.1f, -1.0f, 0.0f}, 100.0f, all, hb));
    CHECK(length((hb.position - o) - static_cast<Vec3>(ha.position)) < 1e-3f && std::abs(ha.distance - hb.distance) < 1e-3f);
    CHECK(qa.linecast(scene.wallA, scene.wallB, all, ha) && qb.linecast(o + scene.wallA, o + scene.wallB, all, hb) && length((hb.position - o) - static_cast<Vec3>(ha.position)) < 1e-3f);
    CHECK(qa.samplePosition({0.0f, 0.0f, 6.0f}, 0.3f, all, pa) && qb.samplePosition(o + Vec3{0.0f, 0.0f, 6.0f}, 0.3f, all, pb) && pa.area == 4 && pb.area == 4);

    int arrivedNear = 0, arrivedFar = 0;
    const std::vector<Vec3> a = walksAt(near.set, {}, arrivedNear), b = walksAt(far.set, offset, arrivedFar);
    std::printf("  4 agents (around an obstacle, over a link): %d and %d arrive, at most %.4f m apart on their way\n", arrivedNear, arrivedFar, farthest(a, b));
    CHECK(arrivedNear == 4 && arrivedFar == 4 && farthest(a, b) < 0.01f);

    // anywhere, and through the files
    const WorldPosition odd = WorldPosition::at(912345.678, 0.0, 654321.987);
    nav::BakeInput there = input;
    {
        const Vec3 whole{912345.0f, 0.0f, 654321.0f};
        there = movedBy(movedBy(input, whole), odd - whole);
    }
    const Baked elsewhere = bake(there);
    const fs::path folder = tempFolder("far");
    std::string error;
    nav::NavMeshBake read;
    CHECK(elsewhere.set && nav::writeNavMeshFolder(folder, elsewhere.bake, &error) && nav::readNavMeshFolder(folder, read, true, &error));
    if (const auto set = nav::createNavMeshSet(read, &error)) {
        nav::NavQuery q;
        q.init(set->agents[0].mesh.get());
        WorldPosition corners[64];
        for (const Vec3 to : {scene.rampTop, scene.stairsTop, scene.behindWall}) {
            nav::PathResult result;
            const int n = q.findPath(odd + scene.floor, odd + to, all, corners, 64, &result), m = qa.findPath(scene.floor, to, all, corners + 32, 32);
            CHECK(n >= 2 && m >= 2 && result == nav::PathResult::Complete && length((corners[n - 1] - odd) - to) < 0.35f);
        }
        const std::shared_ptr<const nav::NavHierarchy> graph = [&] {
            auto g = std::make_shared<nav::NavHierarchy>();
            CHECK(g->read(folder / "Humanoid.navgraph", &error));
            return g;
        }();
        CHECK(!graph->empty() && elsewhere.bake.agents[0].graph && graph->nodes.size() == elsewhere.bake.agents[0].graph->nodes.size() &&
              length(graph->nodes[0].position - elsewhere.bake.agents[0].graph->nodes[0].position) == 0.0f);
    } else {
        CHECK(false);
    }

    // long ways over the graph
    const nav::BakeInput open = navtest::openWorld(300.0f, 40, 9);
    const Baked wideNear = bake(open), wideFar = bake(movedBy(open, offset));
    CHECK(wideNear.set && wideFar.set);
    if (wideNear.set && wideFar.set) {
        const auto plan = [&](const Baked& w, const WorldPosition& from) {
            nav::NavQuery q;
            q.init(w.set->agents[0].mesh.get());
            nav::NavPoint s, g;
            std::vector<WorldPosition> waypoints;
            CHECK(q.samplePosition(from + Vec3{-120.0f, -14.0f, -120.0f}, 20.0f, all, s) && q.samplePosition(from + Vec3{120.0f, -14.0f, 120.0f}, 20.0f, all, g));
            CHECK(nav::planOverHierarchy(*w.bake.agents[0].graph, *w.set->agents[0].mesh, *q.detour(), all.detour(), s.position, s.poly, g.position, g.poly, waypoints));
            float way = 0.0f;
            for (size_t i = 1; i < waypoints.size(); ++i) way += length(waypoints[i] - waypoints[i - 1]);
            return way;
        };
        const float wayNear = plan(wideNear, WorldPosition{}), wayFar = plan(wideFar, o);
        std::printf("  over the graph of a wide map: %.3f m and %.3f m\n", wayNear, wayFar);
        CHECK(std::abs(wayNear - wayFar) < 0.1f);
    }
}

// A bake written before positions were exact (engine 0.7): still read, and the same as a new one.
void testOldFiles() {
    const fs::path folder = fs::path(ME_NAVIGATION_TEST_DATA) / "floats.navmesh";
    nav::NavMeshBake old;
    std::string error;
    CHECK(nav::readNavMeshFolder(folder, old, true, &error));
    if (!error.empty()) std::printf("  %s\n", error.c_str());
    const std::shared_ptr<nav::NavMeshSet> set = nav::createNavMeshSet(old, &error);
    const Baked now = bake(richScene());
    CHECK(set && now.set && set->agents.size() == 1);
    if (!set || !now.set || set->agents.empty()) return;
    const nav::DebugMesh a = nav::debugMesh(*set->agents[0].mesh), b = nav::debugMesh(*now.set->agents[0].mesh);
    CHECK(a.polygons.size() == b.polygons.size() && a.links.size() == 1 && b.links.size() == 1 && length(a.links[0].end - b.links[0].end) < 1e-3f);
    std::vector<Vec3> va, vb;
    for (const nav::DebugPolygon& p : a.polygons) va.insert(va.end(), p.verts, p.verts + p.count);
    for (const nav::DebugPolygon& p : b.polygons) vb.insert(vb.end(), p.verts, p.verts + p.count);
    std::printf("  %zu polygons, at most %.6f m from those of a new bake\n", a.polygons.size(), farthest(va, vb));
    CHECK(farthest(va, vb) < 1e-3f);
    nav::NavHierarchy graph;
    CHECK(graph.read(folder / "Humanoid.navgraph", &error) && graph.nodes.size() == now.bake.agents[0].graph->nodes.size());
    for (size_t i = 0; i < std::min(graph.nodes.size(), now.bake.agents[0].graph->nodes.size()); ++i)
        CHECK(length(graph.nodes[i].position - now.bake.agents[0].graph->nodes[i].position) < 0.01f);
    // its TileCache layers too: an obstacle is cut out
    int arrivedOld = 0, arrivedNew = 0;
    const std::vector<Vec3> walkOld = walksAt(set, {}, arrivedOld), walkNew = walksAt(now.set, {}, arrivedNew);
    CHECK(arrivedOld == 4 && arrivedNew == 4 && farthest(walkOld, walkNew) < 0.05f);
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // everything printed so far stays visible if a test crashes
    navtest::installCrashReport();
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
        // inside the 3 m platform (x 15..23): solid, not a floor under its roof (the roof is 2.5 m above)
        CHECK(!q.samplePosition({19.0f, 0.5f, 0.0f}, 1.0f, all, p) || p.position.y > 2.7f);
        // reachable: up the ramp, up the stairs, around the wall; not: the island
        CHECK(q.isReachable(scene.floor, scene.rampTop, all));
        CHECK(q.isReachable(scene.floor, scene.stairsTop, all));
        CHECK(!q.isReachable(scene.floor, scene.island, all));
        WorldPosition corners[64];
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
        // the TileCache layers (carving obstacles) are read from the folder when an instance first needs them
        if (first) {
            auto layers = first->layersOf("Humanoid");
            size_t count = 0;
            for (const nav::TileData& t : layers ? *layers : std::vector<nav::TileData>{}) count += t.layers.size();
            CHECK(layers && layers->size() == basic.bake.agents[0].tiles.size() && count > 0);
        }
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
        // a client of a streaming map: only the cells it is given, read on a thread, removed when not given any more
        {
            nav::NavMeshStreamer streamer;
            CHECK(streamer.open(cellFolder, NavigationSettings{}.agentTypes, &error) && streamer.cellSize() == 32.0f);
            auto settle = [&](const std::vector<nav::NavMeshStreamer::Cell>& cells) {
                for (int i = 0; i < 2000; ++i) {
                    streamer.update(cells);
                    if (streamer.stats().pending == 0) return;
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            };
            uint32_t inCell = 0;
            for (const nav::TileData& t : cell) inCell += t.mesh.empty() ? 0 : 1;
            settle({{0, 0}});
            const nav::LoadedAgentMesh* m = streamer.agentMesh(0);
            CHECK(m && streamer.stats().cells == 1 && m->tiles == inCell);
            if (m) {
                nav::NavQuery sq;
                sq.init(m->mesh.get());
                nav::AreaFilter all;
                nav::NavPoint p;
                CHECK(sq.samplePosition({10.0f, 0.0f, 10.0f}, 1.0f, all, p) && !sq.samplePosition({-10.0f, 0.0f, -10.0f}, 1.0f, all, p));
                settle({{-1, -1}, {-1, -1}});
                CHECK(streamer.stats().cells == 1 && !sq.samplePosition({10.0f, 0.0f, 10.0f}, 1.0f, all, p) &&
                      sq.samplePosition({-10.0f, 0.0f, -10.0f}, 1.0f, all, p));
                settle({});
                CHECK(m->tiles == 0 && streamer.stats().cells == 0 && streamer.stats().bytes == 0);
            }
            CHECK(!nav::NavMeshStreamer{}.open(folder, NavigationSettings{}.agentTypes, &error));  // not baked for streaming
        }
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

    std::printf("colliders of every shape, and bodies made of several\n");
    {
        ComponentRegistry reg;
        registerBuiltins(reg);
        registerPhysicsComponents(reg);
        registerNavigationComponents(reg);
        struct StaticTag {
            uint8_t unused = 0;
        };
        reg.add<StaticTag>("MultiEngine.Static", {});
        reg.finalize();
        World world(reg);
        NavigationSettings settings;
        const auto gather = [&] { return nav::gatherBakeInput(world, settings, nullptr); };
        const auto close = [](const nav::Bounds& b, Vec3 lo, Vec3 hi) {
            return std::abs(b.min[0] - lo.x) < 0.03f && std::abs(b.min[1] - lo.y) < 0.03f && std::abs(b.min[2] - lo.z) < 0.03f && std::abs(b.max[0] - hi.x) < 0.03f &&
                   std::abs(b.max[1] - hi.y) < 0.03f && std::abs(b.max[2] - hi.z) < 0.03f;
        };
        const EntityId body = world.create();  // no collider of its own; turned a quarter about y: its x is the world's -z
        world.add<Transform>(body)->position = {10, 0, 0};
        world.get<Transform>(body)->rotation = axisAngle({0, 1, 0}, 1.5707963f);
        world.add(reg.idOf("MultiEngine.Static"), body);
        const auto part = [&](ColliderShape shape, Vec3 center) {
            const EntityId e = world.create();
            Collider c;
            c.shape = static_cast<uint32_t>(shape);
            c.center = center;
            c.radius = 0.5f, c.topRadius = 0.25f, c.height = 2.0f;
            c.body = body;
            *world.add<Collider>(e) = c;
            return e;
        };
        const EntityId drum = part(ColliderShape::Cylinder, {3, 1, 0});
        nav::BakeInput in = gather();
        CHECK(in.meshes.size() == 1 && in.meshes[0].solid && close(in.meshes[0].bounds, {9.5f, 0, -3.5f}, {10.5f, 2, -2.5f}));
        const uint64_t stamp = nav::bakeInputStamp(world, settings, nullptr);
        world.get<Collider>(drum)->rotation = axisAngle({0, 0, 1}, 1.5707963f);  // lies along the body's x
        CHECK(stamp != nav::bakeInputStamp(world, settings, nullptr));
        in = gather();
        CHECK(in.meshes.size() == 1 && close(in.meshes[0].bounds, {9.5f, 0.5f, -4.0f}, {10.5f, 1.5f, -2.0f}));
        const uint64_t turned = nav::bakeInputStamp(world, settings, nullptr);
        world.get<Transform>(body)->position.x = 11;  // the part has no Transform: its body's counts
        CHECK(turned != nav::bakeInputStamp(world, settings, nullptr));
        world.get<Transform>(body)->position.x = 10;
        world.destroy(drum);
        part(ColliderShape::TaperedCapsule, {0, 1, 0});
        part(ColliderShape::TaperedCylinder, {0, 1, 0});
        part(ColliderShape::Plane, {0, 0, 0});
        in = gather();
        CHECK(in.meshes.size() == 3 && in.meshes[0].solid && in.meshes[1].solid && !in.meshes[2].solid);
        for (size_t i = 0; i < 2 && in.meshes.size() == 3; ++i) CHECK(close(in.meshes[i].bounds, {9.5f, 0, -0.5f}, {10.5f, 2, 0.5f}));
        // a body that moves, or is a zone, takes its parts with it
        world.add<RigidBody>(body)->motion = static_cast<uint32_t>(BodyMotion::Kinematic);
        CHECK(gather().meshes.empty());
        world.get<RigidBody>(body)->motion = static_cast<uint32_t>(BodyMotion::Static);
        CHECK(gather().meshes.size() == 3);
        world.add<Collider>(body)->trigger = 1;
        CHECK(gather().meshes.empty());
    }
    {   // the convex hull behind the ConvexHull shape: a cube's corners, whatever lies inside and on its faces
        std::vector<Vec3> points;
        for (int i = 0; i <= 4; ++i)
            for (int j = 0; j <= 4; ++j)
                for (int k = 0; k <= 4; ++k) points.push_back({i * 0.5f - 1.0f, j * 0.5f - 1.0f, k * 0.5f - 1.0f});
        const std::vector<uint32_t> hull = convexHull(points);
        CHECK(hull.size() >= 36 && hull.size() % 3 == 0);
        float volume = 0.0f;
        for (size_t i = 0; i + 2 < hull.size(); i += 3) {
            const Vec3 a = points[hull[i]], b = points[hull[i + 1]], c = points[hull[i + 2]];
            volume += (a.x * (b.y * c.z - b.z * c.y) + a.y * (b.z * c.x - b.x * c.z) + a.z * (b.x * c.y - b.y * c.x)) / 6.0f;
        }
        CHECK(std::abs(volume - 8.0f) < 1e-3f);  // closed, turned outwards
        points.assign(20, Vec3{1, 2, 3});
        CHECK(convexHull(points).empty());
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

            std::printf("3D rays into the mesh\n");
            // straight down and at an angle onto the ramp (y = 0.3 x - 1.5 between x = 5 and 15) and the stairs
            CHECK(q.raycast({10.0f, 20.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 100.0f, all, hit) && std::abs(hit.position.y - 1.5f) < 0.35f && hit.normal.y > 0.9f);
            const Vec3 eye{0.0f, 12.0f, 14.0f}, onRamp{12.0f, 2.1f, 0.0f};
            CHECK(q.raycast(eye, onRamp - eye, 100.0f, all, hit) && std::sqrt(dot(hit.position - onRamp, hit.position - onRamp)) < 0.4f);
            CHECK(std::abs(hit.distance - std::sqrt(dot(hit.position - eye, hit.position - eye))) < 1e-3f);
            CHECK(q.raycast({-7.0f, 10.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 100.0f, all, hit) && hit.position.y > 0.6f && hit.position.y < 1.2f);
            // the nearest hit wins: the island's top, not the floor under it
            CHECK(q.raycast({0.0f, 30.0f, 17.0f}, {0.0f, -1.0f, 0.0f}, 100.0f, all, hit) && std::abs(hit.position.y - 10.0f) < 0.3f);
            // over the hole there is nothing; too short a ray hits nothing either
            CHECK(!q.raycast({-8.0f, 5.0f, -6.0f}, {0.0f, -1.0f, 0.0f}, 100.0f, all, hit));
            CHECK(!q.raycast({10.0f, 20.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 5.0f, all, hit));
            // the area mask: the road is not hit without area 4 (the ray goes on to... nothing under it)
            CHECK(q.raycast({0.0f, 5.0f, 6.0f}, {0.0f, -1.0f, 0.0f}, 100.0f, all, hit) && hit.area == 4);
            CHECK(!q.raycast({0.0f, 5.0f, 6.0f}, {0.0f, -1.0f, 0.0f}, 100.0f, noRoad, hit));
            // a long camera ray across the whole scene (many steps) still finds the floor far away
            CHECK(q.raycast({-23.0f, 3.0f, 23.0f}, Vec3{40.0f, -3.1f, -40.0f}, 200.0f, all, hit) && std::abs(hit.position.y) < 0.3f);

            std::printf("random points\n");
            uint32_t rng = 12345;
            int inside = 0;
            for (int i = 0; i < 50; ++i) {
                nav::NavPoint r;
                if (!q.randomPointInRadius({0.0f, 0.0f, 0.0f}, 6.0f, all, rng, r)) continue;
                const float d = std::sqrt(r.position.x * r.position.x + r.position.z * r.position.z);
                inside += d <= 6.01f && std::abs(r.position.y) < 0.5f;
            }
            CHECK(inside >= 45);
        } else {
            CHECK(false);
        }
    }

    std::printf("queries through a map instance (C# exports)\n");
    testExports(basic.set);

    std::printf("agents (Direct)\n");
    testDirectAgents(basic.set);
    std::printf("agents (CharacterController, physics)\n");
    testCharacterAgents();
    std::printf("avoidance\n");
    testAvoidance(basic.set);
    std::printf("sleeping cells\n");
    testSleepingCells(basic.set);
    std::printf("areas and links\n");
    testAreasAndLinks();
    testChangesWhileWalking();
    std::printf("carving obstacles\n");
    testCarving(basic.set);
    std::printf("open worlds\n");
    testOpenWorld(basic.set);
    std::printf("hundreds of kilometers from the origin\n");
    testFarAway();
    std::printf("files from before positions were exact\n");
    testOldFiles();

    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
