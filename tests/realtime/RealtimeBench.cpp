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
#include "me/actions/Actions.h"
#include "me/netcode/NetGroups.h"
#include <cmath>
#include <nlohmann/json.hpp>
#include <random>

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

// Stage 1: the input stream and the clock. `clients` players, each recording an input event every third frame
// (20 a second at 60 fps); the server reads them every tick. Bytes per second each way per client, and what the
// stream adds to a server tick (compared with the same session without it).
void inputStream(int clients, bool on) {
    ArenaModule game;
    uint64_t received = 0;
    int frame = 0;
    game.serverTick = [&](MapInstance& s, float) {
        for (ClientId c : s.clients()) received += s.newInputs(c).size();
    };
    game.clientTick = [&](ClientHost& c, int index, float) {
        if (!on) return;
        if (index == 0) ++frame;
        if (frame % 3 == 0) {
            const uint32_t v = 1;
            c.recordInput(1, &v, 4);
        }
    };
    Scenario sc(game, {.clients = clients, .tickRate = 60, .network = {.latencyMs = 40, .jitterMs = 5}, .loadPackages = false});
    if (!sc.start()) return;
    sc.run(1.0);
    if (on)
        for (int i = 0; i < clients; ++i) sc.client(i).enableRealtime();
    sc.run(2.0);
    const auto before = sc.session().network().stats();
    double tickMs = 0.0;
    const int ticks = 60 * 5;
    for (int i = 0; i < ticks; ++i) {
        sc.step();
        tickMs += sc.instance().stats().tickMs;
    }
    const auto after = sc.session().network().stats();
    const double seconds = 5.0;
    std::printf("| input stream %s | %d | %.3f | %.0f | %.0f | %llu |\n", on ? "on" : "off", clients, tickMs / ticks,
                static_cast<double>(after.bytesToServer - before.bytesToServer) / seconds / clients,
                static_cast<double>(after.bytesToClients - before.bytesToClients) / seconds / clients, static_cast<unsigned long long>(received));
}

// Stage 2: predicted steps. Every player's entity has a predicted component that a step changes (as game code
// would): the cost of choosing, running and confirming 60 steps a second per player on the server.
struct BenchCounter {
    int32_t value = 0;
    float x = 0.0f;
};
void predictedSteps(int clients) {
    ArenaModule game;
    game.registerExtra = [](ComponentRegistry& r, RpcRegistry&) {
        r.add<BenchCounter>("Bench.Counter", {ME_FIELD(BenchCounter, value, Int, Unreliable), ME_FIELD(BenchCounter, x, Float, Unreliable)});
        r.setPredicted("Bench.Counter");
    };
    game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) { s.world().add<BenchCounter>(e); };
    std::vector<PredictionStep> steps;
    uint64_t serverSteps = 0;
    double stepMs = 0.0;
    game.serverTick = [&](MapInstance& s, float) {
        const auto t0 = std::chrono::steady_clock::now();
        s.predictionSteps(steps);
        for (const PredictionStep& step : steps) {
            if (auto* c = s.world().get<BenchCounter>(step.entity)) c->x += 0.01f;
            s.predictionStepDone(step);
        }
        serverSteps += steps.size();
        stepMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    };
    std::vector<PredictionStep> clientSteps;
    game.clientTick = [&](ClientHost& c, int, float) {
        c.predictionSteps(clientSteps);
        for (const PredictionStep& step : clientSteps) {
            if (auto* b = c.world().get<BenchCounter>(step.entity)) b->x += 0.01f;
            c.predictionStepDone(step);
        }
    };
    Scenario sc(game, {.clients = clients, .tickRate = 60, .network = {.latencyMs = 40, .jitterMs = 5}, .loadPackages = false});
    if (!sc.start()) return;
    sc.run(3.0);
    serverSteps = 0;
    stepMs = 0.0;
    double tickMs = 0.0;
    const int ticks = 60 * 5;
    for (int i = 0; i < ticks; ++i) {
        sc.step();
        tickMs += sc.instance().stats().tickMs;
    }
    uint64_t corrections = 0;
    for (int i = 0; i < clients; ++i) corrections += sc.client(i).predictionStats().stepCorrections;
    std::printf("| predicted steps | %d | %.3f | %.4f | %.0f | %llu |\n", clients, tickMs / ticks, stepMs / ticks, static_cast<double>(serverSteps) / 5.0,
                static_cast<unsigned long long>(corrections));
}

