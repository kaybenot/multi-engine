// Benchmark of package me.navigation (docs/design/navigation-benchmark.md): a generated open world,
// N agents walking to random destinations, the navigation system's time per tick and its phases.
//
//   navigation_bench.exe --scene open1k --agents 100,1000,2000,5000 --threads 1,8 --ticks 600
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "TestScenes.h"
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
    double nodes = 0, completed = 0;
    size_t pathBytes = 0;
    uint32_t moving = 0;
};

Result run(std::shared_ptr<nav::NavMeshSet> meshes, float size, int agents, int threads, int warmup, int ticks, int quality, uint32_t seed,
           std::vector<Vec3>* finalPositions = nullptr) {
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
        system.update(world, dt);
        world.events().endFrame();
        if (tick < warmup) continue;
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

}  // namespace

int main(int argc, char** argv) {
    std::string scene = "open1k";
    std::vector<int> agentCounts{100, 1000, 2000, 5000}, threadCounts{1, 8, 16};
    int ticks = 600, warmup = 100, quality = 2;
    bool determinism = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--scene") && i + 1 < argc) scene = argv[++i];
        else if (!std::strcmp(argv[i], "--agents") && i + 1 < argc) agentCounts = parseList(argv[++i]);
        else if (!std::strcmp(argv[i], "--threads") && i + 1 < argc) threadCounts = parseList(argv[++i]);
        else if (!std::strcmp(argv[i], "--ticks") && i + 1 < argc) ticks = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--warmup") && i + 1 < argc) warmup = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--quality") && i + 1 < argc) quality = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--determinism")) determinism = true;
    }
    const float size = scene == "open4k" ? 4000.0f : 1000.0f;
    const uint32_t blocks = scene == "open4k" ? 9600u : 600u;
    std::printf("scene %s: %.0f x %.0f m, %u blocks\n", scene.c_str(), size, size, blocks);
    const auto t0 = std::chrono::steady_clock::now();
    nav::BakeInput in = navtest::openWorld(size, blocks, 7);
    nav::NavMeshBake bake;
    nav::BakeProgress progress;
    nav::bakeNavMesh(in, nullptr, bake, &progress);
    const double bakeSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    auto meshes = nav::createNavMeshSet(bake);
    if (!meshes || meshes->agents.empty()) {
        std::printf("bake failed\n");
        return 1;
    }
    std::printf("bake: %u tiles in %.1f s, %llu polygons, navmesh %.1f MB\n", progress.tilesTotal.load(), bakeSeconds,
                static_cast<unsigned long long>(meshes->agents[0].polygons), static_cast<double>(meshes->bytes()) / (1024.0 * 1024.0));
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
