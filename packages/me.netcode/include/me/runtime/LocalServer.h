#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/maps/Maps.h"
#include "me/net/JoinedTransport.h"
#include "me/net/LoopbackTransport.h"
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
class LocalServer {
public:
    // Gives the scenes of a map to `load`, in order, for every new instance of the map (whole
    // scenes are fine: only their server part is loaded).
    using SceneLoader = std::function<void(const nlohmann::json& scene)>;
    using SceneSource = std::function<void(const std::string& map, const SceneLoader& load)>;

    struct Settings {
        ServerSettings server;
        NetConditions network;  // simulated lag / jitter / loss (play mode); none in a local game
        uint64_t seed = 1;      // of the simulated network
        // Players get the account "local" when the game has no authenticator (no package me.auth):
        // a local game always has the same player, so a saved game finds them again.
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
    };

    // maps: may be null or empty (an empty world, the instance "Main"); scenes: may be empty.
    LocalServer(IGameModule& module, const ComponentRegistry& components, const RpcRegistry& rpcs, const MapRegistry* maps,
                SceneSource scenes, Settings settings, const PackageSet* packages = nullptr);
    ~LocalServer();
    LocalServer(const LocalServer&) = delete;
    LocalServer& operator=(const LocalServer&) = delete;

    // Creates the server (packages' hooks, global game code, the authenticator) and the default map.
    bool start();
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
    bool openToNetworkActive() const { return joined_ && joined_->attached(); }
    // How friends on the internet reach the game opened to them (TransportReach). False: not open or not known.
    bool networkReach(TransportReach& out) const { return joined_ && joined_->reach(out); }
    // Players connected over the network now (handshake included).
    size_t remoteConnections() const { return joined_ ? joined_->remoteConnections() : 0; }

    // Advances the server clock by dt: fixed ticks (1 / tickRate), catching up at most 8 ticks after
    // a hitch. Call it on the client's thread before the clients update (deterministic order).
    void update(float dt);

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
    SceneSource scenes_;
    Settings settings_;
    const PackageSet* packages_;
    std::unique_ptr<LoopbackNetwork> network_;
    std::unique_ptr<JoinedTransport> joined_;  // over network_->server()
    std::unique_ptr<ServerHost> server_;
    double time_ = 0.0;
    double accumulator_ = 0.0;
};

// The account players of a local game get without package me.auth.
PlayerAccount localPlayerAccount();
// The account of a friend who joined a local game over the network (host co-op) without package me.auth.
PlayerAccount guestPlayerAccount(ClientId client);

}  // namespace me
