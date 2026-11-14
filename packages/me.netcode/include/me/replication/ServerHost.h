#pragma once
#include <array>
#include <memory>
#include <span>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "me/net/BitStream.h"
#include "me/physics/PhysicsWorld.h"
#include "me/replication/HostSystem.h"
#include "me/replication/Protocol.h"
#include "me/net/Transport.h"
#include "me/replication/RpcRegistry.h"
#include "me/replication/InterestGrid.h"
#include "me/replication/SimulationCells.h"
#include "me/world/World.h"

namespace me {

struct ServerSettings {
    uint32_t tickRate = 20;                // simulation + send rate (Hz)
    float interestRadius = 120.0f;         // entities closer than this are sent to a client (Relevance: per entity)
    float interestHysteresis = 1.15f;      // ...and dropped only beyond radius * hysteresis
    float gridCellSize = 64.0f;
    uint32_t snapshotBudgetBytes = 1200;   // unreliable bytes per client per tick (~MTU)
    uint32_t maxClients = 4096;
    SimulationSettings simulation;         // sleeping cells, simulation level of detail
};

// Gameplay hooks. The C++ demo implements this directly; the C# bridge forwards to managed code.
class IServerListener {
public:
    virtual ~IServerListener() = default;
    virtual void onStart() {}
    virtual void onClientConnected(ClientId) {}
    virtual void onClientDisconnected(ClientId) {}
    virtual void onRpc(ClientId /*from*/, RpcId, std::span<const uint8_t> /*payload*/) {}
    virtual void onTick(float /*dt*/) {}
};

// Authoritative server. Each tick():
//   1. reads network messages (handshakes, acks, movement commands, RPCs),
//   2. moves characters: players by their commands (the same steps their client predicted),
//      NPCs by CharacterController.move (physics module),
//   3. runs gameplay (listener->onTick),
//   4. simulates physics (rigid bodies) and writes the results into the components,
//   5. replicates: for every client, figures out which entities it should see (AOI) and
//      sends only what changed since the client last confirmed it, plus the state of its own
//      character after its last command (for prediction).
class ServerHost {
public:
    ServerHost(ITransport& transport, const ComponentRegistry& components, const RpcRegistry& rpcs,
               ServerSettings settings = {});
    ~ServerHost();

    void setListener(std::unique_ptr<IServerListener> listener);
    void start();  // calls listener->onStart()
    void tick();   // advance exactly one fixed step (1 / tickRate)

    World& world() { return world_; }
    // Physics comes from the physics module (null when the project does not use it). Install
    // it before the first tick.
    PhysicsWorld* physics() { return physics_.get(); }
    void setPhysics(std::unique_ptr<PhysicsWorld> physics) { physics_ = std::move(physics); }
    // Native per-tick systems of packages (HostSystem.h): run every tick after the C# systems.
    void addSystem(std::unique_ptr<HostSystem> system) { systems_.push_back(std::move(system)); }
    template <class T>
    T* findSystem() const {
        for (const auto& s : systems_)
            if (T* t = dynamic_cast<T*>(s.get())) return t;
        return nullptr;
    }
    const ServerSettings& settings() const { return settings_; }
    float tickInterval() const { return 1.0f / static_cast<float>(settings_.tickRate); }
    Tick currentTick() const { return tick_; }
    double time() const { return static_cast<double>(tick_) * tickInterval(); }  // seconds since the server started

    // --- gameplay API
    void setViewer(ClientId client, EntityId entity);  // the entity whose position drives AOI
    EntityId viewerOf(ClientId client) const;
    void sendRpc(ClientId client, RpcId id, std::span<const uint8_t> payload, bool reliable = true);
    // To every client that currently sees `center` (including its owner).
    void sendRpcNearby(EntityId center, RpcId id, std::span<const uint8_t> payload, bool reliable = true);
    void broadcastRpc(RpcId id, std::span<const uint8_t> payload, bool reliable = true);
    void kick(ClientId client, std::string_view reason);
    std::vector<ClientId> clients() const;
    bool knows(ClientId client, EntityId entity) const;  // is the entity replicated to that client?
    // Which parts of the world are simulated (sleeping cells, level of detail).
    const SimulationCells& simulation() const { return simulation_; }
    // Interest management index (replicated entities with a position).
    const InterestGrid& interest() const { return grid_; }

