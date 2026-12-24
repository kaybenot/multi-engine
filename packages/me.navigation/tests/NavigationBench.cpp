// Benchmark of package me.navigation (docs/design/navigation-benchmark.md): a generated open world,
// N agents walking to random destinations, the navigation system's time per tick and its phases.
//
//   navigation_bench.exe --scene open1k --agents 100,1000,2000,5000 --threads 1,8 --ticks 600
//   navigation_bench.exe --scene open4k --long 200 --threads 16      (long ways: the hierarchical graph)
//   navigation_bench.exe --scene open1k --crowd 1000 --threads 16    (many agents to one place: flow fields)
//   navigation_bench.exe --scene open4k --stream                     (a client streaming tiles with the cells)
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

#include <DetourNavMeshQuery.h>

#include "TestScenes.h"
#include "me/navigation/NavHierarchy.h"
#include "me/navigation/NavMeshBuild.h"
#include "me/navigation/NavMeshFiles.h"
#include "me/navigation/NavMeshStreamer.h"
#include "me/navigation/NavMesh.h"
#include "me/navigation/NavQuery.h"
#include "me/navigation/NavigationComponents.h"
#include "me/navigation/NavigationSystem.h"
#include "me/replication/WorkerPool.h"
#include "me/world/Builtins.h"
#include "me/world/ComponentRegistry.h"
#include "me/world/World.h"

using namespace me;

namespace {

std::vector<int> parseList(const char* s) {
    std::vector<int> out;
    for (const char* p = s; *p;) {
        out.push_back(std::atoi(p));
        while (*p && *p != ',') ++p;
        if (*p == ',') ++p;
    }
    return out;
}

struct Rng {
    uint32_t s;
    float next() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return static_cast<float>(s >> 8) / 16777216.0f;
    }
};

struct Series {
    std::vector<float> v;
    float avg() const {
        double sum = 0;
        for (float x : v) sum += x;
        return v.empty() ? 0.0f : static_cast<float>(sum / static_cast<double>(v.size()));
    }
    float p95() const {
        if (v.empty()) return 0.0f;
        std::vector<float> s = v;
        std::sort(s.begin(), s.end());
        return s[std::min(s.size() - 1, s.size() * 95 / 100)];
    }
};

struct Result {
    Series total, requests, steer, avoid, move, correct, gather, scatter;
    double carveMs = 0, firstCarveMs = 0;
    uint64_t tilesRebuilt = 0;
    double rebuildTickMs = 0;  // carve time of the ticks that rebuilt tiles
    size_t privateBytes = 0;
    double nodes = 0, completed = 0;
    size_t pathBytes = 0;
    uint32_t moving = 0;
};

