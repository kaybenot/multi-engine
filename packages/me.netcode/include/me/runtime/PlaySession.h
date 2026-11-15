#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/maps/CellStreamer.h"
#include "me/maps/Maps.h"
#include "me/net/LoopbackTransport.h"
#include "me/runtime/GameModule.h"
#include "me/runtime/LocalServer.h"

namespace me {
class PackageSet;
}

namespace me {

// A map of a play session, with its scenes as JSON (the editor passes the open scene with its
// unsaved changes). Entity ids stored in the scenes are kept (the editor's selection carries over).
// A map instance loads the scenes (without their ClientOnly entities and decoration); every client
// creates their ClientOnly entities and loads their Static ones itself.
struct PlayMap {
    MapDefinition map;
    std::vector<std::string> scenesJson;  // in the order of map.scenes
    // A streaming map: its cells (me/maps/MapCells.h). The server loads them all, clients stream them
    // around their camera (CellStreamer). Null: not streaming.
    std::shared_ptr<const CellSplit> cells;

    static PlayMap fromScene(std::string name, std::string sceneJson);  // a Shared map of one scene
};

struct PlaySettings {
    int clientCount = 1;
    std::vector<PlayMap> maps;  // may be empty (an empty world)
    std::string startMap;       // where players start; empty = the first map
    // Per test client (by index): "Map" (by the map's policy) or "Map#2" (its 2nd instance, opened if
    // needed); empty or missing = startMap.
    std::vector<std::string> clientStartMaps;
    NetConditions network;  // simulated lag / jitter / loss between server and clients
    ServerSettings server;
    ClientSettings client;
    uint64_t seed = 1;
    // Without package me.auth test clients play as the account "local", like the player of a local
    // game (gameType singleplayer / both). False: no accounts (a networked game without me.auth).
    bool localAccount = false;
};

// What the editor runs when you press Play: one server and N clients in the same process,
// each with its own World, talking through an in-memory network. Nothing is shared between
// them except the (immutable) type registries — exactly like separate machines.
// The server is a LocalServer, the same one a local game (gameType singleplayer / both) runs in
// the game client; play mode adds test clients and simulated network conditions.
// `packages` (the project's active packages) add components and hook into every world
// (NetcodeHooks); it must outlive the session.
class PlaySession {
public:
    PlaySession(IGameModule& module, PlaySettings settings, const PackageSet* modules = nullptr);
    ~PlaySession();

    bool start();
    void stop();
    bool running() const { return running_; }

    // Advance by one frame. The server runs fixed ticks (catching up if dt is large);
    // clients update once per frame, like a real game loop.
    void update(float dt);

    ServerHost& server() { return local_->server(); }
    LocalServer& localServer() { return *local_; }
    int clientCount() const { return static_cast<int>(clients_.size()); }
    ClientHost& client(int index) { return *clients_[index]; }
    int addClient();
    void removeClient(int index);

    LoopbackNetwork& network() { return local_->network(); }
    void setNetworkConditions(const NetConditions& c) { local_->setNetworkConditions(c); }
    double time() const { return local_ ? local_->time() : 0.0; }
    const ComponentRegistry& components() const { return components_; }
    const RpcRegistry& rpcs() const { return rpcs_; }

private:
    IGameModule& module_;
    const PackageSet* modules_;
    PlaySettings settings_;
    MapRegistry maps_;
    std::unordered_map<std::string, std::vector<nlohmann::json>> scenes_;  // map name -> its scenes, parsed (+ its cells, last)
    std::unordered_map<std::string, std::shared_ptr<const CellSplit>> cells_;  // streaming maps: their cells
    std::unordered_map<ConnectionId, int> clientOfLink_;  // loopback link -> test client index
    ConnectionId linksMade_ = 0;
    // The start of a test client: clientStartMaps[index] ("Map" / "Map#2"), else startMap.
    std::string startOf(int clientIndex) const;
    MapInstance* placeTestClient(ClientId client, ConnectionId link);
    ComponentRegistry components_;
    RpcRegistry rpcs_;
    std::unique_ptr<LocalServer> local_;
    std::vector<std::unique_ptr<ClientHost>> clients_;
    int nextClientIndex_ = 0;
    bool running_ = false;
};

}  // namespace me
