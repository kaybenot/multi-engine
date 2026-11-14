#pragma once
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "me/net/BitStream.h"
#include "me/net/Transport.h"
#include "me/replication/MapInstance.h"
#include "me/replication/Protocol.h"
#include "me/replication/RpcRegistry.h"

namespace me {

// The authoritative server process. It owns the network: connections, the handshake, and which
// map instance each player is in. The game itself runs in map instances (MapInstance.h); every
// player is in exactly one of them, and the ServerHost routes the player's messages there.
//
// Each tick():
//   1. reads network messages: handshakes here, acks / movement commands / RPCs go to the
//      player's instance,
//   2. ticks every instance (characters, gameplay, physics, replication),
//   3. sends what the instances queued.
class ServerHost final : private IInstanceHost {
public:
    ServerHost(ITransport& transport, const ComponentRegistry& components, const RpcRegistry& rpcs,
               ServerSettings settings = {});
    ~ServerHost() override;
    ServerHost(const ServerHost&) = delete;
    ServerHost& operator=(const ServerHost&) = delete;

    // How the process prepares a new instance before its first tick (packages' hooks, the map's
    // scenes, the game's listener, start()) and what it does before one is destroyed.
    using InstanceCallback = std::function<void(MapInstance&)>;
    void setInstanceCallbacks(InstanceCallback setup, InstanceCallback teardown);

    // A new running copy of `map` (setup callback included).
    MapInstance& createInstance(std::string map);
    // Destroys an instance (teardown callback included); its players are kicked.
    void closeInstance(MapInstanceId id);
    void closeAllInstances();  // shutdown: teardown callbacks, players are not told
    MapInstance* instance(MapInstanceId id);
    const std::vector<std::unique_ptr<MapInstance>>& instances() const { return instances_; }
    // The instance new players join (the first one created). Null before any exists.
    MapInstance* defaultInstance() { return instances_.empty() ? nullptr : instances_.front().get(); }
    MapInstance* instanceOf(ClientId client);

    void tick();  // advance every instance by exactly one fixed step (1 / tickRate)

    const ServerSettings& settings() const { return settings_; }
    float tickInterval() const { return 1.0f / static_cast<float>(settings_.tickRate); }
    Tick currentTick() const { return tick_; }  // ticks since the process started

    std::vector<ClientId> clients() const;  // every connected player (handshake done), sorted
    void kick(ClientId client, std::string_view reason) override;

private:
    struct Connection {
        ClientId id = kNoClient;
        ConnectionId connection = 0;
        bool welcomed = false;
        MapInstanceId instance = kNoMapInstance;  // where the player is (after the handshake)
    };

    void send(ClientId client, Channel channel, std::span<const uint8_t> data) override;
    void handleEvent(NetEvent& ev);
    void handleMessage(Connection& c, Channel ch, std::span<const uint8_t> data);
    void dropClient(ConnectionId connection);
    Connection* connectionOf(ClientId id);

    ITransport& transport_;
    const ComponentRegistry& components_;
    const RpcRegistry& rpcs_;
    ServerSettings settings_;
    uint64_t schemaHash_ = 0;
    InstanceCallback setup_, teardown_;
    std::vector<std::unique_ptr<MapInstance>> instances_;
    MapInstanceId nextInstanceId_ = 1;

    Tick tick_ = 0;
    ClientId nextClientId_ = 1;
    std::unordered_map<ConnectionId, Connection> connections_;
    std::unordered_map<ClientId, ConnectionId> clientConnections_;
};

uint64_t combinedSchemaHash(const ComponentRegistry& components, const RpcRegistry& rpcs);

}  // namespace me