Result run(std::shared_ptr<nav::NavMeshSet> meshes, float size, int agents, int threads, int warmup, int ticks, int quality, uint32_t seed,
           std::vector<Vec3>* finalPositions = nullptr, int obstacles = 0) {
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNavigationComponents(reg);
    reg.finalize();
    World world(reg);
    NavigationSettings settings;
    NavigationSystem system(world, settings, meshes);
    // agents on random points of the mesh, each with its own clock for new destinations
    nav::NavQuery q;
    q.init(meshes->agents[0].mesh.get(), 4096);
    nav::AreaFilter all;
    Rng rng{seed};
    struct Walker {
        EntityId e;
        float next;
    };
    std::vector<Walker> walkers;
    for (int i = 0; i < agents; ++i) {
        nav::NavPoint p;
        for (int tries = 0; tries < 20; ++tries)
            if (q.samplePosition({(rng.next() - 0.5f) * (size - 60.0f), 0.0f, (rng.next() - 0.5f) * (size - 60.0f)}, 8.0f, all, p)) break;
        const EntityId e = world.create();
        Transform* t = world.add<Transform>(e);
        t->position = p.position;
        t->scale = {1, 1, 1};
        NavAgent a;
        a.speed = 3.0f + 2.0f * rng.next();
        a.quality = static_cast<uint8_t>(quality);
        *world.add<NavAgent>(e) = a;
        walkers.push_back({e, rng.next() * 3.0f});
    }
    // carving obstacles (carts, barricades) that move every 2 s
    std::vector<EntityId> carts;
    for (int i = 0; i < obstacles; ++i) {
        nav::NavPoint p;
        q.samplePosition({(rng.next() - 0.5f) * (size - 100.0f), 0.0f, (rng.next() - 0.5f) * (size - 100.0f)}, 8.0f, all, p);
        const EntityId e = world.create();
        Transform* t = world.add<Transform>(e);
        t->position = p.position + Vec3{0.0f, 1.0f, 0.0f};
        t->scale = {1, 1, 1};
        NavObstacle* o = world.add<NavObstacle>(e);
        o->shape = static_cast<uint32_t>(NavShape::Box);
        o->size = {3.0f, 2.0f, 3.0f};
        o->carve = 1;
        carts.push_back(e);
    }
    WorkerPool pool(threads > 1 ? static_cast<unsigned>(threads - 1) : 0u);
    WorkerPool::Scope scope(threads > 1 ? &pool : nullptr);
    const float dt = 0.05f;
    Result r;
    uint32_t pick = seed ^ 0x55u;
    for (int tick = 0; tick < warmup + ticks; ++tick) {
        const float now = static_cast<float>(tick) * dt;
        for (Walker& w : walkers) {
            if (now < w.next) continue;
            w.next = now + 3.0f + 5.0f * rng.next();
            const Vec3 at = world.get<Transform>(w.e)->position;
            nav::NavPoint p;
            if (!q.randomPointInRadius(at, 150.0f, all, pick, p)) continue;
            NavDestination* d = world.add<NavDestination>(w.e);
            d->target = p.position;
            ++d->version;
        }
        if (tick % 40 == 39)
            for (EntityId c : carts) world.get<Transform>(c)->position.x += 2.0f;
        system.update(world, dt);
        world.events().endFrame();
        if (tick == 0) r.firstCarveMs = system.stats().msCarve;
        if (tick < warmup) continue;
        r.carveMs += system.stats().msCarve;
        r.tilesRebuilt += system.stats().tilesRebuilt;
        if (system.stats().tilesRebuilt) r.rebuildTickMs += system.stats().msCarve;
        r.privateBytes = system.stats().privateMeshBytes;
        const NavigationSystem::Stats& s = system.stats();
        r.total.v.push_back(s.msTotal);
        r.requests.v.push_back(s.msRequests);
        r.steer.v.push_back(s.msSteer);
        r.avoid.v.push_back(s.msAvoid);
        r.move.v.push_back(s.msMove);
        r.correct.v.push_back(s.msCorrect);
        r.gather.v.push_back(s.msGather);
        r.scatter.v.push_back(s.msScatter);
        r.nodes += s.nodes;
        r.completed += s.completed;
        r.pathBytes = s.pathBytes;
        r.moving = s.moving;
    }
    if (finalPositions)
        for (const Walker& w : walkers) finalPositions->push_back(world.get<Transform>(w.e)->position);
    return r;
}

