// Dedicated game server (headless). Runs from a game build made by the editor:
//
//   <Game>Server.exe [--port 7777] [--bind 127.0.0.1] [--websocket-port 7778] [--map Dungeon | --scene Assets/Scenes/X.scene]
//                    [--profile [seconds]] [--benchmark SECONDS FILE.csv] [--db "<connection string>"] [--db-provider postgres]
//                    [--auth-providers steam,ticket] [--allow-dev] [--allow-guest]
//
// --auth-providers: who may play (package me.auth) instead of Project Settings → Auth → build
// (also the environment variable ME_AUTH_PROVIDERS). The dev and guest providers let anyone claim
// any account: a build refuses them unless --allow-dev / --allow-guest (LAN parties, tests).
//
// --db / --db-provider choose the database (package me.database) instead of Project Settings →
// Database → build. The environment variables ME_DB_CONNECTION / ME_DB_PROVIDER do the same,
// and ${NAME} in a connection string is replaced by the environment variable NAME (passwords).
//
// --profile records what every tick does (package me.profiler) and writes Profiles/server-*.meprof
// after the given number of seconds, or when the server stops. Open it in the editor
// (Window > Analysis > Profiler).
//
// --remote-profiler [port] lets the editor's Profiler (Remote) record the server and read its statistics (also on
// with Project Settings > Player > Remote profiler): this computer only unless --remote-profiler-bind ADDRESS, with a
// token printed at start and written to Saved/remote-profiler.token.
//
// --benchmark keeps the performance statistics of every tick (tick time, tick rate, entities, players,
// memory) for SECONDS, writes them to FILE.csv (and each statistic's average and percentiles to
// FILE.summary.csv) and stops the server.
//
// --websocket-port N: browsers (Web builds) connect over WebSocket on this TCP port (package me.net.websocket; also on
// with Project Settings > Network > WebSocket; 0: off). They are in the same game as the players over UDP.
//
// --map: the map players start in (default: Project Settings > Maps); --scene: run one scene as a map.
//
// --admin-port N opens the admin channel (ServerAdmin.h): HTTP on that port, for the editor's
// Instances window and its MCP tools (list_instances, transfer_player, create_instance,
// close_instance) or curl. Every request needs "Authorization: Bearer <token>": the token is the
// environment variable ME_ADMIN_TOKEN, else the first line of --admin-token-file (default
// admin.token next to the server; made with a random token when missing). --admin-bind ADDRESS
// (default 127.0.0.1, this computer only) lets other machines in.
//
// The console takes the same commands: status, transfer 3 Dungeon_Crypt, open Arena, close #4,
// lock #2, kick 3, help, quit.
//
// Loads game.json, the maps and the C# server code, then simulates at a fixed tick
// rate and replicates to clients over UDP (ENet). Ctrl+C stops it.
#include <fstream>
#include <atomic>
#include <chrono>
#include <deque>
#include <iostream>
#include <mutex>
#include <utility>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <string>
#include <thread>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/core/Performance.h"
#include "me/runtime/RemoteProfiler.h"
#include "me/core/Profiler.h"
#include "me/maps/MapScenes.h"
#include "me/net/EnetTransport.h"
#include "me/net/JoinedTransport.h"
#include "me/net/WebSocketTransport.h"
#include "me/replication/ServerAdmin.h"
#include "me/replication/ServerHost.h"
#include "me/runtime/CrashReport.h"
#include "me/runtime/GameRuntime.h"
#include "me/netcode/NetComponents.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/netcode/NetworkSettings.h"
#include "me/scripting/ManagedModule.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <io.h>
#include <windows.h>
#endif

using namespace me;

namespace {
std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }

// Lines typed into the server's console (read on a thread of their own, run between ticks).
struct ConsoleInput {
    std::mutex mutex;
    std::deque<std::string> lines;
    void start() {
        std::thread([this] {
            for (std::string line; std::getline(std::cin, line);) {
                std::lock_guard lock(mutex);
                lines.push_back(line);
            }
        }).detach();  // (getline cannot be interrupted: the thread ends with the process)
    }
    std::deque<std::string> take() {
        std::lock_guard lock(mutex);
        return std::exchange(lines, {});
    }
};
}  // namespace

