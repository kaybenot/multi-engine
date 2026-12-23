// The rendezvous and relay service for host co-op over the internet (docs/design/network-security.md, section 6):
//
//   MultiEngineRendezvous [--port 7790] [--bind ADDRESS] [--relay-ports 40000-40999] [--no-relay]
//                         [--max-games 4096] [--max-games-per-address 8] [--max-relays 1024]
//                         [--max-relays-per-game 32] [--relay-kbps 512] [--requests-per-second 10]
//
// A limit of 0 is no limit.
//
// A player who opens a local game to friends (Session.OpenToNetwork) with Project Settings > Network > Local game >
// Rendezvous service set registers here and gets a code; friends join with Session.Connect("code:K7QM2X"). The
// service tells both sides each other's public address so they can punch through their routers, and forwards the
// game's packets for a friend who cannot reach the host directly (the relay: one UDP port per friend, from
// --relay-ports or any free port; open them in the firewall). The game's packets stay encrypted end to end.
//
// Trying it without a game (ConnectionTest.h), e.g. with a friend over the internet: one player runs --test-host and
// gets a code, the other joins with it, and both see which path the connection took and how good it is:
//
//   MultiEngineRendezvous --test-host SERVICE[:PORT] [--port 7777] [--no-port-mapping]
//   MultiEngineRendezvous --test-join SERVICE[:PORT] CODE [--seconds 10] [--relay-only]
//
// It keeps nothing on disk and needs no game files: one service can serve every game of a studio. Ctrl+C stops it.
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "me/core/Log.h"
#include "me/net/Rendezvous.h"

#include "ConnectionTest.h"

using namespace me;

namespace {

std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }

void usage() {
    std::printf(
        "MultiEngineRendezvous [--port 7790] [--bind ADDRESS] [--relay-ports FIRST-LAST] [--no-relay]\n"
        "                      [--max-games N] [--max-games-per-address N] [--max-relays N]\n"
        "                      [--max-relays-per-game N] [--relay-kbps N] [--requests-per-second N]\n"
        "MultiEngineRendezvous --test-host SERVICE[:PORT] [--port N] [--no-port-mapping]\n"
        "MultiEngineRendezvous --test-join SERVICE[:PORT] CODE [--seconds N] [--relay-only]\n"
        "A limit of 0 is no limit.\n");
}

bool number(const char* text, unsigned long max, unsigned long& out) {
    char* end = nullptr;
    out = std::strtoul(text, &end, 10);
    return end && *end == '\0' && out <= max;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && (std::string_view(argv[1]) == "--test-host" || std::string_view(argv[1]) == "--test-join")) {
        const bool host = std::string_view(argv[1]) == "--test-host";
        ConnectionTest test;
        int at = 2;
        if (at < argc) test.service = argv[at++];
        if (!host && at < argc) test.code = argv[at++];
        bool ok = !test.service.empty() && (host || !test.code.empty());
        for (; ok && at < argc; ++at) {
            const std::string_view arg = argv[at];
            unsigned long n = 0;
            if (host && arg == "--no-port-mapping") test.mapPort = false;
            else if (!host && arg == "--relay-only") test.relayOnly = true;
            else if (host && arg == "--port" && at + 1 < argc && number(argv[++at], 65535, n)) test.port = static_cast<uint16_t>(n);
            else if (!host && arg == "--seconds" && at + 1 < argc && number(argv[++at], 86400, n)) test.seconds = static_cast<int>(n);
            else ok = false;
        }
        if (!ok) {
            usage();
            return 2;
        }
        std::signal(SIGINT, onSignal);
        std::signal(SIGTERM, onSignal);
        return host ? runTestHost(test, g_stop) : runTestJoin(test, g_stop);
    }
    rendezvous::ServerOptions options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        const char* value = i + 1 < argc ? argv[i + 1] : nullptr;
        unsigned long n = 0;
        if (arg == "--help" || arg == "-h") {
            usage();
            return 0;
        } else if (arg == "--no-relay") {
            options.relay = false;
            continue;
        } else if (!value) {
            usage();
            return 2;
        }
        ++i;
        if (arg == "--port" && number(value, 65535, n)) {
            options.port = static_cast<uint16_t>(n);
        } else if (arg == "--bind") {
            options.bindAddress = value;
        } else if (arg == "--relay-ports") {
            const std::string text = value;
            const size_t dash = text.find('-');
            unsigned long first = 0, last = 0;
            if (dash == std::string::npos || !number(text.substr(0, dash).c_str(), 65535, first) || !number(text.substr(dash + 1).c_str(), 65535, last) ||
                first == 0 || first > last) {
                std::fprintf(stderr, "--relay-ports: FIRST-LAST, e.g. 40000-40999\n");
                return 2;
            }
            options.relayPortFirst = static_cast<uint16_t>(first);
            options.relayPortLast = static_cast<uint16_t>(last);
        } else if (arg == "--max-games" && number(value, UINT32_MAX, n)) {
            options.maxGames = static_cast<uint32_t>(n);
        } else if (arg == "--max-relays" && number(value, UINT32_MAX, n)) {
            options.maxRelays = static_cast<uint32_t>(n);
        } else if (arg == "--max-games-per-address" && number(value, UINT32_MAX, n)) {
            options.maxGamesPerAddress = static_cast<uint32_t>(n);
        } else if (arg == "--max-relays-per-game" && number(value, UINT32_MAX, n)) {
            options.maxRelaysPerGame = static_cast<uint32_t>(n);
        } else if (arg == "--relay-kbps" && number(value, UINT32_MAX / 1024, n)) {
            options.relayBytesPerSecond = static_cast<uint32_t>(n * 1024);
        } else if (arg == "--requests-per-second" && number(value, 1000000, n)) {
            options.requestsPerSecond = static_cast<float>(n);
            options.requestBurst = static_cast<float>(n) * 2.0f;
        } else {
            usage();
            return 2;
        }
    }

    rendezvous::Server server;
    std::string error;
    if (!server.start(options, &error)) {
        logError("{}", error);
        return 1;
    }
    logInfo("rendezvous service on UDP port {}{}", server.port(),
            !options.relay              ? ", no relay"
            : options.relayPortFirst    ? ", relay on ports " + std::to_string(options.relayPortFirst) + "-" + std::to_string(options.relayPortLast)
                                        : std::string(", relay on free ports"));
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    while (!g_stop) {
        server.wait(100);
        server.update();
    }
    const rendezvous::ServerStats stats = server.stats();
    logInfo("stopped: {} games, {} relays, {} packets relayed", stats.games, stats.relays, stats.relayedPackets);
    return 0;
}