float maxOf(const Series& s) { return s.v.empty() ? 0.0f : *std::max_element(s.v.begin(), s.v.end()); }
double msSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// Long ways (open worlds): plans over the hierarchical graph against Detour's A* over the whole way, then agents
// walking routes of one to two kilometers.
void runLong(const nav::NavMeshBake& bake, const NavigationSettings& bakeSettings, std::shared_ptr<nav::NavMeshSet> meshes, float size, int agents,
             int threads) {
    const nav::NavHierarchy* graph = bake.agents[0].graph.get();
    if (!graph || graph->empty()) {
        std::printf("no hierarchical graph\n");
        return;
    }
    // (built again here only to time it: the bake makes it after the tiles, on one thread)
    const auto tg = std::chrono::steady_clock::now();
    if (nav::NavMeshPtr whole = nav::createNavMesh(bake.agents[0], bake.tileSize, 0)) nav::buildHierarchy(*whole, bakeSettings);
    std::printf("graph: %zu portals, %zu edges, %.2f MB, built in %.2f s\n", graph->nodes.size(), graph->to.size(),
                static_cast<double>(graph->bytes()) / (1024.0 * 1024.0), msSince(tg) / 1000.0);
    nav::NavQuery q, big;
    q.init(meshes->agents[0].mesh.get(), 4096);
    big.init(meshes->agents[0].mesh.get(), 65535);
    nav::AreaFilter all;
    Rng rng{77};
    // points on the ground (sampled from below: not on the roofs)
    auto ground = [&](nav::NavPoint& p) {
        for (int tries = 0; tries < 50; ++tries)
            if (q.samplePosition({(rng.next() - 0.5f) * (size - 60.0f), -14.0f, (rng.next() - 0.5f) * (size - 60.0f)}, 20.0f, all, p)) return true;
        return false;
    };
    Series planMs, planNodes, plainMs, ratio;
    int plans = 0, planned = 0, plainFound = 0, plainOut = 0;
    std::vector<WorldPosition> waypoints;
    std::vector<dtPolyRef> path(8192);
    for (int i = 0; i < 400 && plans < 100; ++i) {
        nav::NavPoint a, b;
        if (!ground(a) || !ground(b)) continue;
        const Vec3 d = b.position - a.position;
        const float straight = std::sqrt(d.x * d.x + d.z * d.z);
        if (straight < size * 0.25f) continue;
        ++plans;
        uint32_t expanded = 0;
        auto t0 = std::chrono::steady_clock::now();
        const bool ok = nav::planOverHierarchy(*graph, *meshes->agents[0].mesh, *q.detour(), all.detour(), a.position, a.poly, b.position, b.poly, waypoints, &expanded);
        planMs.v.push_back(static_cast<float>(msSince(t0)));
        planNodes.v.push_back(static_cast<float>(expanded));
        planned += ok;
        if (ok) {
            float length = 0.0f;
            WorldPosition previous = a.position;
            for (const WorldPosition& w : waypoints) {
                length += std::sqrt(dot(w - previous, w - previous));
                previous = w;
            }
            ratio.v.push_back(length / straight);
        }
        // the same way with Detour's A* over the whole mesh (65535 nodes)
        int n = 0;
        const double sp[3] = {a.position.exactX(), a.position.exactY(), a.position.exactZ()}, ep[3] = {b.position.exactX(), b.position.exactY(), b.position.exactZ()};
        t0 = std::chrono::steady_clock::now();
        const dtStatus st = big.detour()->findPath(a.poly, b.poly, sp, ep, &all.detour(), path.data(), &n, static_cast<int>(path.size()));
        plainMs.v.push_back(static_cast<float>(msSince(t0)));
        plainFound += n > 0 && path[static_cast<size_t>(n) - 1] == b.poly;
        plainOut += dtStatusDetail(st, DT_OUT_OF_NODES) ? 1 : 0;
    }
    std::printf("plans, %d pairs >= %.0f m apart: graph: %d found, %.3f ms avg (max %.3f), %.0f graph nodes avg, plan / straight line %.2f; "
                "Detour A* (65535 nodes): %d found, %d out of nodes, %.2f ms avg (max %.2f)\n",
                plans, size * 0.25f, planned, planMs.avg(), maxOf(planMs), planNodes.avg(), ratio.avg(), plainFound, plainOut, plainMs.avg(), maxOf(plainMs));

    // agents walking long ways (fast ones: the run stays short)
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNavigationComponents(reg);
    reg.finalize();
    World world(reg);
    NavigationSettings settings;
    NavigationSystem system(world, settings, meshes);
    struct Walker {
        EntityId e;
        Vec3 from, to, last;
        float walked = 0.0f;
    };
    std::vector<Walker> walkers;
    for (int i = 0; i < agents * 20 && static_cast<int>(walkers.size()) < agents; ++i) {
        nav::NavPoint a, b;
        if (!ground(a) || !ground(b)) break;
        const Vec3 d = b.position - a.position;
        const float distance = std::sqrt(d.x * d.x + d.z * d.z);
        if (distance < 1000.0f || distance > 2000.0f) continue;
        const EntityId e = world.create();
        Transform* t = world.add<Transform>(e);
        t->position = a.position;
        t->scale = {1, 1, 1};
        NavAgent ag;
        ag.speed = 15.0f;
        ag.acceleration = 30.0f;
        *world.add<NavAgent>(e) = ag;
        NavDestination* dd = world.add<NavDestination>(e);
        dd->target = b.position;
        ++dd->version;
        walkers.push_back({e, a.position, b.position, a.position});
    }
    WorkerPool pool(threads > 1 ? static_cast<unsigned>(threads - 1) : 0u);
    WorkerPool::Scope scope(threads > 1 ? &pool : nullptr);
    Series tick, requests;
    double nodes = 0;
    int ticks = 0, arrived = 0;
    for (; ticks < 6000; ++ticks) {
        system.update(world, 0.05f);
        world.events().endFrame();
        tick.v.push_back(system.stats().msTotal);
        requests.v.push_back(system.stats().msRequests);
        nodes += system.stats().nodes;
        arrived = 0;
        for (Walker& w : walkers) {
            const Vec3 p = world.get<Transform>(w.e)->position;
            w.walked += std::sqrt(dot(p - w.last, p - w.last));
            w.last = p;
            arrived += world.get<NavAgentState>(w.e)->status == static_cast<uint32_t>(NavStatus::Arrived) ? 1 : 0;
        }
        if (arrived == static_cast<int>(walkers.size())) break;
    }
    Series walkedRatio;
    int near = 0;
    for (const Walker& w : walkers) {
        const Vec3 d = w.to - w.from, m = w.last - w.to;
        walkedRatio.v.push_back(w.walked / std::sqrt(d.x * d.x + d.z * d.z));
        near += std::sqrt(m.x * m.x + m.z * m.z) < 2.0f ? 1 : 0;
    }
    std::printf("long ways: %zu agents, 1-2 km each, %d threads: %d arrived in %.0f s, %d within 2 m of their goals; walked / straight %.2f avg; "
                "tick %.3f ms avg (p95 %.3f), requests %.3f ms avg (p95 %.3f), %.0f nodes/tick\n",
                walkers.size(), threads, arrived, ticks * 0.05, near, walkedRatio.avg(), tick.avg(), tick.p95(), requests.avg(), requests.p95(),
                nodes / std::max(ticks, 1));
}

