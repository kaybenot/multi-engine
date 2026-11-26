// What fast networked interactions cost (docs/design/realtime-interactions-benchmark.md). Run it in Release:
//   build\Release\bin\realtime_bench.exe [section]
// Sections are added stage by stage; each prints lines for the benchmark document.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "Scenario.h"

using namespace me;
using namespace me::scenario;

namespace {

// The baseline: an instance with `entities` moving entities and `clients` players, at a tick rate. The cost of a
// server tick and the bytes per second each client receives. The stages compare their systems against it.
void baseline(int entities, uint32_t tickRate, int clients) {
    ArenaModule game;
    std::vector<EntityId> movers;
    float phase = 0.0f;
    game.serverStart = [&](MapInstance& s) {
        World& w = s.world();
        for (int i = 0; i < entities; ++i) {
            const EntityId e = w.create();
            w.add<Transform>(e)->position = {static_cast<float>(i % 25) * 2.0f, 0.0f, static_cast<float>(i / 25) * 2.0f};
            movers.push_back(e);
        }
    };
    game.serverTick = [&](MapInstance& s, float dt) {
        phase += dt;
        World& w = s.world();
        for (size_t i = 0; i < movers.size(); ++i)
            if (Transform* t = w.get<Transform>(movers[i])) t->position.y = std::sin(phase + static_cast<float>(i));
    };
    Scenario sc(game, {.clients = clients,
                       .tickRate = tickRate,
                       .frameDt = 1.0 / tickRate,
                       .network = {.latencyMs = 40},
                       .loadPackages = false});
    if (!sc.start()) return;
    sc.run(2.0);  // everyone connected, everything spawned
    const uint64_t bytesBefore = sc.session().network().stats().bytesToClients;
    const int ticks = static_cast<int>(tickRate) * 5;
    double tickMs = 0.0;
    for (int i = 0; i < ticks; ++i) {
        sc.step();  // one frame = one server tick
        tickMs += sc.instance().stats().tickMs;
    }
    const double seconds = static_cast<double>(ticks) / tickRate;
    const double bytes = static_cast<double>(sc.session().network().stats().bytesToClients - bytesBefore);
    std::printf("| baseline | %d | %u Hz | %d | %.3f | %.0f |\n", entities, tickRate, clients, tickMs / ticks, bytes / seconds / clients);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string section = argc > 1 ? argv[1] : "all";
#ifndef NDEBUG
    std::printf("(Debug build: numbers are not representative, use Release)\n");
#endif
    if (section == "all" || section == "baseline") {
        std::printf("| section | entities | tick rate | clients | ms / server tick | B/s per client |\n|---|---|---|---|---|---|\n");
        baseline(500, 20, 4);
        baseline(500, 60, 4);
    }
    return 0;
}