namespace {
int runServer(int argc, char** argv) {
    me::profiling::setThreadName("Main");
    {
        // a crash: a report and a minidump in Crashes/ next to the server, a line on the console
        installGameCrashHandler(executableDirectory() / "Crashes", executableName(), false);
        for (int i = 1; i < argc; ++i)
            if (std::strcmp(argv[i], "--crash-test") == 0) {  // checks the crash report: a write through a null pointer
                logInfo("--crash-test: crashing on purpose");
                *static_cast<volatile int*>(nullptr) = 1;
            }
    }
    GameRuntime game;
    std::string error;
    if (!game.load(executableDirectory(), kContextServer, &error, GameRuntime::managedArgs(argc, argv))) {
        logError("cannot start: {}", error);
        return 1;
    }
    GameConfig config = game.config();
    EnetServerSettings net;
    // where to listen: server.json next to the server (admins may edit it), then --port / --bind
    ServerListenFile listen;
    listen.port = config.settings.get<NetworkSettings>().port;
    std::string fileError;
    if (readServerListenFile(game.directory() / kServerListenFile, listen, &fileError))
        logInfo("{}: port {}, {}", kServerListenFile, listen.port, listen.bind.empty() ? std::string("every network interface") : listen.bind);
    else if (!fileError.empty()) logWarn("{} (ignored)", fileError);
    net.port = listen.port;
    net.bindAddress = listen.bind;
    {
        const NetworkSettings& network = config.settings.get<NetworkSettings>();
        // the players and the connections still in the handshake
        net.maxClients = static_cast<uint32_t>(std::min<uint64_t>(uint64_t{network.maxClients} + network.maxPendingConnections, UINT32_MAX));
        net.maxConnectionsPerAddress = network.security.maxConnectionsPerAddress;
        net.maxMessageBytes = size_t{network.security.maxMessageKilobytes} * 1024;
        net.encrypt = network.security.encryption;
    }
    // browsers (package me.net.websocket): Project Settings > Network > WebSocket, then --websocket-port
    int webSocketPort = config.settings.get<NetworkSettings>().webSocket.enabled ? config.settings.get<NetworkSettings>().webSocket.port : 0;
    std::filesystem::path serverKeyFile = game.directory() / kServerKeyFile;
    std::string sceneOverride, mapOverride;
    AdminChannel::Settings admin;
    admin.port = 0;  // 0: no admin channel
    std::filesystem::path adminTokenFile = game.directory() / "admin.token";
    double profileSeconds = -1;  // < 0: no recording; 0: until the server stops
    for (int i = 1; i < argc; ++i) {
        if (int n = GameRuntime::managedArgCount(argc, argv, i)) {
            i += n - 1;  // read by C# (GameRuntime::managedArgs)
            continue;
        }
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) net.port = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--websocket-port") == 0 && i + 1 < argc) webSocketPort = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--bind") == 0 && i + 1 < argc) {
            net.bindAddress = argv[++i];
            if (net.bindAddress == "0.0.0.0" || net.bindAddress == "::" || net.bindAddress == "*") net.bindAddress.clear();  // every interface
        }
        else if (std::strcmp(argv[i], "--scene") == 0 && i + 1 < argc) sceneOverride = argv[++i];
        else if (std::strcmp(argv[i], "--map") == 0 && i + 1 < argc) mapOverride = argv[++i];
        else if (std::strcmp(argv[i], "--verbose") == 0) setLogLevel(LogLevel::Debug);
        else if (std::strcmp(argv[i], "--admin-port") == 0 && i + 1 < argc) admin.port = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--admin-bind") == 0 && i + 1 < argc) admin.bindAddress = argv[++i];
        else if (std::strcmp(argv[i], "--admin-token-file") == 0 && i + 1 < argc) adminTokenFile = argv[++i];
        else if (std::strcmp(argv[i], "--server-key") == 0 && i + 1 < argc) serverKeyFile = argv[++i];
        else if (const int used = perf::benchmarkArgument(argc, argv, i)) i += used - 1;
        else if (const int remote = RemoteProfiler::argumentCount(argc, argv, i)) i += remote - 1;
        else if (std::strcmp(argv[i], "--profile") == 0) {
            profileSeconds = 0;
            if (i + 1 < argc && argv[i + 1][0] != '-') profileSeconds = std::atof(argv[++i]);
        } else {
            std::printf("usage: %s [--port N] [--bind ADDRESS] [--websocket-port N] [--map NAME | --scene Assets/Scenes/X.scene] [--profile [seconds]] [--benchmark SECONDS FILE.csv] [--remote-profiler [PORT]] [--verbose]\n"
                        "          [--admin-port N] [--admin-bind ADDRESS] [--admin-token-file FILE] [--server-key FILE]\n"
                        "          [--db \"<connection string>\"] [--db-provider sqlite|postgres|mysql] [--user-data FOLDER]\n"
                        "          [--auth-providers LIST] [--allow-dev] [--allow-guest]\n", argv[0]);
            return 2;
        }
    }

    // The server's identity (encrypted connections): clients given its public key (client.json "serverKey") refuse any
    // other server, so a man in the middle cannot read or change the game's traffic.
    if (net.encrypt) {
        IdentityKey identity;
        bool created = false;
        std::filesystem::path publicFile = serverKeyFile;
        publicFile.replace_extension(".pub");
        if (!IdentityKey::loadOrCreate(serverKeyFile, publicFile, identity, &created, &error)) {
            logError("server key: {}", error);
            return 1;
        }
        net.identitySeed = identity.seed;
        logInfo("encrypted connections; server key {}{} (clients: client.json \"serverKey\")", toHex(identity.publicKey),
                created ? std::format(", new in {}", kServerKeyFile) : std::string());
    } else {
        logWarn("connections are not encrypted (Project Settings > Network > Security)");
    }
    auto transport = listenEnet(net, &error);
    if (!transport) {
        logError("{}", error);
        return 1;
    }
    // Browsers beside UDP: one server transport made of both (the WebSocket connections' ids get JoinedTransport's bit)
    std::unique_ptr<JoinedTransport> joined;
    if (webSocketPort > 0 && webSocketPort < 65536) {
        const NetworkSettings& network = config.settings.get<NetworkSettings>();
        WebSocketServerSettings ws;
        ws.port = static_cast<uint16_t>(webSocketPort);
        ws.bindAddress = net.bindAddress;
        ws.maxClients = net.maxClients;
        ws.maxConnectionsPerAddress = net.maxConnectionsPerAddress;
        ws.maxMessageBytes = net.maxMessageBytes;
        ws.allowedOrigins = network.webSocket.allowedOrigins;
        ws.encrypt = net.encrypt;
        ws.identitySeed = net.identitySeed;  // the same identity: a client's pinned key fits both
        auto webSocket = listenWebSocket(ws, &error);
        if (!webSocket) {
            logError("{}", error);
            return 1;
        }
        joined = std::make_unique<JoinedTransport>(*transport);
        joined->attach(std::move(webSocket));
    }

    // the editor's Profiler > Remote (Project Settings > Player > Remote profiler, or --remote-profiler)
    RemoteProfiler remoteProfiler;
    {
        uint16_t port = static_cast<uint16_t>(config.settings.player.remoteProfilerPort);
        std::string bind = "127.0.0.1";
        if (RemoteProfiler::wanted(argc, argv, config.settings.player.remoteProfiler, port, bind)) {
            std::string remoteError;
            if (remoteProfiler.start(port, bind, "", "Server", &remoteError)) {
                std::error_code ec;
                std::filesystem::create_directories(game.directory() / "Saved", ec);
                std::ofstream(game.directory() / "Saved" / "remote-profiler.token", std::ios::binary | std::ios::trunc) << remoteProfiler.token() << "\n";
            } else {
                logWarn("remote profiler: {}", remoteError);
            }
        }
    }
    ServerSettings settings = serverSettings(config.settings);
    ServerHost server(joined ? static_cast<ITransport&>(*joined) : *transport, game.components(), game.rpcs(), settings);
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
    // A map that opens for a player who moves there is read in the background: nobody else's game stops for it.
    MapScenes scenes(game.components(), MapScenes::files(maps, content));
    std::unordered_map<std::string, std::shared_ptr<const PreparedMap>> prepared;
    server.setMapReady([&](ClientId, const std::string& map) {
        if (prepared.contains(map)) return true;
        auto ready = scenes.request(map, MapPart::Server);
        return ready && prepared.emplace(map, std::move(ready)).second;
    });
    // Every map instance: the packages attach to it, its map's scenes become its initial state (their
    // ClientOnly entities and decoration are the clients' part), then the game code starts.
    server.setInstanceCallbacks(
        [&](MapInstance& instance) {
            notifyInstanceCreated(&game.packages(), instance);
            if (const nlohmann::json* saved = instance.restoredWorld()) {  // a loaded saved game (SaveGames.LoadAsync)
                std::vector<EntityId> created;  // (another version's differences: ServerHost::restoreState reports them)
                scene::loadWorld(instance.world(), *saved, &created, nullptr, true);
                logInfo("{}: loaded from a saved game ({} entities)", instance.name(), created.size());
            } else if (maps.find(instance.map())) {
                auto node = prepared.extract(instance.map());
                const std::shared_ptr<const PreparedMap> map = node ? std::move(node.mapped()) : scenes.get(instance.map(), MapPart::Server);
                const size_t entities = map->place(instance.world(), true).size();
                for (const auto& w : map->warnings) logWarn("{}: {}", instance.name(), w);
                logInfo("{}: started ({} entities)", instance.name(), entities);
            }
            instance.setListener(game.module().createServerListener(instance));
            instance.start();
        },
        [&](MapInstance& instance) { notifyInstanceDestroyed(&game.packages(), instance); });
    // Game code of the whole process (C# GlobalSystem: chat, parties, matchmaking) starts first.
    server.setProcessListener(game.module().createProcessListener(server));
    // Who may play (package me.auth: Project Settings > Auth, --auth-providers); none: everyone, without accounts.
    if (auto authenticator = game.module().createAuthenticator(server)) server.setAuthenticator(std::move(authenticator));
    server.start();
    // The default map runs from the start when everybody shares it (one world, or the first channel).
    const MapDefinition* start = maps.defaultMap();
    if (!start) server.createInstance("Main");
    else if (start->policy == InstancingPolicy::Shared || start->policy == InstancingPolicy::Channels) server.createInstance(start->name);
    logInfo("{} server listening on UDP port {} ({} Hz). Ctrl+C or \"quit\" stops it, \"help\" lists the commands.", config.productName(), net.port,
            settings.tickRate);

    // The admin channel (--admin-port) and the console: the same commands (ServerAdmin.h).
    AdminChannel adminChannel;
    if (admin.port != 0) {
        bool created = false;
        admin.token = loadAdminToken(adminTokenFile, &created, &error);
        if (admin.token.empty() || !adminChannel.start(admin, &error)) {
            logError("admin channel: {}", error);
            return 1;
        }
        logInfo("admin channel on http://{}:{}/admin (token: {}{})", admin.bindAddress, adminChannel.port(),
                std::getenv("ME_ADMIN_TOKEN") ? std::string("ME_ADMIN_TOKEN") : adminTokenFile.string(), created ? ", new" : "");
    }
    ConsoleInput console;
    console.start();
    auto runConsole = [&] {
        for (const std::string& line : console.take()) {
            std::string why;
            const auto command = parseAdminCommand(line, &why);
            if (!command) {
                if (!why.empty()) std::printf("%s\n", why.c_str());
                continue;
            }
            if (command->value("command", std::string()) == "quit") {
                g_stop = true;
                continue;
            }
            std::printf("%s", formatAdminAnswer(*command, runAdminCommand(server, *command)).c_str());
            std::fflush(stdout);
        }
    };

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
        runConsole();
        adminChannel.poll(server);
        perf::frame();  // performance statistics: one frame per tick
        server.tick();
        if (perf::benchmarkFinished()) g_stop = true;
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
        if (next < now - std::max<std::chrono::steady_clock::duration>(step * 10, std::chrono::milliseconds(150))) next = now;  // fell far behind (debugger, sleep): do not spin
        std::this_thread::sleep_until(next);
    }
    saveProfile();
    adminChannel.stop();
    server.closeAllInstances();
    notifyServerDestroyed(&game.packages(), server);
    logInfo("server stopped");
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    int result = 1;
    try {
        result = runServer(argc, argv);
    } catch (const std::exception& e) {
        logError("the server stopped because of an error: {}", e.what());
    }
#ifdef _WIN32
    // started with a double click: the window would be gone before anyone read why (a window of its own, nobody's pipe)
    if (DWORD process = 0; result != 0 && GetConsoleWindow() && _isatty(_fileno(stdin)) && GetConsoleProcessList(&process, 1) == 1) {
        std::printf("\nThe server did not start or stopped with an error (see above). Press Enter to close this window.\n");
        std::fflush(stdout);
        std::cin.clear();
        for (std::string line; std::getline(std::cin, line);) break;
    }
#endif
    return result;
}