// Many agents to one place: a flow field against a search each.
void runCrowd(std::shared_ptr<nav::NavMeshSet> meshes, int agents, int threads) {
    for (const uint32_t shared : {0u, 8u}) {
        ComponentRegistry reg;
        registerBuiltins(reg);
        registerNavigationComponents(reg);
        reg.finalize();
        World world(reg);
        NavigationSettings settings;
        settings.runtime.sharedTargetAgents = shared;
        NavigationSystem system(world, settings, meshes);
        nav::NavQuery q;
        q.init(meshes->agents[0].mesh.get(), 4096);
        nav::AreaFilter all;
        Rng rng{31};
        nav::NavPoint target;
        q.samplePosition({0.0f, -14.0f, 0.0f}, 30.0f, all, target);
        std::vector<EntityId> crowd;
        for (int i = 0; i < agents; ++i) {
            nav::NavPoint p;
            for (int tries = 0; tries < 50; ++tries) {
                const float angle = rng.next() * 6.2831853f, r = 40.0f + rng.next() * 140.0f;
                if (q.samplePosition({target.position.x + r * std::cos(angle), -14.0f, target.position.z + r * std::sin(angle)}, 10.0f, all, p)) break;
            }
            const EntityId e = world.create();
            Transform* t = world.add<Transform>(e);
            t->position = p.position;
            t->scale = {1, 1, 1};
            *world.add<NavAgent>(e) = NavAgent{};
            crowd.push_back(e);
        }
        WorkerPool pool(threads > 1 ? static_cast<unsigned>(threads - 1) : 0u);
        WorkerPool::Scope scope(threads > 1 ? &pool : nullptr);
        system.update(world, 0.05f);  // on the mesh
        for (EntityId e : crowd) {
            NavDestination* d = world.add<NavDestination>(e);
            d->target = target.position;
            ++d->version;
        }
        int ticks = 0;
        double requestMs = 0, nodes = 0;
        uint32_t fromFields = 0, completed = 0;
        for (; ticks < 2000; ++ticks) {
            system.update(world, 0.05f);
            world.events().endFrame();
            requestMs += system.stats().msRequests;
            nodes += system.stats().nodes;
            fromFields += system.stats().fromFields;
            completed += system.stats().completed;
            if (system.stats().queued == 0 && system.stats().searching == 0) break;
        }
        std::printf("crowd: %d agents 40-180 m from one place, %s: every path within %d ticks, %u paths (%u from the flow field), %.0f nodes, "
                    "requests %.2f ms in all\n",
                    agents, shared ? "flow fields" : "a search each", ticks + 1, completed, fromFields, nodes, requestMs);
    }
}

