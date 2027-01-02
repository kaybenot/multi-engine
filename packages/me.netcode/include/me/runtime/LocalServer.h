#pragma once
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/maps/MapScenes.h"
#include "me/maps/Maps.h"
#include "me/net/JoinedTransport.h"
#include "me/net/LoopbackTransport.h"
#include "me/replication/Auth.h"
#include "me/replication/ServerHost.h"
#include "me/runtime/GameModule.h"

namespace me {
class PackageSet;
}

namespace me {

// A game server running inside another program, reached through an in-memory network
// (LoopbackNetwork): the server of a local game (a game client with gameType singleplayer / both)
// and of the editor's play mode (PlaySession, which adds test clients and simulated lag).
// It is the same ServerHost a dedicated server runs, with the same maps, packages and game code:
// only the transport differs.
//
// The owner keeps the type registries, the maps and the packages alive for as long as the server.
//
// Host co-op (docs/design/singleplayer.md, "open the game to friends"): openToNetwork() joins a second
// transport (ENet in the game client) to the in-memory one while the server runs (JoinedTransport); the
// server, the maps and the game code stay as they are. Friends join with Session.Connect like to any server.
//
// Threads: by default the owner calls update() on its own thread (the client's) every frame. startThread()
// moves the ticks to a thread of the server's own (LocalServerLoop::Thread); then everything that touches the
// server from another thread holds lock() (openToNetwork and the other calls here take it themselves).
class LocalServer {
public:
    // Gives the scenes of a map to `load`, in order, for every new instance of the map (whole
    // scenes are fine: only their server part is loaded). Runs on another thread after prepare() (me/maps/MapScenes.h).
    using SceneLoader = std::function<void(const nlohmann::json& scene)>;
    using SceneSource = std::function<void(const std::string& map, const SceneLoader& load)>;

    struct Settings {
        ServerSettings server;
        NetConditions network;  // simulated lag / jitter / loss (play mode); none in a local game
        uint64_t seed = 1;      // of the simulated network
        // Players get the account "local" when the game has no authenticator (no package me.auth): a local game always
        // has the same player, so a saved game finds them again (more people on the screen: localPlayerAccount).
        bool localAccount = false;
        // The default map runs from the start (play mode shows its world before anyone joins; a
        // local game starts it before its player connects anyway).
        bool openDefaultMap = true;
        // ServerHost::isLocal (C#: Net.IsLocal): the server of a local game. Play mode sets it by the
        // project's game type (it stands in for the dedicated server of a multiplayer game).
        bool local = true;
        // Players over the network (openToNetwork): unreliable bytes per tick each (the network setting,
        // NetworkSettings::snapshotBudgetBytes), while the in-memory player keeps server.snapshotBudgetBytes.
        uint32_t remoteSnapshotBudgetBytes = 1200;
        // ServerHost::setStartBudget: start() may return before the default map's game code has started
        // (ServerHost::starting); continueStarts() until it has, then the first players.
        double startBudgetMs = 0.0;
    };

    // maps: may be null or empty (an empty world, the instance "Main"); scenes: may be empty.
    LocalServer(IGameModule& module, const ComponentRegistry& components, const RpcRegistry& rpcs, const MapRegistry* maps,
                SceneSource scenes, Settings settings, const PackageSet* packages = nullptr);
    ~LocalServer();
    LocalServer(const LocalServer&) = delete;
    LocalServer& operator=(const LocalServer&) = delete;

    // Creates the server (packages' hooks, global game code, the authenticator) and the default map.
    bool start();
    // Reads the scenes of a map in the background for its next instance: true once they are there (start(), ServerHost's
    // createInstance and moves to the map then only place them). A server that is not prepared reads them when it needs them.
    bool prepare(const std::string& map);
    // Closes every instance (game code stops) and destroys the server. Clients must be gone first
    // (their transports point into the network), or are disconnected by it.
    void stop();
    bool running() const { return server_ != nullptr; }

    // A new client link into the server (in memory). Null before start().
    std::unique_ptr<ITransport> connect();

    // Host co-op: players can also come over `listener` (a server transport, e.g. listenEnet) until
    // closeToNetwork(). Without package me.auth they get a guest account ("guest-<n>"), the in-memory
    // player keeps "local". False before start().
    bool openToNetwork(std::unique_ptr<ITransport> listener, std::string* error = nullptr);
    // Disconnects the players who came over the network and stops listening; the local game goes on.
    void closeToNetwork();
    // (This and the two below are asked every frame by menus and status lines: they never wait for the server's thread.)
    bool openToNetworkActive() const { return open_.load(std::memory_order_acquire); }
    // How friends on the internet reach the game opened to them (TransportReach). False: not open or not known. While the
    // server's thread ticks: what was known the last time.
    bool networkReach(TransportReach& out) const;
    // Players connected over the network after the last tick (handshake included).
    size_t remoteConnections() const { return remotes_.load(std::memory_order_acquire); }

