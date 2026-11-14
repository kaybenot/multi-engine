#include "me/replication/ServerHost.h"

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "me/assets/Scene.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/replication/Protocol.h"
#include "me/world/Builtins.h"

namespace me {

using proto::Msg;

namespace {
// The instance this thread is ticking (ServerHost::tickInstances): what it asks of the process waits.
struct Ticking {
    const ServerHost* host = nullptr;
    std::vector<std::function<void()>>* queue = nullptr;
};
thread_local Ticking t_ticking;
}  // namespace

// Threads that tick map instances: run(count, job) does job(0..count-1) on them and on the calling
// thread, and returns when every job is done. Every worker takes part in every batch.
class ServerHost::Workers {
public:
    explicit Workers(unsigned count) {
        for (unsigned i = 0; i < count; ++i) threads_.emplace_back([this] { loop(); });
    }
    ~Workers() {
        {
            std::lock_guard lock(mutex_);
            quit_ = true;
        }
        wake_.notify_all();
        for (std::thread& t : threads_) t.join();
    }
    unsigned size() const { return static_cast<unsigned>(threads_.size()); }
    void run(size_t count, const std::function<void(size_t)>& job) {
        {
            std::lock_guard lock(mutex_);
            job_ = &job;
            count_ = count;
            next_.store(0);
            busy_ = threads_.size();
            ++batch_;
        }
        wake_.notify_all();
        work();
        std::unique_lock lock(mutex_);
        done_.wait(lock, [&] { return busy_ == 0; });
        job_ = nullptr;
    }

private:
    void work() {
        for (size_t i = next_.fetch_add(1); i < count_; i = next_.fetch_add(1)) (*job_)(i);
    }
    void loop() {
        uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [&] { return quit_ || batch_ != seen; });
                if (quit_) return;
                seen = batch_;
            }
            work();
            std::lock_guard lock(mutex_);
            if (--busy_ == 0) done_.notify_one();
        }
    }

    std::vector<std::thread> threads_;
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    const std::function<void(size_t)>* job_ = nullptr;
    size_t count_ = 0;
    std::atomic<size_t> next_{0};
    size_t busy_ = 0;
    uint64_t batch_ = 0;
    bool quit_ = false;
};

std::vector<std::function<void()>>* ServerHost::deferred() { return t_ticking.host == this ? t_ticking.queue : nullptr; }

uint64_t combinedSchemaHash(const ComponentRegistry& components, const RpcRegistry& rpcs) {
    return hashCombine(components.schemaHash(), rpcs.schemaHash());
}

ServerHost::ServerHost(ITransport& transport, const ComponentRegistry& components, const RpcRegistry& rpcs, ServerSettings settings)
    : transport_(transport), components_(components), rpcs_(rpcs), settings_(settings), processWorld_(components) {
    schemaHash_ = combinedSchemaHash(components, rpcs);
    if (settings_.tickRate == 0) settings_.tickRate = 20;
}

ServerHost::~ServerHost() {
    closeAllInstances();
    process_.reset();  // global game code goes before its world
}

void ServerHost::start() {
    if (process_) process_->onStart();
}

void ServerHost::setInstanceCallbacks(InstanceCallback setup, InstanceCallback teardown) {
    setup_ = std::move(setup);
    teardown_ = std::move(teardown);
}

// ---------------------------------------------------------------- instances

MapInstance& ServerHost::createInstance(std::string map, uint64_t group) { return createInstance(nextInstanceId_++, std::move(map), group); }

MapInstance& ServerHost::createInstance(MapInstanceId id, std::string map, uint64_t group) {
    instances_.push_back(std::make_unique<MapInstance>(*this, id, std::move(map), components_, settings_));
    MapInstance& instance = *instances_.back();
    slots_[instance.id()].group = group;
    if (setup_) setup_(instance);
    return instance;
}