// Stage 3: actions. `entities` entities with a running action on a client: IsInWindow for every entity at the time
// it is shown (what a frame of game code would ask), and the evaluation of events and ranges.
void actionsEval(int entities) {
    using namespace me::actions;
    ActionLibrary::instance().setTags({"window_a", "cancel"});
    ActionDef def;
    std::string error;
    parseActionJson(nlohmann::json::parse(R"({ "length": 0.8, "tracks": [ {"tag": "window_a", "ranges": [[0.2, 0.3], [0.5, 0.55]]},
        {"tag": "cancel", "ranges": [[0.6, 0.8]]} ], "events": [ {"time": 0.25, "name": "hit", "server": true}, {"time": 0.1, "name": "fx"} ] })"),
                    def, &error);
    ActionLibrary::instance().add(0x7777, def);
    ActionTimeline timeline;
    std::mt19937 rng(3);
    for (int i = 0; i < entities; ++i) {
        ActionState s;
        s.action = 0x7777;
        s.start = static_cast<NetTime>(rng() % 800'000);
        s.end = s.start + def.length;
        s.sequence = 1;
        timeline.record(static_cast<EntityId>(i + 1), s);
    }
    const int frames = 600;
    int inside = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (int f = 0; f < frames; ++f) {
        const NetTime now = 400'000 + f * 16'666;
        for (int i = 0; i < entities; ++i) inside += isInWindow(timeline, static_cast<EntityId>(i + 1), 0, now) ? 1 : 0;
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / frames;
    std::printf("| actions: IsInWindow | %d | %.4f ms / frame (%.1f ns each) | %d in a window |\n", entities, ms, ms * 1e6 / entities, inside / frames);
}

// Stage 4: groups and history. `inGroups` entities with NetFidelity in pairs and triples (fights), plus `outside`
// entities without it; everything moves. The cost of building the groups and recording the history per tick, and
// the tick and bandwidth at a tick rate (the two variants of section 5: the whole instance at 20 or 60 Hz).
void groupsAndHistory(int inGroups, int outside, uint32_t tickRate) {
    ArenaModule game;
    std::vector<EntityId> movers;
    float phase = 0.0f;
    game.serverStart = [&](MapInstance& s) {
        World& w = s.world();
        for (int i = 0; i < inGroups + outside; ++i) {
            const EntityId e = w.create();
            // fighters: clusters of 3 within 2 m, clusters 30 m apart; the rest spread out
            const bool fighter = i < inGroups;
            const int cluster = i / 3;
            w.add<Transform>(e)->position = fighter ? Vec3{static_cast<float>(cluster % 20) * 30.0f + static_cast<float>(i % 3), 0.0f,
                                                           static_cast<float>(cluster / 20) * 30.0f}
                                                    : Vec3{static_cast<float>(i % 50) * 13.0f + 5.0f, 0.0f, 700.0f + static_cast<float>(i / 50) * 13.0f};
            if (fighter) w.add<NetFidelity>(e)->reach = 1.5f;
            movers.push_back(e);
        }
    };
    game.serverTick = [&](MapInstance& s, float dt) {
        phase += dt;
        World& w = s.world();
        for (size_t i = 0; i < movers.size(); ++i)
            if (Transform* t = w.get<Transform>(movers[i])) t->position.y = 0.2f * std::sin(phase * 3.0f + static_cast<float>(i));
    };
    Scenario sc(game, {.clients = 4, .tickRate = tickRate, .frameDt = 1.0 / tickRate, .network = {.latencyMs = 40}, .interestRadius = 2000.0f});
    if (!sc.start()) return;
    sc.run(2.0);
    const uint64_t bytesBefore = sc.session().network().stats().bytesToClients;
    double tickMs = 0.0, groupsMs = 0.0, historyMs = 0.0;
    const int ticks = static_cast<int>(tickRate) * 5;
    for (int i = 0; i < ticks; ++i) {
        sc.step();
        const auto& st = sc.instance().stats();
        tickMs += st.tickMs;
        groupsMs += st.groupsMs;
        historyMs += st.historyMs;
    }
    const auto& st = sc.instance().stats();
    const double bytes = static_cast<double>(sc.session().network().stats().bytesToClients - bytesBefore);
    std::printf("| %d in groups + %d outside | %u Hz | %u groups, %u members, %u recorded | %.3f | %.4f | %.4f | %.0f |\n", inGroups, outside, tickRate, st.groups,
                st.groupMembers, st.historyEntities, tickMs / ticks, groupsMs / ticks, historyMs / ticks, bytes / 5.0 / 4.0);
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
    if (section == "all" || section == "inputs") {
        std::printf("\n| section | clients | ms / server tick | B/s up per client | B/s down per client | events read |\n|---|---|---|---|---|---|\n");
        inputStream(16, false);
        inputStream(16, true);
        inputStream(64, false);
        inputStream(64, true);
    }
    if (section == "all" || section == "prediction") {
        std::printf("\n| section | clients | ms / server tick | ms of steps / tick | steps / s | corrections |\n|---|---|---|---|---|---|\n");
        predictedSteps(16);
        predictedSteps(64);
    }
    if (section == "all" || section == "actions") {
        std::printf("\n| section | entities | cost | |\n|---|---|---|---|\n");
        actionsEval(1000);
        actionsEval(10000);
    }
    if (section == "all" || section == "groups") {
        std::printf("\n| entities | tick rate | groups | ms / server tick | ms groups | ms history | B/s per client |\n|---|---|---|---|---|---|---|\n");
        groupsAndHistory(0, 500, 60);
        groupsAndHistory(500, 0, 60);
        groupsAndHistory(500, 500, 20);
        groupsAndHistory(500, 500, 60);
    }
    return 0;
}
