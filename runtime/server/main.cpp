// Dedicated game server (headless). Runs from a game build made by the editor:
//
//   <Game>Server.exe [--port 7777] [--bind 127.0.0.1] [--map Dungeon | --scene Assets/Scenes/X.scene]
//                    [--profile [seconds]] [--db "<connection string>"] [--db-provider postgres]
//
// --db / --db-provider choose the database (package me.database) instead of Project Settings →
// Database → build. The environment variables ME_DB_CONNECTION / ME_DB_PROVIDER do the same,
// and ${NAME} in a connection string is replaced by the environment variable NAME (passwords).
//
// --profile records what every tick does (package me.profiler) and writes Profiles/server-*.meprof
// after the given number of seconds, or when the server stops. Open it in the editor
// (Window > Analysis > Profiler).
//
// --map: the map players start in (default: Project Settings > Maps); --scene: run one scene as a map.
//
// Loads game.json, the maps and the C# server code, then simulates at a fixed tick
// rate and replicates to clients over UDP (ENet). Ctrl+C stops it.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/net/EnetTransport.h"
#include "me/replication/ServerHost.h"
#include "me/runtime/GameRuntime.h"
#include "me/netcode/NetComponents.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/netcode/NetworkSettings.h"
#include "me/scripting/ManagedModule.h"

using namespace me;

namespace {
std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }
}  // namespace

int main(int argc, char** argv) {
    GameRuntime game;
    std::string error;
    if (!game.load(executableDirectory(), kContextServer, &error, GameRuntime::managedArgs(argc, argv))) {
        logError("cannot start: {}", error);
        return 1;
    }
    GameConfig config = game.config();
    EnetServerSettings net;
    net.port = config.settings.get<NetworkSettings>().port;
    std::string sceneOverride, mapOverride;
    double profileSeconds = -1;  // < 0: no recording; 0: until the server stops
    for (int i = 1; i < argc; ++i) {
        if (int n = GameRuntime::managedArgCount(argc, argv, i)) {
            i += n - 1;  // read by C# (GameRuntime::managedArgs)
            continue;
        }
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) net.port = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--bind") == 0 && i + 1 < argc) net.bindAddress = argv[++i];
        else if (std::strcmp(argv[i], "--scene") == 0 && i + 1 < argc) sceneOverride = argv[++i];
        else if (std::strcmp(argv[i], "--map") == 0 && i + 1 < argc) mapOverride = argv[++i];
        else if (std::strcmp(argv[i], "--verbose") == 0) setLogLevel(LogLevel::Debug);
        else if (std::strcmp(argv[i], "--profile") == 0) {
            profileSeconds = 0;
            if (i + 1 < argc && argv[i + 1][0] != '-') profileSeconds = std::atof(argv[++i]);
        } else {
            std::printf("usage: %s [--port N] [--bind ADDRESS] [--map NAME | --scene Assets/Scenes/X.scene] [--profile [seconds]] [--verbose]\n"
                        "          [--db \"<connection string>\"] [--db-provider sqlite|postgres|mysql] [--user-data FOLDER]\n", argv[0]);
            return 2;
        }
    }

    auto transport = listenEnet(net, &error);
    if (!transport) {
        logError("{}", error);
        return 1;
    }

    ServerSettings settings = serverSettings(config.settings);
    ServerHost server(*transport, game.components(), game.rpcs(), settings);
    notifyServerCreated(&game.packages(), server);

    // The maps (Project Settings > Maps); --scene runs one scene as a map of its own, --map picks the default.
    MapRegistry& maps = game.maps();
    if (!sceneOverride.empty()) {
        const std::string name = std::filesystem::path(sceneOverride).stem().string();
        maps.add(MapDefinition::fromScene(name, sceneOverride));
        maps.setDefault(name);
    }
    if (!mapOverride.empty() && !maps.setDefault(mapOverride)) {
        logError("--map: no map {} in this build", mapOverride);
        return 2;
    }
    if (maps.empty()) logWarn("the game has no maps (Project Settings > Maps): players join an empty world");
    else server.setMaps(&maps);
    const std::filesystem::path content = game.directory() / "Content";
    // Every map instance: the packages attach to it, its map's scenes become its initial state (their
    // ClientOnly entities and decoration are the clients' part), then the game code starts.
    server.setInstanceCallbacks(
        [&](MapInstance& instance) {
            notifyInstanceCreated(&game.packages(), instance);
            if (const MapDefinition* map = maps.find(instance.map())) {
                std::vector<std::string> warnings;
                size_t entities = 0;
                for (const nlohmann::json& scene : loadMapScenes(*map, content, &warnings)) {
                    std::vector<EntityId> created;
                    scene::loadWorld(instance.world(), serverPart(scene, game.components()), &created, &warnings, true);
                    entities += created.size();
                }
                for (const auto& w : warnings) logWarn("{}: {}", instance.name(), w);
                logInfo("{}: started ({} entities)", instance.name(), entities);
            }
            instance.setListener(game.module().createServerListener(instance));
            instance.start();
        },
        [&](MapInstance& instance) { notifyInstanceDestroyed(&game.packages(), instance); });
    // Game code of the whole process (C# GlobalSystem: chat, parties, matchmaking) starts first.
    server.setProcessListener(game.module().createProcessListener(server));
    server.start();
    // The default map runs from the start when everybody shares it (one world, or the first channel).
    const MapDefinition* start = maps.defaultMap();
    if (!start) server.createInstance("Main");
    else if (start->policy == InstancingPolicy::Shared || start->policy == InstancingPolicy::Channels) server.createInstance(start->name);
    logInfo("{} server listening on UDP port {} ({} Hz). Ctrl+C stops it.", config.productName(), net.port, settings.tickRate);

    // Profiling (package me.profiler): ticks are the frames; up to 10 minutes at 20 Hz are kept.
    const auto profileStart = std::chrono::steady_clock::now();
    auto saveProfile = [&] {
        profiling::Controller* control = profiling::controller();
        if (!control || !control->recording()) return;
        std::time_t t = std::time(nullptr);
        char stamp[32];
        std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&t));
        std::filesystem::path file = game.directory() / "Profiles" / (std::string("server-") + stamp + ".meprof");
        std::string err;
        if (control->stop(file, &err)) logInfo("profile written: {}", file.string());
        else logError("profile: {}", err);
    };
    if (profileSeconds >= 0) {
        if (profiling::Controller* control = profiling::controller()) {
            control->start("Server", 12000);
            logInfo("profiling {}", profileSeconds > 0 ? std::format("for {} s", profileSeconds) : std::string("until the server stops"));
        } else {
            logWarn("--profile: the profiler module is not enabled in this project (Package Manager)");
        }
    }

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
            size_t entities = 0;
            for (const auto& instance : server.instances()) entities += instance->world().entityCount();
            logInfo("tick {}: {} player(s), {} instance(s), {} entities", server.currentTick(), players, server.instances().size(), entities);
            lastPlayers = players;
            lastReport = now;
        }
        if (profileSeconds > 0 && std::chrono::duration<double>(now - profileStart).count() >= profileSeconds) {
            saveProfile();
            profileSeconds = -1;
        }
        next += step;
        if (next < now - step * 10) next = now;  // fell far behind (debugger, sleep): do not spin
        std::this_thread::sleep_until(next);
    }
    saveProfile();
    server.closeAllInstances();
    notifyServerDestroyed(&game.packages(), server);
    logInfo("server stopped");
    return 0;
}