void ServerHost::closeInstance(MapInstanceId id) {
    if (auto* later = deferred()) {
        later->push_back([this, id] { closeInstance(id); });
        return;
    }
    auto it = std::find_if(instances_.begin(), instances_.end(), [&](const auto& i) { return i->id() == id; });
    if (it == instances_.end()) return;
    for (ClientId client : (*it)->clients()) kick(client, "the map instance was closed");
    if (teardown_) teardown_(**it);
    for (auto& [conn, c] : connections_)
        if (c.instance == id) c.instance = kNoMapInstance;
    slots_.erase(id);
    instances_.erase(it);
}

void ServerHost::closeAllInstances() {
    // Shutting down: players are not told (their connections end with the process or session).
    while (!instances_.empty()) {
        if (teardown_) teardown_(*instances_.back());
        for (auto& [conn, c] : connections_)
            if (c.instance == instances_.back()->id()) c.instance = kNoMapInstance;
        slots_.erase(instances_.back()->id());
        instances_.pop_back();
    }
}

MapInstance* ServerHost::instance(MapInstanceId id) {
    for (const auto& i : instances_)
        if (i->id() == id) return i.get();
    return nullptr;
}

MapInstanceId ServerHost::openInstance(std::string_view map) {
    if (maps_ && !maps_->find(map)) return kNoMapInstance;
    if (auto* later = deferred()) {  // the id now, the instance after the tick
        const MapInstanceId id = nextInstanceId_++;
        later->push_back([this, id, name = std::string(map)] { createInstance(id, name, 0); });
        return id;
    }
    return createInstance(std::string(map)).id();
}

std::vector<IInstanceHost::InstanceSummary> ServerHost::instanceSummaries() const {
    std::vector<InstanceSummary> out;
    for (const auto& i : instances_) {
        auto slot = slots_.find(i->id());
        out.push_back({i->id(), i->map(), static_cast<uint32_t>(i->clients().size()), slot != slots_.end() && slot->second.locked,
                       slot != slots_.end() ? slot->second.group : 0});
    }
    return out;
}

void ServerHost::sendRpcTo(ClientId client, RpcId id, std::span<const uint8_t> payload, bool reliable) {
    if (auto* later = deferred()) {
        later->push_back([this, client, id, bytes = std::vector<uint8_t>(payload.begin(), payload.end()), reliable] {
            sendRpcTo(client, id, bytes, reliable);
        });
        return;
    }
    Connection* c = connectionOf(client);
    if (!c || !c->welcomed) return;
    BitWriter w;
    if (!reliable) {  // unreliable messages carry the map epoch
        proto::writeMsg(w, Msg::Epoch);
        w.writeVarUInt(c->epoch);
    }
    proto::writeMsg(w, Msg::RpcToClient);
    w.writeU32(id);
    w.writeBlob(payload);
    proto::writeMsg(w, Msg::End);
    transport_.send(c->connection, reliable ? Channel::Reliable : Channel::Unreliable, w.bytes());
}

MapInstance* ServerHost::placeFor(std::string_view map, ClientId client, uint64_t group) {
    const MapDefinition* def = maps_ ? maps_->find(map) : nullptr;
    if (maps_ && !def) return nullptr;
    const InstancingPolicy policy = def ? def->policy : InstancingPolicy::Shared;
    const uint32_t limit = def ? def->playerLimit() : 0;
    // A personal instance belongs to the player; a party without a party is a party of one.
    if (policy == InstancingPolicy::Personal || (policy == InstancingPolicy::PerParty && group == 0)) group = (uint64_t{1} << 63) | client;
    for (const auto& i : instances_) {
        if (i->map() != map) continue;
        const Slot& slot = slots_[i->id()];
        if (slot.locked) continue;
        switch (policy) {
            case InstancingPolicy::Shared: return i.get();
            case InstancingPolicy::Channels:
            case InstancingPolicy::Manual:
                if (limit == 0 || i->clients().size() < limit) return i.get();
                break;
            case InstancingPolicy::PerParty:
            case InstancingPolicy::Personal:
                if (slot.group == group && (limit == 0 || i->clients().size() < limit)) return i.get();
                break;
        }
    }
    if (policy == InstancingPolicy::Manual) return nullptr;  // only game code / the editor opens these
    if (policy == InstancingPolicy::Shared) group = 0;
    if (policy == InstancingPolicy::Channels) group = 0;
    return &createInstance(std::string(map), group);
}