// A streaming client: the bake written in files per map cell, a camera driving across the map, the tiles of the
// 3 x 3 cells around it in the client's mesh (what NavigationClient does with the Full ring).
void runStream(nav::NavMeshBake bake, float size) {
    bake.mapCellSize = 256.0f;
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "me_navigation_bench_stream";
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    std::string error;
    auto t0 = std::chrono::steady_clock::now();
    if (!nav::writeNavMeshFolder(folder, bake, &error)) {
        std::printf("stream: %s\n", error.c_str());
        return;
    }
    uintmax_t fileBytes = 0;
    int files = 0;
    for (const auto& e : std::filesystem::recursive_directory_iterator(folder, ec))
        if (e.path().extension() == ".navtiles") {
            fileBytes += e.file_size();
            ++files;
        }
    std::printf("stream: written in %.1f s, %d cell files, %.0f kB per cell (tiles only)\n", msSince(t0) / 1000.0, files,
                static_cast<double>(fileBytes) / std::max(files, 1) / 1024.0);
    nav::NavMeshStreamer streamer;
    if (!streamer.open(folder, NavigationSettings{}.agentTypes, &error)) {
        std::printf("stream: %s\n", error.c_str());
        return;
    }
    Series frame;
    std::vector<nav::NavMeshStreamer::Cell> wanted;
    int frames = 0, waiting = 0, mostPending = 0;
    uint32_t mostTiles = 0;
    // 20 m/s (a fast vehicle) for 3 km, 60 frames per second
    for (float x = -1500.0f; x < 1500.0f; x += 20.0f / 60.0f, ++frames) {
        const auto cx = static_cast<int32_t>(std::floor(x / 256.0f)), cz = static_cast<int32_t>(std::floor(0.3f * x / 256.0f));
        wanted.clear();
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) wanted.emplace_back(cx + dx, cz + dz);
        const auto tf = std::chrono::steady_clock::now();
        streamer.update(wanted);
        frame.v.push_back(static_cast<float>(msSince(tf)));
        const nav::NavMeshStreamer::Stats st = streamer.stats();
        waiting += st.pending ? 1 : 0;
        mostPending = std::max(mostPending, static_cast<int>(st.pending));
        mostTiles = std::max(mostTiles, st.tiles);
        std::this_thread::sleep_for(std::chrono::microseconds(500));  // (a frame's other work: the thread reads meanwhile)
    }
    std::printf("stream: %d frames across %.0f m, 3 x 3 cells around the camera: update %.3f ms avg (p95 %.3f, max %.3f), "
                "frames with cells still being read %d, at most %d pending, at most %u tiles in the mesh (%.1f MB at the end; the whole map %.1f MB)\n",
                frames, size * 0.75f, frame.avg(), frame.p95(), maxOf(frame), waiting, mostPending, mostTiles,
                static_cast<double>(streamer.stats().bytes) / (1024.0 * 1024.0),
                static_cast<double>(std::accumulate(bake.agents[0].tiles.begin(), bake.agents[0].tiles.end(), size_t{0},
                                                    [](size_t s, const nav::TileData& t) { return s + t.mesh.size(); })) /
                    (1024.0 * 1024.0));
    std::filesystem::remove_all(folder, ec);
}

}  // namespace

