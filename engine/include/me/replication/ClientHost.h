#pragma once
#include <deque>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/core/Input.h"
#include "me/net/BitStream.h"
#include "me/net/Transport.h"
#include "me/replication/RpcRegistry.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me {

struct ClientSettings {
    float interpolationDelay = 0.1f;  // seconds behind the newest server state (~2 ticks at 20 Hz)
    float pendingTimeout = 5.0f;      // drop early data for entities whose spawn never arrived
};

class IClientListener {
public:
    virtual ~IClientListener() = default;
    virtual void onConnected(ClientId /*self*/) {}
    virtual void onDisconnected(std::string_view /*reason*/) {}
    virtual void onEntitySpawned(EntityId) {}
    virtual void onEntityDespawned(EntityId) {}  // called before the entity is removed
    virtual void onComponentChanged(EntityId, ComponentId, uint64_t /*fieldMask*/) {}
    virtual void onComponentRemoved(EntityId, ComponentId) {}
    virtual void onRpc(RpcId, std::span<const uint8_t> /*payload*/) {}
    virtual void onTick(float /*dt*/) {}
};

// Client side of replication: applies server state to a local World mirror, acknowledges
// snapshots, keeps a short Transform history for smooth interpolation, and sends RPCs.
class ClientHost {
public:
    ClientHost(std::unique_ptr<ITransport> transport, const ComponentRegistry& components, const RpcRegistry& rpcs,
               ClientSettings settings = {});
    ~ClientHost();

    void setListener(std::unique_ptr<IClientListener> listener);
    void update(float dt);  // call every frame

    bool connected() const { return connected_; }
    bool closed() const { return closed_; }
    ClientId id() const { return id_; }
    World& world() { return world_; }
    bool owns(EntityId e) const { return id_ != kNoClient && world_.owner(e) == id_; }

    void sendRpc(RpcId id, std::span<const uint8_t> payload, bool reliable = true);
    void disconnect();

    // Interpolated transform for rendering (renderTick() is in the past by interpolationDelay).
    bool sampleTransform(EntityId e, Transform& out) const;
    Tick latestServerTick() const { return latestTick_; }
    double renderTick() const { return renderTick_; }

    struct Stats {
        uint64_t snapshotsApplied = 0;
        uint64_t snapshotsDiscarded = 0;  // arrived after a newer one
        uint64_t bytesReceived = 0;
    };
    const Stats& stats() const { return stats_; }

    // Player input for this client (read by C# client systems). nullptr = no input (all zero).
    // The InputState must outlive the host or be reset to nullptr first.
    void setInput(const InputState* input) { input_ = input; }
    const InputState& input() const;

private:
    const InputState* input_ = nullptr;
    struct PendingComp {
        Tick tick = 0;
        uint64_t mask = 0;
        std::vector<uint8_t> bytes;
        double receivedAt = 0;
    };
    struct Sample {
        Tick tick;
        Transform transform;
    };
    static uint64_t key(EntityId e, ComponentId c) { return (uint64_t{e} << 16) | c; }

    void handleMessage(Channel ch, std::span<const uint8_t> data);
    bool readSpawn(BitReader& r);
    bool readComponentInto(BitReader& r, EntityId e, Tick baseline, ComponentId* outId, uint64_t* outMask);
    bool applySnapshot(BitReader& r);
    void applyPending(EntityId e, ComponentId c, Tick baseline);
    void recordTransform(EntityId e, Tick tick);
    void forgetEntity(EntityId e);
    void flush();

    std::unique_ptr<ITransport> transport_;
    const ComponentRegistry& components_;
    const RpcRegistry& rpcs_;
    ClientSettings settings_;
    World world_;
    std::unique_ptr<IClientListener> listener_;
    ComponentId transformId_ = kInvalidComponent;

    bool connected_ = false;
    bool closed_ = false;
    ClientId id_ = kNoClient;
    uint32_t tickRate_ = 20;
    double time_ = 0.0;

    Tick latestTick_ = 0;      // newest server tick heard about (timing only)
    Tick ackNewest_ = 0;       // newest snapshot applied
    uint32_t ackBits_ = 0;     // which of the 32 ticks before ackNewest_ were applied
    bool ackDirty_ = false;
    double serverTickEstimate_ = 0.0;
    double renderTick_ = 0.0;

    std::unordered_map<uint64_t, Tick> baseline_;  // (entity, component) -> tick of spawn/add
    std::unordered_map<uint64_t, PendingComp> pending_;
    std::unordered_map<EntityId, std::deque<Sample>> history_;
    std::vector<uint8_t> scratch_;

    BitWriter outReliable_;
    BitWriter outUnreliable_;
    Stats stats_;
};

}  // namespace me