void ServerHost::setLocked(MapInstanceId id, bool locked) {
    if (auto* later = deferred()) {
        later->push_back([this, id, locked] { setLocked(id, locked); });
        return;
    }
    if (auto it = slots_.find(id); it != slots_.end()) it->second.locked = locked;
}

bool ServerHost::locked(MapInstanceId id) const {
    auto it = slots_.find(id);
    return it != slots_.end() && it->second.locked;
}

uint64_t ServerHost::groupOf(MapInstanceId id) const {
    auto it = slots_.find(id);
    return it == slots_.end() ? 0 : it->second.group;
}

void ServerHost::closeEmptyInstances() {
    if (!maps_) return;
    std::vector<MapInstanceId> close;
    for (const auto& i : instances_) {
        Slot& slot = slots_[i->id()];
        if (!i->clients().empty()) {
            slot.emptyFor = 0.0f;
            continue;
        }
        slot.emptyFor += tickInterval();
        const MapDefinition* def = maps_->find(i->map());
        if (def && !def->persistent && slot.emptyFor >= def->emptyLifetime) close.push_back(i->id());
    }
    for (MapInstanceId id : close) {
        if (MapInstance* i = instance(id)) logInfo("{}: closed (no players for {:.0f} s)", i->name(), slots_[id].emptyFor);
        closeInstance(id);
    }
}

MapInstance* ServerHost::instanceOf(ClientId client) {
    Connection* c = connectionOf(client);
    return c && !c->inTransit ? instance(c->instance) : nullptr;
}

// ---------------------------------------------------------------- moving players between instances

bool ServerHost::transfer(ClientId client, std::string_view map, uint64_t group, std::string spawn) {
    if (auto* later = deferred()) {  // checked now, done after the tick
        const Connection* c = connectionOf(client);
        if (!c || !c->welcomed || (maps_ && !maps_->find(map))) return false;
        later->push_back([this, client, name = std::string(map), group, spawn = std::move(spawn)]() mutable {
            if (!transferNow(client, name, group, std::move(spawn))) logWarn("player {} could not go to map {}: no instance to go to", client, name);
        });
        return true;
    }
    return transferNow(client, map, group, std::move(spawn));
}

bool ServerHost::transferNow(ClientId client, std::string_view map, uint64_t group, std::string spawn) {
    MapInstance* to = placeFor(map, client, group);
    return to && transferToNow(client, to->id(), std::move(spawn));
}

bool ServerHost::transferTo(ClientId client, MapInstanceId target, std::string spawn) {
    if (auto* later = deferred()) {
        const Connection* c = connectionOf(client);
        // (an instance opened during this tick exists only after it: its id is fine)
        if (!c || !c->welcomed || target == kNoMapInstance || target >= nextInstanceId_.load()) return false;
        later->push_back([this, client, target, spawn = std::move(spawn)]() mutable {
            if (!transferToNow(client, target, std::move(spawn))) logWarn("player {} could not go to instance {}", client, target);
        });
        return true;
    }
    return transferToNow(client, target, std::move(spawn));
}

