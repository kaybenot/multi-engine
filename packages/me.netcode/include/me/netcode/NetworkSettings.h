#pragma once
// Project Settings > Network and > Prediction (ProjectSettings/Network.json, Prediction.json).
#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace me {

struct ProjectSettings;
struct ServerSettings;
struct ClientSettings;
struct PositionEncoding;

// How the server of a local game runs next to its client (Network > Local game > Server loop;
// docs/design/singleplayer.md, section 9).
enum class LocalServerLoop : uint8_t {
    Frame,          // on the client's thread, before the client in every frame (deterministic, simple to debug)
    Thread,         // on its own thread at its tick rate: a slow frame of the client does not slow the server
    AfterCommands,  // on the client's thread, right after the client sent this frame's commands; the client then
                    // takes the new state and draws it without an interpolation buffer (action games)
};
const char* localServerLoopName(LocalServerLoop loop);
bool localServerLoopFromName(std::string_view name, LocalServerLoop& out);

// Every number here is a default a game may change to whatever it needs: reading them only keeps out values that make no
// sense (a tick rate of 0, a negative distance). Nothing is capped because the engine guesses it would be too much.
struct NetworkSettings {
    static constexpr const char* kSection = "Network";
    uint16_t port = 7777;
    uint32_t tickRate = 20;              // server simulation + send rate (Hz)
    float interestRadius = 120.0f;       // view distance: entities farther away are not sent
    // Transform positions on the wire: +/- positionRange m around the origin (the size of the world: positions beyond it
    // stop at its edge for clients), in steps of about positionPrecision m. Server and clients must agree (game.json).
    float positionRange = 16384.0f;
    float positionPrecision = 0.002f;
    uint32_t maxClients = 4096;
    uint32_t snapshotBudgetBytes = 1200; // unreliable bytes per client per tick (0: no limit)
    // The budget follows what each player's connection takes; snapshotBudgetBytes is where it starts
    // (docs/design/crowd-replication.md; ServerSettings::adaptiveBudget). JSON: "adaptiveBudget": {...}.
    struct AdaptiveBudget {
        bool enabled = true;
        float minKilobytesPerSecond = 8.0f;    // a player never gets less...
        float maxKilobytesPerSecond = 128.0f;  // ...nor more (0: no limit)
    } adaptiveBudget;
    float interpolationDelay = 0.1f;     // seconds clients stay behind the server (smoothness vs lag)
    // Sleeping cells (SimulationCells.h): parts of the world without players are not simulated.
    bool sleepCells = true;
    float simulationCellSize = 128.0f;   // m
    float sleepDelay = 10.0f;            // s without players nearby before a cell sleeps
    uint32_t farTickInterval = 4;        // awake cells no player sees: game code ticks every Nth tick
    // Map instances (ServerHost): ticked side by side on worker threads; ones without players less often.
    uint32_t instanceThreads = 0;        // 0: one per CPU core, 1: one after another on the server's thread
    uint32_t emptyInstanceTickInterval = 4;  // an instance without players ticks every Nth tick (1: always)
    // The handshake (me/replication/Auth.h, package me.auth): Hello within helloTimeout s, verified
    // within authTimeout s, at most maxPendingConnections connections doing either at once.
    float helloTimeout = 10.0f;
    float authTimeout = 15.0f;
    uint32_t maxPendingConnections = 64;
    // A local game (gameType singleplayer / both: the client runs the server in its own process, the
    // network is in memory, so there is no bandwidth and no lag to hide). JSON: "local": {...}.
    // Network time and the input stream (docs/design/realtime-interactions.md). JSON: "realtime": {...}.
    struct Realtime {
        bool enabled = false;          // every client synchronizes its clock and sends the input stream from the start
                                       // (packages and game code that need them turn them on anyway)
        float inputSendRate = 120.0f;  // input stream packets per second at most
        float maxInputAgeMs = 500.0f;  // an input older than this when it arrives is moved up to it
        float inputFutureMs = 30.0f;   // an input later than the server's time by more than this is moved back
        float inputRatePerSecond = 0.0f;  // events of one game channel per second at most (0: no limit)
        float inputRateBurst = 8.0f;      // ...and at once
        // A movement command waits for the inputs of its time: the server moves the character by it only once game
        // code has seen every input up to then (an action started from an input drives that step, as predicted).
        bool commandsWaitForInputs = true;
    } realtime;
    // Limits against clients that flood or fuzz the server (docs/design/network-security.md; ServerSettings::limits).
    // Not for the player of a local game. JSON: "security": {...}.
    struct Security {
        float rpcsPerSecond = 60.0f;        // RPCs a player may call a second (0: no limit); more are dropped
        float rpcBurst = 120.0f;            // ...and at once
        float kilobytesPerSecond = 256.0f;  // what a player may send a second (0: no limit); more is dropped
        float maxStrikes = 20.0f;           // points for malformed or dropped messages before a kick (0: never)
        uint32_t maxConnectionsPerAddress = 16;  // connections from one IP address at once (0: no limit); not for host co-op
        uint32_t maxMessageKilobytes = 512;      // the biggest message a client may send; a bigger one is dropped
        bool encryption = true;             // encrypted connections (server and client must agree; off: plain UDP)
        float maxRewindMs = 250.0f;         // lag compensation: a shot never sees the world further back than this
    } security;
    // Many entities in view (docs/design/crowd-replication.md; ServerSettings::crowd). JSON: "crowd": {...}.
    struct Crowd {
        bool deltaCompression = true;     // numeric fields as differences to the values the client confirmed
        float fullRateDistance = 40.0f;   // m: closer entities are sent every tick...
        uint32_t farSendInterval = 3;     // ...farther ones less often, every Nth tick at the view distance (1: off)
        // component type -> priority when the snapshot budget runs out (1 = normal). JSON: {"Name": priority, ...}
        std::vector<std::pair<std::string, float>> priorities;
        // Entities with a CrowdMember component, far from a player: only their look, places in shared records
        float simplifyDistance = 60.0f;      // m (0: only those with a distance of their own)
        uint32_t simplifiedInterval = 10;    // their places come every Nth tick
        float simplifiedPrecision = 0.1f;    // m
        std::vector<std::string> lookComponents;  // component types they keep, besides the ones packages name
    } crowd;
    // Many entities coming into a player's view at once: spawned over several ticks, the closest first, as fast as the
    // connection takes them (ServerSettings::spawns). JSON: "spawns": {...}.
    struct Spawns {
        bool spread = true;
        float startKilobytesPerSecond = 80.0f;
        float maxKilobytesPerSecond = 512.0f;  // 0: no limit
    } spawns;
    struct Local {
        uint32_t tickRate = 60;             // Hz
        uint32_t maxFriends = 32;           // host co-op: friends in the game at once, besides the host (0: no limit)
        float interpolationTicks = 1.5f;    // how far clients stay behind, in server ticks (1.5 at 60 Hz = 25 ms)
        uint32_t snapshotBudgetBytes = 0;   // 0: no limit
        bool mapPort = true;                // host co-op: ask the router to forward the port (NAT-PMP, UPnP)
        LocalServerLoop serverLoop = LocalServerLoop::Frame;  // JSON "serverLoop": "frame" | "thread" | "afterCommands"
        // Host co-op over the internet (me/net/Rendezvous.h): "host[:port]" of the game's rendezvous service
        // (MultiEngineRendezvous). The host gets a code, friends join with Session.Connect("code:<code>"). Empty: none.
        std::string rendezvous;
        bool relay = true;                  // ...and its relay for friends whose router blocks a direct path
    } local;
    // Browsers (Web builds, package me.net.websocket): the dedicated server also listens for WebSocket connections, and a
    // web client joins over WebSocket (docs/design/web-builds.md). JSON: "webSocket": {...}.
    struct WebSocket {
        bool enabled = false;               // the dedicated server listens on `port` (TCP) beside UDP
        uint16_t port = 7778;
        // Pages a browser may connect from ("https://game.example.com": the Origin header). Empty: any page.
        std::vector<std::string> allowedOrigins;
    } webSocket;

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

struct PredictionSettings {
    static constexpr const char* kSection = "Prediction";
    bool enabled = true;                 // predict the player's own character on the client
    float correctionThreshold = 0.02f;   // m: difference to the server that triggers a correction
    float correctionSmoothing = 12.0f;   // 1/s: how fast corrections are blended in
    float snapDistance = 3.0f;           // m: bigger corrections (teleports) jump immediately

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

// Runtime settings of a server / client host derived from the project's sections.
// local: a local game (Network > Local: tick rate, interpolation, no snapshot budget); the rest
// (interest radius, sleeping cells, prediction) is the same as over the network. With the server loop
// AfterCommands the local client has no interpolation delay (it draws the newest tick).
ServerSettings serverSettings(const ProjectSettings& settings, bool local = false);
ClientSettings clientSettings(const ProjectSettings& settings, bool local = false);
// Network > World size and Position precision, for registerBuiltins (the server and every client of a game alike).
PositionEncoding positionEncoding(const ProjectSettings& settings);

// Files next to a built game for players and server admins to edit by hand (the build writes them):
//   client.json  {"server": "127.0.0.1:7777"}        the server the client joins (--connect wins)
//   server.json  {"port": 7777, "bind": "0.0.0.0"}   where the dedicated server listens (--port, --bind win;
//                                                   0.0.0.0: every interface, IPv4 and IPv6)
inline constexpr const char* kClientConnectionFile = "client.json";
inline constexpr const char* kServerListenFile = "server.json";
// The dedicated server's identity key (secret: the seed in hex), created on its first start; server.pub next to it
// holds the public key to give clients (client.json "serverKey", or "host:port#key" for Session.Connect).
inline constexpr const char* kServerKeyFile = "server.key";
inline constexpr const char* kServerPublicKeyFile = "server.pub";
struct ClientConnectionFile {
    std::string host = "127.0.0.1";
    uint16_t port = 7777;
    std::string serverKey;  // the server's public key (hex), empty: not checked
};
struct ServerListenFile {
    uint16_t port = 7777;
    std::string bind;  // empty: every network interface
};
// "host", "host:port", an IPv6 address as "::1", "[::1]" or "[::1]:port" (port 0 or missing: keeps `port`).
void parseHostPort(const std::string& text, std::string& host, uint16_t& port);
// The other way: "host:port", "[::1]:port".
std::string formatHostPort(const std::string& host, uint16_t port);
// A server address may end with "#<the server's public key in hex>": removes it from `address` and returns it ("": none).
std::string takeServerKey(std::string& address);
// false: no file (nothing changes) or a malformed one (error set, nothing changes).
bool readClientConnectionFile(const std::filesystem::path& file, ClientConnectionFile& inOut, std::string* error = nullptr);
bool readServerListenFile(const std::filesystem::path& file, ServerListenFile& inOut, std::string* error = nullptr);
nlohmann::json clientConnectionJson(const ClientConnectionFile& c);
nlohmann::json serverListenJson(const ServerListenFile& s);

}  // namespace me