    struct Stats {
        uint64_t reliableBytes = 0;
        uint64_t unreliableBytes = 0;
        uint64_t snapshotsSent = 0;
        uint64_t snapshotsTruncated = 0;  // budget ran out; the rest goes next tick
    };
    const Stats& stats() const { return stats_; }

private:
    struct CompShadow {
        std::vector<uint8_t> acked;         // unreliable fields: what the client confirmed
        Tick ackedTick = 0;
        std::vector<uint8_t> reliableSent;  // reliable fields: what we already sent (delivery is guaranteed)
    };
    struct EntityView {
        Tick spawnTick = 0;
        bool isOwner = false;
        uint32_t starvation = 0;  // ticks with pending changes that did not fit into the budget
        std::unordered_map<ComponentId, CompShadow> comps;
    };
    struct SentEntry {
        EntityId entity;
        ComponentId component;
        uint64_t mask;
        std::vector<uint8_t> values;  // full component bytes at send time; only `mask` fields matter
    };
    struct SentSnapshot {
        Tick tick = 0;
        bool acked = false;
        std::vector<SentEntry> entries;
    };
    static constexpr size_t kSnapshotHistory = 64;

    struct Client {
        ClientId id = kNoClient;
        ConnectionId connection = 0;
        bool welcomed = false;
        EntityId viewer = kInvalidEntity;
        std::unordered_map<EntityId, EntityView> known;
        std::array<SentSnapshot, kSnapshotHistory> history;
        BitWriter reliableRpcs;    // queued during gameplay, flushed after replication
        BitWriter unreliableRpcs;
        // movement commands for the client's character (its viewer entity)
        std::deque<proto::MoveCommand> commands;
        uint32_t lastQueuedCommand = 0;
        uint32_t lastProcessedCommand = 0;
    };

    void handleEvent(NetEvent& ev);
    void handleMessage(Client& c, Channel ch, std::span<const uint8_t> data);
    void handleAck(Client& c, Tick newest, uint32_t bits);
    void handleInput(Client& c, BitReader& r);
    void moveCharacters();
    void updateSimulation();
    // Interest management index: kept up to date from the world's structural changes, Relevance
    // radii and positions (replicated entities only).
    void syncInterest();
    void reclassify(EntityId e);
    EntityId controlledCharacter(const Client& c);
    void applyAck(Client& c, Tick tick);
    void replicate();
    void replicateTo(Client& c);
    void writeSpawn(BitWriter& w, Client& c, EntityId e);
    void writeComponentFull(BitWriter& w, const ComponentDesc& desc, const uint8_t* data, bool isOwner);
    void queueRpc(Client& c, RpcId id, std::span<const uint8_t> payload, bool reliable);
    void dropClient(ConnectionId connection);
    Client* clientById(ClientId id);
    uint64_t replicatedMask(const ComponentDesc& desc, bool isOwner) const;

    ITransport& transport_;
    const ComponentRegistry& components_;
    const RpcRegistry& rpcs_;
    ServerSettings settings_;
    World world_;
    std::unique_ptr<PhysicsWorld> physics_;
    std::vector<std::unique_ptr<HostSystem>> systems_;
    std::unique_ptr<IServerListener> listener_;
    InterestGrid grid_;
    SimulationCells simulation_;
    int32_t cellWokeEvent_ = -1;
    // What interest management knows about a replicated entity.
    enum class Placement : uint8_t { Grid, Wide, Global };  // Wide: Relevance radius above the view distance
    struct Tracked {
        Placement placement = Placement::Grid;
        ClientId owner = kNoClient;
        float radius = 0.0f;  // Relevance (0 = view distance)
    };
    std::unordered_map<EntityId, Tracked> tracked_;
    std::unordered_set<EntityId> globals_;  // replicated without a Transform, AlwaysRelevant, global components
    std::unordered_set<EntityId> wide_;
    std::unordered_map<ClientId, std::unordered_set<EntityId>> owned_;
    std::vector<Vec3> viewerPositions_;
    ComponentId transformId_ = kInvalidComponent;
    ComponentId serverOnlyId_ = kInvalidComponent;
    ComponentId staticId_ = kInvalidComponent;
    ComponentId relevanceId_ = kInvalidComponent;
    ComponentId alwaysRelevantId_ = kInvalidComponent;
    std::vector<ComponentId> globalComponents_;  // ComponentDesc::alwaysRelevant (lights of the whole world, ...)
    ComponentId characterId_ = kInvalidComponent;
    uint64_t schemaHash_ = 0;

    Tick tick_ = 0;
    ClientId nextClientId_ = 1;
    std::unordered_map<ConnectionId, Client> clients_;
    std::unordered_map<ClientId, ConnectionId> clientConnections_;
    Stats stats_;
};

uint64_t combinedSchemaHash(const ComponentRegistry& components, const RpcRegistry& rpcs);

}  // namespace me
