// Scenario tests of fast networked interactions (docs/design/realtime-interactions.md). Run: realtime_tests
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "Scenario.h"
#include "me/core/Hash.h"

using namespace me;
using namespace me::scenario;

namespace {

// ---------------------------------------------------------------- stage 0: the scenario environment

// Every client gets its own network: a message the server sends to everyone arrives after each client's own
// one-way latency; duplication delivers unreliable packets twice.
void testPerClientNetwork() {
    std::printf("per-client network conditions\n");
    ArenaModule game;
    const RpcId ping = fnv1a32("Scenario.Ping");
    game.registerExtra = [&](ComponentRegistry&, RpcRegistry& rpcs) { rpcs.add("Scenario.Ping", RpcDirection::ToClient); };
    double sentAt = -1.0;
    uint32_t sent = 0;
    Scenario* scp = nullptr;
    game.serverTick = [&](MapInstance& s, float) {
        if (sentAt < 0.0 && scp->time() > 1.0) {
            sentAt = scp->time();
            const uint8_t payload[1] = {1};
            s.broadcastRpc(ping, payload, /*reliable*/ true);
        }
        if (scp->time() > 1.5 && scp->time() < 2.5) {  // unreliable, for duplication
            const uint8_t payload[1] = {2};
            s.broadcastRpc(ping, payload, /*reliable*/ false);
            ++sent;
        }
    };
    struct Seen {
        double reliableAt = -1.0;
        uint32_t unreliable = 0;
    };
    std::vector<Seen> seen(3);
    struct Listener final : IClientListener {
        Seen* seen;
        Scenario* sc;
        void onRpc(RpcId, std::span<const uint8_t> payload) override {
            if (payload.size() == 1 && payload[0] == 1 && seen->reliableAt < 0.0) seen->reliableAt = sc->time();
            if (payload.size() == 1 && payload[0] == 2) ++seen->unreliable;
        }
    };
    Scenario sc(game, {.clients = 3, .tickRate = 60, .loadPackages = false});
    scp = &sc;
    sc.setNet(0, {.latencyMs = 10});
    sc.setNet(1, {.latencyMs = 75});
    sc.setNet(2, {.latencyMs = 40, .duplicatePercent = 100});
    SC_CHECK(sc.start());
    for (int i = 0; i < 3; ++i) {
        auto l = std::make_unique<Listener>();
        l->seen = &seen[static_cast<size_t>(i)];
        l->sc = &sc;
        sc.client(i).setListener(std::move(l));
    }
    sc.run(3.0);
    SC_CHECK(sentAt > 0.0);
    const double a0 = (seen[0].reliableAt - sentAt) * 1000.0, a1 = (seen[1].reliableAt - sentAt) * 1000.0;
    std::printf("  arrival: client 0 %.1f ms, client 1 %.1f ms; unreliable x2 duplicated: %u of %u\n", a0, a1, seen[2].unreliable, sent);
    // a frame of 16.7 ms on top of the latency (the client reads its network once a frame)
    SC_CHECK(a0 >= 10.0 - 0.5 && a0 < 10.0 + 17.5);
    SC_CHECK(a1 >= 75.0 - 0.5 && a1 < 75.0 + 17.5);
    SC_CHECK(seen[2].unreliable == 2 * sent);
}

}  // namespace

int main() {
    testPerClientNetwork();
    return report("realtime_tests");
}