bool ServerHost::transferToNow(ClientId client, MapInstanceId target, std::string spawn) {
    Connection* c = connectionOf(client);
    MapInstance* to = instance(target);
    if (!c || !c->welcomed || !to) return false;
    // Out of the old instance, with its entity.
    if (MapInstance* from = c->inTransit ? nullptr : instance(c->instance); from && from->hasMember(client)) {
        const EntityId entity = from->viewerOf(client);
        from->depart(client);  // game code sees the entity one last time
        World& w = from->world();
        if (entity != kInvalidEntity && w.alive(entity) && w.owner(entity) == client) {
            c->carried = scene::saveEntity(w, entity);
            w.destroy(entity);
        }
    }
    c->instance = target;
    c->spawn = std::move(spawn);
    c->inTransit = true;
    ++c->epoch;
    const MapDefinition* def = maps_ ? maps_->find(to->map()) : nullptr;
    BitWriter w;
    proto::writeMsg(w, Msg::ChangeMap);
    w.writeVarUInt(c->epoch);
    w.writeString(to->map());
    w.writeBits(def ? def->id : 0, 64);
    w.writeVarUInt(to->id());
    w.writeU32(to->currentTick());
    proto::writeMsg(w, Msg::End);
    transport_.send(c->connection, Channel::Reliable, w.bytes());
    return true;
}

void ServerHost::arrive(Connection& c) {
    MapInstance* to = instance(c.instance);
    c.inTransit = false;
    if (!to) {  // closed while the player was loading it
        kick(c.id, "the map instance was closed");
        return;
    }
    const bool first = !c.joined;
    c.joined = true;
    if (first) {
        to->addMember(c.id);  // game code spawns the player's entity
        return;
    }
    EntityId entity = kInvalidEntity;
    if (!c.carried.is_null()) {
        World& w = to->world();
        entity = scene::loadEntity(w, c.carried);  // a new id in this world
        c.carried = nullptr;
        if (entity != kInvalidEntity) {
            w.setOwner(entity, c.id);
            const MapDefinition* def = maps_ ? maps_->find(to->map()) : nullptr;
            const SpawnPoint* point = def ? def->spawnPoint(c.spawn) : nullptr;
            if (auto* t = static_cast<Transform*>(w.get(components_.idOf(kTransformName), entity)); t && point) {
                t->position = point->position;
                t->yaw = point->yaw;
            }
        }
    }
    to->arrive(c.id, entity);
}

uint32_t ServerHost::epochOf(ClientId client) const {
    auto it = clientConnections_.find(client);
    if (it == clientConnections_.end()) return 0;
    auto c = connections_.find(it->second);
    return c == connections_.end() ? 0 : c->second.epoch;
}

// ---------------------------------------------------------------- tick

void ServerHost::tick() {
    ME_PROFILE_FRAME("Server");
    {
        ME_PROFILE_SCOPE("Network: receive");
        transport_.update();
        NetEvent ev;
        while (transport_.poll(ev)) handleEvent(ev);
    }
    if (process_) {
        ME_PROFILE_SCOPE("Gameplay (global)");
        processWorld_.events().dispatch();  // what connect / RPC handlers emitted
        process_->onTick(tickInterval());
        processWorld_.events().dispatch();
    }
    tickInstances();
    ++tick_;
    processWorld_.events().endFrame();
    closeEmptyInstances();
    {
        ME_PROFILE_SCOPE("Network: send");
        transport_.flush();
    }
    ME_PROFILE_COUNTER("Clients", connections_.size());
}