int main(int argc, char** argv) {
    std::string scene = "open1k";
    std::vector<int> agentCounts{100, 1000, 2000, 5000}, threadCounts{1, 8, 16};
    int ticks = 600, warmup = 100, quality = 2;
    bool determinism = false;
    int obstacles = 0, longWays = 0, crowd = 0, bakeThreads = 0;
    bool streamCells = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--scene") && i + 1 < argc) scene = argv[++i];
        else if (!std::strcmp(argv[i], "--agents") && i + 1 < argc) agentCounts = parseList(argv[++i]);
        else if (!std::strcmp(argv[i], "--threads") && i + 1 < argc) threadCounts = parseList(argv[++i]);
        else if (!std::strcmp(argv[i], "--ticks") && i + 1 < argc) ticks = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--warmup") && i + 1 < argc) warmup = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--quality") && i + 1 < argc) quality = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--determinism")) determinism = true;
        else if (!std::strcmp(argv[i], "--obstacles") && i + 1 < argc) obstacles = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--long") && i + 1 < argc) longWays = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--crowd") && i + 1 < argc) crowd = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--bake-threads") && i + 1 < argc) bakeThreads = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--stream")) streamCells = true;
    }
    // openNk: N x N km, 600 blocks per km² (open1k, open4k in the measurements)
    const int km = scene.rfind("open", 0) == 0 ? std::max(1, std::atoi(scene.c_str() + 4)) : 1;
    const float size = 1000.0f * static_cast<float>(km);
    const auto blocks = static_cast<uint32_t>(600 * km * km);
    std::printf("scene %s: %.0f x %.0f m, %u blocks\n", scene.c_str(), size, size, blocks);
    const auto t0 = std::chrono::steady_clock::now();
    nav::BakeInput in = navtest::openWorld(size, blocks, 7);
    nav::NavMeshBake bake;
    nav::BakeProgress progress;
    nav::BakeOptions bakeOptions;
    bakeOptions.threads = static_cast<uint32_t>(std::max(0, bakeThreads));
    nav::bakeNavMesh(in, nullptr, bake, &progress, bakeOptions);
    const double bakeSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    auto meshes = nav::createNavMeshSet(bake);
    if (!meshes || meshes->agents.empty()) {
        std::printf("bake failed\n");
        return 1;
    }
    std::printf("bake: %u tiles in %.1f s, %llu polygons, navmesh %.1f MB\n", progress.tilesTotal.load(), bakeSeconds,
                static_cast<unsigned long long>(meshes->agents[0].polygons), static_cast<double>(meshes->bytes()) / (1024.0 * 1024.0));
    if (streamCells) {
        runStream(bake, size);
        return 0;
    }
    if (longWays > 0 || crowd > 0) {
        if (longWays > 0) runLong(bake, in.settings, meshes, size, longWays, threadCounts.back());
        if (crowd > 0) runCrowd(meshes, crowd, threadCounts.back());
        return 0;
    }
    if (obstacles > 0) {
        // carving obstacles: the instance's copy of the mesh and the cost of rebuilding a tile
        for (int n : agentCounts) {
            const Result r = run(meshes, size, n, threadCounts.back(), warmup, ticks, quality, 1234, nullptr, obstacles);
            std::printf("carving: %d obstacles moving every 2 s, %d agents, %d threads: private copy %.1f ms, %.1f MB; %.2f tile rebuilds/tick, "
                        "%.3f ms per rebuilt tile, carve phase %.3f ms/tick avg, tick %.3f ms avg (p95 %.3f)\n",
                        obstacles, n, threadCounts.back(), r.firstCarveMs, static_cast<double>(r.privateBytes) / (1024.0 * 1024.0),
                        static_cast<double>(r.tilesRebuilt) / ticks, r.tilesRebuilt ? r.rebuildTickMs / static_cast<double>(r.tilesRebuilt) : 0.0,
                        r.carveMs / ticks, r.total.avg(), r.total.p95());
        }
        return 0;
    }
    if (determinism) {
        std::vector<Vec3> a, b;
        run(meshes, size, agentCounts.front(), 1, 0, ticks, quality, 99, &a);
        run(meshes, size, agentCounts.front(), threadCounts.back(), 0, ticks, quality, 99, &b);
        const bool same = a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(Vec3)) == 0;
        std::printf("determinism: %d agents, %d ticks, 1 vs %d threads: %s\n", agentCounts.front(), ticks, threadCounts.back(), same ? "identical" : "DIFFERENT");
        return same ? 0 : 1;
    }
    std::printf("\n| agents | threads | tick avg (ms) | p95 | requests | steer | avoid | move | correct | gather+scatter | A* nodes/tick | paths/tick | moving | path pool (MB) |\n");
    std::printf("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n");
    for (int n : agentCounts)
        for (int threads : threadCounts) {
            const Result r = run(meshes, size, n, threads, warmup, ticks, quality, 1234);
            std::printf("| %d | %d | %.3f | %.3f | %.3f | %.3f | %.3f | %.3f | %.3f | %.3f | %.0f | %.1f | %u | %.1f |\n", n, threads, r.total.avg(), r.total.p95(),
                        r.requests.avg(), r.steer.avg(), r.avoid.avg(), r.move.avg(), r.correct.avg(), r.gather.avg() + r.scatter.avg(),
                        r.nodes / ticks, r.completed / ticks, r.moving, static_cast<double>(r.pathBytes) / (1024.0 * 1024.0));
            std::fflush(stdout);
        }
    return 0;
}
