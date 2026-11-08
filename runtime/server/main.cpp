// Dedicated game server (headless). Runs from a game build made by the editor:
//
//   <Game>Server.exe [--port 7777] [--bind 127.0.0.1] [--scene Assets/Scenes/X.scene]
//
// Loads game.json, the startup scene and the C# server code, then simulates at a fixed tick
// rate and replicates to clients over UDP (ENet). Ctrl+C stops it.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/net/EnetTransport.h"
#include "me/replication/ServerHost.h"
#include "me/runtime/GameRuntime.h"
#include "me/scripting/ManagedModule.h"

using namespace me;

namespace {
std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }
}  // namespace

int main(int argc, char** argv) {
    GameRuntime game;
    std::string error;
    if (!game.load(executableDirectory(), &error)) {
        logError("cannot start: {}", error);
        return 1;
    }
    GameConfig config = game.config();
    EnetServerSettings net;
    net.port = config.port;
    std::string sceneOverride;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) net.port = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--bind") == 0 && i + 1 < argc) net.bindAddress = argv[++i];
        else if (std::strcmp(argv[i], "--scene") == 0 && i + 1 < argc) sceneOverride = argv[++i];
        else if (std::strcmp(argv[i], "--verbose") == 0) setLogLevel(LogLevel::Debug);
        else {
            std::printf("usage: %s [--port N] [--bind ADDRESS] [--scene Assets/Scenes/X.scene] [--verbose]\n", argv[0]);
            return 2;
        }
    }

    auto transport = listenEnet(net, &error);
    if (!transport) {
        logError("{}", error);
        return 1;
    }

    ServerSettings settings;
    settings.tickRate = config.tickRate;
    settings.interestRadius = config.interestRadius;
    ServerHost server(*transport, game.components(), game.rpcs(), settings);

    if (!sceneOverride.empty()) config.startupScene = sceneOverride;
    std::string sceneText;
    if (!config.startupScene.empty()) {
        nlohmann::json scene;
        if (scene::readJson(game.directory() / "Content" / config.startupScene, scene, &error)) {
            std::vector<EntityId> created;
            std::vector<std::string> warnings;
            scene::loadWorld(server.world(), scene, &created, &warnings, true);
            for (const auto& w : warnings) logWarn("scene: {}", w);
            logInfo("scene {}: {} entities", config.startupScene, created.size());
        } else {
            logWarn("{}", error);
        }
    }
    server.setListener(game.module().createServerListener(server));
    server.start();
    logInfo("{} server listening on UDP port {} ({} Hz). Ctrl+C stops it.", config.name, net.port, settings.tickRate);

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    const auto step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::duration<double>(1.0 / settings.tickRate));
    auto next = std::chrono::steady_clock::now();
    auto lastReport = next;
    size_t lastPlayers = 0;
    while (!g_stop) {
        server.tick();
        auto now = std::chrono::steady_clock::now();
        size_t players = server.clients().size();
        if (players != lastPlayers || now - lastReport > std::chrono::seconds(30)) {
            logInfo("tick {}: {} player(s), {} entities", server.currentTick(), players, server.world().entityCount());
            lastPlayers = players;
            lastReport = now;
        }
        next += step;
        if (next < now - step * 10) next = now;  // fell far behind (debugger, sleep): do not spin
        std::this_thread::sleep_until(next);
    }
    logInfo("server stopped");
    return 0;
}