void ServerHost::tickInstances() {
    // Instances without players tick every emptyTickInterval-th tick (spread over the ticks by id).
    const uint32_t every = std::max<uint32_t>(settings_.emptyTickInterval, 1);
    std::vector<MapInstance*> due;
    for (const auto& i : instances_)
        if (every == 1 || !i->clients().empty() || (tick_ + i->id()) % every == 0) due.push_back(i.get());
    deferred_.resize(due.size());
    const std::function<void(size_t)> job = [&](size_t k) {
        t_ticking = {this, &deferred_[k]};
        try {
            ME_PROFILE_SCOPE(due[k]->profileName());
            due[k]->tick();
        } catch (const std::exception& e) {
            logError("{}: the tick failed: {}", due[k]->name(), e.what());
        }
        t_ticking = {};
    };
    const unsigned most = settings_.instanceThreads ? settings_.instanceThreads : std::max(1u, std::thread::hardware_concurrency());
    const unsigned threads = static_cast<unsigned>(std::min<size_t>(most, due.size()));
    if (threads <= 1) {
        for (size_t k = 0; k < due.size(); ++k) job(k);
        tickThreads_ = 1;
    } else {
        // as many workers as the settings allow (some sit a batch out while there are fewer instances)
        if (!workers_) workers_ = std::make_unique<Workers>(most - 1);
        workers_->run(due.size(), job);
        tickThreads_ = threads;
    }
    // What the instances asked of the process, instance by instance.
    ME_PROFILE_SCOPE("Map instances: requests");
    for (auto& queue : deferred_) {
        for (auto& request : queue) request();
        queue.clear();
    }
}

// ---------------------------------------------------------------- connections

ServerHost::Connection* ServerHost::connectionOf(ClientId id) {
    auto it = clientConnections_.find(id);
    if (it == clientConnections_.end()) return nullptr;
    auto c = connections_.find(it->second);
    return c == connections_.end() ? nullptr : &c->second;
}

void ServerHost::send(ClientId client, Channel channel, std::span<const uint8_t> data) {
    if (auto* later = deferred()) {
        later->push_back([this, client, channel, bytes = std::vector<uint8_t>(data.begin(), data.end())] { send(client, channel, bytes); });
        return;
    }
    if (Connection* c = connectionOf(client)) transport_.send(c->connection, channel, data);
}

void ServerHost::handleEvent(NetEvent& ev) {
    switch (ev.type) {
        case NetEvent::Type::Connected: {
            if (connections_.size() >= settings_.maxClients) {
                transport_.disconnect(ev.connection);
                return;
            }
            Connection c;
            c.id = nextClientId_++;
            c.connection = ev.connection;
            clientConnections_[c.id] = ev.connection;
            connections_.emplace(ev.connection, std::move(c));
            break;
        }
        case NetEvent::Type::Disconnected: dropClient(ev.connection); break;
        case NetEvent::Type::Message: {
            auto it = connections_.find(ev.connection);
            if (it != connections_.end()) handleMessage(it->second, ev.channel, ev.data);
            break;
        }
    }
}

void ServerHost::dropClient(ConnectionId connection) {
    auto it = connections_.find(connection);
    if (it == connections_.end()) return;
    const ClientId id = it->second.id;
    const MapInstanceId where = it->second.instance;
    const bool inTransit = it->second.inTransit;
    connections_.erase(it);
    clientConnections_.erase(id);
    if (MapInstance* i = inTransit ? nullptr : instance(where)) i->removeMember(id);
    if (process_) process_->onClientDisconnected(id);
}