    // Advances the server clock by dt: fixed ticks (1 / tickRate), catching up at most 8 ticks (0.15 s at high tick rates) after
    // a hitch. Call it on the client's thread before the clients update (deterministic order). Does nothing
    // while the server has its own thread. Returns the number of ticks run.
    int update(float dt);

    // The server ticks on a thread of its own at its tick rate (real time) until stopThread() or stop().
    // Call after start() and after restoring a saved game. False when it is not running,
    // and in the web build, which has no threads: update() ticks it then.
    bool startThread();
    void stopThread();
    bool threaded() const { return thread_.joinable(); }
    // Held while the server's thread ticks: take it to touch server() from another thread (saving the game,
    // reading its state). Cheap without a thread.
    std::unique_lock<std::mutex> lock() const { return std::unique_lock<std::mutex>(mutex_); }
    // ServerHost::setHeld, but not while friends play along, and not now when the server's thread is in the middle of a
    // tick: the caller (once a frame) does not wait for it.
    void holdUnlessShared(bool hold);
    // Ticks run so far (any thread).
    uint64_t ticks() const { return ticks_.load(std::memory_order_relaxed); }

    ServerHost& server() { return *server_; }
    LoopbackNetwork& network() { return *network_; }
    // The transport the ServerHost reads: the loopback network's server endpoint and, opened to
    // friends, the second transport (JoinedTransport).
    ITransport& serverTransport() { return *joined_; }
    void setNetworkConditions(const NetConditions& c) { network_->setConditions(c); }
    double time() const { return time_; }
    const Settings& settings() const { return settings_; }

private:
    IGameModule& module_;
    const ComponentRegistry& components_;
    const RpcRegistry& rpcs_;
    const MapRegistry* maps_;
    std::unique_ptr<MapScenes> scenes_;  // null: no scenes
    std::unordered_map<std::string, std::shared_ptr<const PreparedMap>> prepared_;  // map -> read for its next instance
    Settings settings_;
    const PackageSet* packages_;
    std::unique_ptr<LoopbackNetwork> network_;
    std::unique_ptr<JoinedTransport> joined_;  // over network_->server()
    std::unique_ptr<ServerHost> server_;
    double time_ = 0.0;
    double accumulator_ = 0.0;
    int step(float dt);  // update() without the thread check; the caller holds mutex_
    void threadMain();
    mutable std::mutex mutex_;
    std::thread thread_;
    std::condition_variable wake_;
    bool quit_ = false;  // under mutex_
    std::atomic<uint64_t> ticks_{0};
    void noteNetwork();  // what the questions above answer; the caller holds mutex_ (or there is no thread)
    std::atomic<bool> open_{false};
    std::atomic<size_t> remotes_{0};
    mutable std::mutex reachMutex_;  // the last answer of networkReach
    mutable TransportReach reach_;
    mutable bool reachKnown_ = false;
};

// The account players of a local game get without package me.auth. number: which of the people on the host's screen
// (LocalPlayers.h): 0 "local", then "local:2", "local:3", ...
PlayerAccount localPlayerAccount(int32_t number = 0);
// The account of a friend who joined a local game over the network (host co-op) without package me.auth.
// guestId: the id the friend's client keeps (guestCredentials): the account is "guest:<20 hex digits of its hash>",
// the same every time. Without one the account is new for every connection ("guest-<client>").
PlayerAccount guestPlayerAccount(ClientId client, std::string_view guestId = {});

// Host co-op without package me.auth: a friend's client sends a guest id it keeps (provider "guest", the id as the
// credential), so the host gives them the same account (guestPlayerAccount) every time they join. Nothing proves an id
// belongs to that friend: whoever knows it can play as them (the same as package me.auth's guest provider).
inline constexpr const char* kGuestProvider = "guest";
bool validGuestId(std::string_view id);  // 16-64 characters: letters, digits, '-', '_'
std::string newGuestId();                // 32 random hex digits
// The id kept in `file` (a line of text), created there the first time; an empty path or an unreadable file:
// a new id (for this run only, with a warning when it cannot be written).
std::string loadOrCreateGuestId(const std::filesystem::path& file);
// A credential source that always offers the guest id (null for an invalid one).
std::unique_ptr<ICredentialSource> guestCredentials(std::string guestId);

}  // namespace me