void ServerHost::handleMessage(Connection& c, Channel ch, std::span<const uint8_t> data) {
    BitReader r(data);
    // Unreliable messages start with the map epoch: what the client sent for an older map is dropped.
    if (ch == Channel::Unreliable &&
        (static_cast<Msg>(r.readU8()) != Msg::Epoch || static_cast<uint32_t>(r.readVarUInt()) != c.epoch || !r.ok()))
        return;
    while (r.ok()) {
        auto type = static_cast<Msg>(r.readU8());
        if (!r.ok() || type == Msg::End) return;

        if (!c.welcomed && type != Msg::Hello) return;  // nothing is accepted before the handshake
        if (type == Msg::Ready) {
            const uint32_t epoch = static_cast<uint32_t>(r.readVarUInt());
            if (!r.ok()) return;
            if (epoch == c.epoch && c.inTransit) {
                arrive(c);
                return;  // game code may have kicked or moved the player
            }
            continue;
        }
        // Between instances (loading a map): RPCs meant for the old map are dropped, unreliable data too.
        MapInstance* in = type == Msg::Hello || c.inTransit ? nullptr : instance(c.instance);
        if (!in && type != Msg::Hello && type != Msg::RpcToServer) return;

        switch (type) {
            case Msg::Hello: {
                uint32_t version = r.readU32();
                uint64_t hash = r.readBits(64);
                if (!r.ok() || c.welcomed) return;
                if (version != proto::kVersion || hash != schemaHash_) {
                    kick(c.id, version != proto::kVersion ? "protocol version mismatch"
                                                          : "game data mismatch (client and server built from different code)");
                    return;
                }
                // New players go to the default map (by its policy), or the first instance without maps.
                const MapDefinition* start = maps_ ? maps_->defaultMap() : nullptr;
                MapInstance* target = joinPlacement_ ? joinPlacement_(c.id, c.connection) : nullptr;
                if (!target) target = start ? placeFor(start->name, c.id) : maps_ ? nullptr : defaultInstance();
                if (!target) {
                    kick(c.id, "the server has no map running");
                    return;
                }
                c.welcomed = true;
                BitWriter w;
                proto::writeMsg(w, Msg::Welcome);
                w.writeVarUInt(c.id);
                w.writeVarUInt(settings_.tickRate);
                proto::writeMsg(w, Msg::End);
                transport_.send(c.connection, Channel::Reliable, w.bytes());
                const ClientId joined = c.id;
                if (process_) process_->onClientConnected(joined);  // global game code first
                if (connectionOf(joined)) transferTo(joined, target->id());  // the client loads the map, then the player joins (Ready)
                return;
            }
            case Msg::Ack: {
                Tick newest = r.readU32();
                uint32_t bits = r.readU32();
                if (!r.ok()) return;
                in->handleAck(c.id, newest, bits);
                break;
            }
            case Msg::Input: {
                in->handleInput(c.id, r);
                if (!r.ok()) return;
                break;
            }
            case Msg::RpcToServer: {
                RpcId id = r.readU32();
                auto payload = r.readBlob(64 * 1024);
                if (!r.ok()) return;
                const RpcDesc* desc = rpcs_.find(id);
                if (!desc || desc->direction != RpcDirection::ToServer) {
                    logWarn("client {} sent unknown/invalid rpc {:#x}", c.id, id);
                    return;
                }
                const ClientId from = c.id;
                if (process_) {
                    process_->onRpc(from, id, payload);  // global game code (chat, parties) hears every RPC
                    if (!connectionOf(from)) return;      // ...and may have kicked the player
                    in = c.inTransit ? nullptr : instance(c.instance);  // ...or moved it
                }
                if (!in) break;
                in->handleRpc(from, id, payload);
                // The handler may have kicked this client, which invalidates `c`.
                if (!connectionOf(from)) return;
                break;
            }
            default:
                logWarn("client {} sent unexpected message type {} on {} channel", c.id, static_cast<int>(type),
                        ch == Channel::Reliable ? "reliable" : "unreliable");
                return;
        }
    }
}

std::vector<ClientId> ServerHost::clients() const {
    std::vector<ClientId> out;
    for (const auto& [conn, c] : connections_)
        if (c.welcomed) out.push_back(c.id);
    std::sort(out.begin(), out.end());
    return out;
}

void ServerHost::kick(ClientId client, std::string_view reason) {
    if (auto* later = deferred()) {
        later->push_back([this, client, why = std::string(reason)] { kick(client, why); });
        return;
    }
    Connection* c = connectionOf(client);
    if (!c) return;
    logInfo("kicking client {}: {}", client, reason);
    BitWriter w;
    proto::writeMsg(w, Msg::Reject);
    w.writeString(reason);
    proto::writeMsg(w, Msg::End);
    transport_.send(c->connection, Channel::Reliable, w.bytes());
    transport_.disconnect(c->connection);  // a Disconnected event follows and cleans up
}

}  // namespace me
