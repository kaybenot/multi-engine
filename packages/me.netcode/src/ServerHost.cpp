#include "me/replication/ServerHost.h"
#include "me/runtime/SaveGames.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <format>
#include <mutex>
#include <thread>

#include "me/assets/Scene.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/Performance.h"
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

std::vector<std::function<void()>>* ServerHost::deferred() { return t_ticking.host == this ? t_ticking.queue : nullptr; }

uint64_t combinedSchemaHash(const ComponentRegistry& components, const RpcRegistry& rpcs) {
    return hashCombine(components.schemaHash(), rpcs.schemaHash());
}

ServerHost::ServerHost(ITransport& transport, const ComponentRegistry& components, const RpcRegistry& rpcs, ServerSettings settings)
    : transport_(transport), components_(components), rpcs_(rpcs), settings_(settings), processWorld_(components) {
    schemaHash_ = combinedSchemaHash(components, rpcs);
    setSaveGameSchema(components.schemaHash());  // what saved games of this game look like
    if (settings_.tickRate == 0) settings_.tickRate = 20;
}

ServerHost::~ServerHost() {
    // First: verifications still running elsewhere must not reach a server that is going away.
    authenticator_.reset();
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

MapInstance& ServerHost::createInstance(MapInstanceId id, std::string map, uint64_t group, const nlohmann::json* restored) {
    instances_.push_back(std::make_unique<MapInstance>(*this, id, std::move(map), components_, settings_));
    MapInstance& instance = *instances_.back();
    slots_[instance.id()].group = group;
    instance.setRestoredWorld(restored);  // a loaded saved game: the setup loads this instead of the map's scenes
    instance.setStartBudget(restored ? 0.0 : startBudget_);
    if (setup_) setup_(instance);
    instance.setRestoredWorld(nullptr);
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

bool ServerHost::starting() const {
    return std::any_of(instances_.begin(), instances_.end(), [](const auto& i) { return !i->started(); });
}

void ServerHost::continueStarts() {
    for (const auto& i : instances_)
        if (!i->started()) i->start();
}

void ServerHost::finishStarts() {
    for (const auto& i : instances_) {
        i->setStartBudget(0.0);
        if (!i->started()) i->start();
    }
}

MapInstance* ServerHost::placeFor(std::string_view map, ClientId client, uint64_t group) {
    const MapDefinition* def = maps_ ? maps_->find(map) : nullptr;
    if (maps_ && !def) return nullptr;
    if (MapInstance* open = findPlace(map, client, group)) return open;
    if (def && def->policy == InstancingPolicy::Manual) return nullptr;  // only game code / the editor opens these
    return &createInstance(std::string(map), group);
}

// group: the one a new instance would belong to.
MapInstance* ServerHost::findPlace(std::string_view map, ClientId client, uint64_t& group) {
    const MapDefinition* def = maps_ ? maps_->find(map) : nullptr;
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
    if (policy == InstancingPolicy::Shared) group = 0;
    if (policy == InstancingPolicy::Channels) group = 0;
    return nullptr;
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
        if (!i->started()) continue;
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
    std::erase_if(travellers_, [&](const Traveller& t) { return t.client == client; });  // elsewhere after all
    const Connection* c = connectionOf(client);
    const MapDefinition* def = maps_ ? maps_->find(map) : nullptr;
    if (!c || !c->welcomed || (maps_ && !def)) return false;
    uint64_t owner = group;
    if (mapReady_ && !findPlace(map, client, owner) && !(def && def->policy == InstancingPolicy::Manual) && !mapReady_(client, std::string(map))) {
        travellers_.push_back({client, std::string(map), group, kNoMapInstance, std::move(spawn)});
        return true;
    }
    MapInstance* to = placeFor(map, client, group);
    return to && transferToNow(client, to->id(), std::move(spawn));
}

// Who could not go yet, in the order they asked.
void ServerHost::moveTravellers() {
    for (Traveller& t : std::exchange(travellers_, {})) {
        if (!connectionOf(t.client)) continue;
        const bool gone = t.instance != kNoMapInstance ? !transferToNow(t.client, t.instance, std::move(t.spawn))
                                                       : !transferNow(t.client, t.map, t.group, std::move(t.spawn));
        if (gone) logWarn("player {} could not go to {}: no instance to go to", t.client, t.map.empty() ? std::to_string(t.instance) : "map " + t.map);
    }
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
    std::erase_if(travellers_, [&](const Traveller& t) { return t.client == client; });
    if (!to->started()) {
        travellers_.push_back({client, {}, 0, target, std::move(spawn)});
        return true;
    }
    // Out of the old instance, with its entity.
    if (MapInstance* from = c->inTransit ? nullptr : instance(c->instance); from && from->hasMember(client)) {
        const EntityId entity = from->viewerOf(client);
        from->depart(client);  // game code sees the entity one last time
        World& w = from->world();
        if (entity != kInvalidEntity && w.alive(entity) && w.owner(entity) == client) {
            std::vector<EntityId> parts;  // what hangs on it (a weapon, a shield) goes along
            c->carried = scene::saveEntityTree(w, entity, &parts);
            for (EntityId p : parts) w.destroy(p);
            w.destroy(entity);
        }
    }
    c->spawn = std::move(spawn);
    sendChangeMap(*c, *to);
    return true;
}

void ServerHost::sendChangeMap(Connection& c, MapInstance& to) {
    c.instance = to.id();
    c.inTransit = true;
    ++c.epoch;
    const MapDefinition* def = maps_ ? maps_->find(to.map()) : nullptr;
    BitWriter w;
    proto::writeMsg(w, Msg::ChangeMap);
    w.writeVarUInt(c.epoch);
    w.writeString(to.map());
    w.writeBits(def ? def->id : 0, 64);
    w.writeVarUInt(to.id());
    w.writeU32(to.currentTick());
    proto::writeMsg(w, Msg::End);
    transport_.send(c.connection, Channel::Reliable, w.bytes());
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
    if (c.restoring) {  // into a loaded saved game: their entity is already there
        c.restoring = false;
        c.carried = nullptr;
        restorePlayer(c, *to);
        return;
    }
    if (first) {
        to->addMember(c.id);  // game code spawns the player's entity
        return;
    }
    EntityId entity = kInvalidEntity;
    if (!c.carried.is_null()) {
        World& w = to->world();
        // new ids in this world; the attached parts are pointed at the new root
        const std::vector<EntityId> created = scene::loadPrefabEntities(w, c.carried);
        entity = created.empty() ? kInvalidEntity : created.front();
        c.carried = nullptr;
        if (entity != kInvalidEntity) {
            w.setOwner(entity, c.id);
            const MapDefinition* def = maps_ ? maps_->find(to->map()) : nullptr;
            const SpawnPoint* point = def ? def->spawnPoint(c.spawn) : nullptr;
            if (auto* t = static_cast<Transform*>(w.get(components_.idOf(kTransformName), entity)); t && point) {
                t->position = point->position;
                t->rotation = quatFromYawPitchRoll(point->yaw);
            }
        }
    }
    to->arrive(c.id, entity);
}

bool ServerHost::transportStats(ClientId client, TransportStats& out) const {
    auto it = clientConnections_.find(client);
    return it != clientConnections_.end() && transport_.stats(it->second, out);
}

uint32_t ServerHost::snapshotBudget(ClientId client, uint32_t fallback) const {
    if (!connectionBudget_) return fallback;
    const ConnectionId connection = connectionOfClient(client);
    return connection ? connectionBudget_(connection, fallback) : fallback;
}

ConnectionId ServerHost::connectionOfClient(ClientId client) const {
    auto it = clientConnections_.find(client);
    return it == clientConnections_.end() ? 0 : it->second;
}

bool ServerHost::isHost(ClientId client) const {
    if (!local_ || client == kNoClient) return false;
    if (client == leavingHost_) return true;
    auto c = connections_.find(connectionOfClient(client));
    return c != connections_.end() && c->second.host;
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
    const auto tickStart = std::chrono::steady_clock::now();
    struct Report {  // on every path out
        ServerHost& host;
        std::chrono::steady_clock::time_point start;
        ~Report() { host.reportPerformance(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()); }
    } report{*this, tickStart};
    {
        ME_PROFILE_SCOPE("Network: receive");
        transport_.update();
        NetEvent ev;
        while (transport_.poll(ev)) handleEvent(ev);
    }
    {
        ME_PROFILE_SCOPE("Network: handshakes");
        applyAuthDecisions();
        expireHandshakes();
    }
    runJobs();  // saved games read meanwhile are loaded here, between ticks
    {
        ME_PROFILE_SCOPE("Map instances: start");
        continueStarts();
        if (!travellers_.empty()) moveTravellers();
    }
    if (paused_ || held_) {
        // Paused (or held): the world stands still. What handlers did meanwhile (events, messages) still goes out,
        // and code waiting after an await may go on.
        if (process_) process_->onIdle();
        for (const auto& i : instances_)
            if (i->started()) i->idle();
        processWorld_.events().dispatch();
        processWorld_.events().endFrame();
        for (const auto& i : instances_) i->flushMessages();
        ME_PROFILE_SCOPE("Network: send");
        transport_.flush();
        return;
    }
    if (process_) {
        ME_PROFILE_SCOPE("Gameplay (global)");
        processWorld_.events().dispatch();  // what connect / RPC handlers emitted
        process_->onTick(tickInterval() * timeScale_);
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
    // (players: the performance statistic ServerPlayers, reportPerformance)
}

void ServerHost::reportPerformance(double tickMs) {
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    uint64_t bytes = 0;
    size_t entities = 0;
    for (const auto& i : instances_) {
        bytes += i->stats().reliableBytes + i->stats().unreliableBytes;
        entities += i->world().entityCount();
    }
    uint32_t players = 0;
    for (const auto& [connection, c] : connections_) players += c.welcomed && !c.rejected ? 1 : 0;
    PerfWindow& w = perfWindow_;
    if (w.start < 0) {
        w.start = now;
        w.bytes = bytes;
    }
    ++w.ticks;
    if (const double span = now - w.start; span >= 1.0) {
        w.tickRate = static_cast<float>(w.ticks / span);
        w.bytesPerClient = players ? static_cast<float>(static_cast<double>(bytes - std::min(bytes, w.bytes)) / span / players) : 0.0f;
        w.start = now;
        w.ticks = 0;
        w.bytes = bytes;
    }
    perf::set(perf::Stat::ServerTickTime, tickMs);
    perf::set(perf::Stat::ServerTickRate, w.tickRate);
    perf::set(perf::Stat::ServerTargetRate, settings_.tickRate);
    perf::set(perf::Stat::ServerEntities, static_cast<double>(entities));
    perf::set(perf::Stat::ServerPlayers, players);
    perf::set(perf::Stat::ServerBytesPerClient, w.bytesPerClient);
    // the players the game chose get them too (a small reliable message)
    for (auto& [connection, c] : connections_) {
        if (c.statsInterval <= 0 || !c.welcomed || c.rejected || now < c.statsNext) continue;
        c.statsNext = now + c.statsInterval;
        BitWriter msg;
        proto::writeMsg(msg, Msg::ServerStats);
        msg.writeFloat(static_cast<float>(tickMs));
        msg.writeFloat(w.tickRate);
        msg.writeFloat(static_cast<float>(settings_.tickRate));
        msg.writeU32(static_cast<uint32_t>(entities));
        msg.writeU32(players);
        msg.writeFloat(w.bytesPerClient);
        proto::writeMsg(msg, Msg::End);
        transport_.send(connection, Channel::Reliable, msg.bytes());
    }
}

void ServerHost::sendServerStats(ClientId client, float interval) {
    if (Connection* c = connectionOf(client)) {
        c->statsInterval = std::max(interval, 0.0f) > 0 ? std::max(interval, 0.1f) : 0.0f;  // at most 10 a second
        c->statsNext = 0;
    }
}

void ServerHost::tickInstances() {
    // Instances without players tick every emptyTickInterval-th tick (spread over the ticks by id).
    const uint32_t every = std::max<uint32_t>(settings_.emptyTickInterval, 1);
    std::vector<MapInstance*> due;
    for (const auto& i : instances_)
        if (!i->started()) continue;
        else if (every == 1 || !i->clients().empty() || (tick_ + i->id()) % every == 0) due.push_back(i.get());
    deferred_.resize(due.size());
    const std::function<void(size_t)> job = [&](size_t k) {
        t_ticking = {this, &deferred_[k]};
        try {
            const profiling::Scope profileZone(due[k]->profileName());  // the instance's name
            due[k]->tick();
        } catch (const std::exception& e) {
            logError("{}: the tick failed: {}", due[k]->name(), e.what());
        }
        t_ticking = {};
    };
    const unsigned most = settings_.instanceThreads ? settings_.instanceThreads : std::max(1u, std::thread::hardware_concurrency());
    if (most <= 1) {
        for (size_t k = 0; k < due.size(); ++k) job(k);
        tickThreads_ = 1;
    } else {
        // as many workers as the settings allow: threads without an instance to tick help the ones that are
        // ticking with their parallelFor (so even a single instance uses them: navigation agents, ...)
        if (!workers_ || workers_->workers() != most - 1) workers_ = std::make_unique<WorkerPool>(most - 1);
        workers_->run(due.size(), job);
        tickThreads_ = static_cast<unsigned>(std::min<size_t>(most, std::max<size_t>(due.size(), 1)));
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
            // Full, or too many handshakes at once (a flood of connections that never authenticate).
            if (connections_.size() >= settings_.maxClients || pendingConnections() >= std::max<uint32_t>(1, settings_.maxPendingConnections)) {
                BitWriter w;
                proto::writeMsg(w, Msg::Reject);
                w.writeString(reject::kServerFull);
                w.writeString("the server is full");
                w.writeString("");
                proto::writeMsg(w, Msg::End);
                transport_.send(ev.connection, Channel::Reliable, w.bytes());
                transport_.disconnect(ev.connection);
                return;
            }
            Connection c;
            c.id = nextClientId_++;
            c.connection = ev.connection;
            c.since = tick_;
            c.trusted = trusted_ && trusted_(ev.connection);
            c.host = hostConnection_ && hostConnection_(ev.connection);
            c.rpcBudget.reset(settings_.limits.rpcsPerSecond, settings_.limits.rpcBurst);
            c.byteBudget.reset(settings_.limits.bytesPerSecond, settings_.limits.bytesBurst);
            c.strikes.limit = settings_.limits.maxStrikes;
            c.strikes.decay = settings_.limits.strikeDecay;
            clientConnections_[c.id] = ev.connection;
            connections_.emplace(ev.connection, std::move(c));
            break;
        }
        case NetEvent::Type::Disconnected: dropClient(ev.connection); break;
        case NetEvent::Type::Message: {
            auto it = connections_.find(ev.connection);
            if (it == connections_.end() || it->second.rejected) break;
            Connection& c = it->second;
            const ClientId id = c.id;
            if (!c.trusted) {
                // Before Welcome a client sends a Hello and little else: nothing bigger than a credential.
                if (!c.welcomed && ev.data.size() > proto::kMaxCredentialBytes + 4096) {
                    reject(id, reject::kProtocol, "an oversized message before the handshake");
                    break;
                }
                if (!c.byteBudget.take(static_cast<double>(ev.data.size()), limitClock())) {
                    ++c.abuse.messagesDropped;
                    if (!c.warned) logWarn("client {} sends more than {:.0f} bytes a second: messages dropped", id, settings_.limits.bytesPerSecond);
                    c.warned = true;
                    strike(c, ev.channel == Channel::Reliable ? 2.0f : 0.5f, "over its bandwidth limit");
                    break;
                }
            }
            const char* problem = handleMessage(c, ev.channel, ev.data);
            if (problem) {
                if (Connection* still = connectionOf(id); still && !still->rejected) {
                    ++still->abuse.malformed;
                    logWarn("client {}: {}", id, problem);
                    strike(*still, 5.0f, problem);
                }
            }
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
    const bool welcomed = it->second.welcomed;
    // Left while being verified (a refused or timed-out one has its verdict already).
    const bool verifying = it->second.stage == AuthStage::Verifying && !it->second.rejected;
    // Game code still sees who left while it hears about it (saving the player's data by account).
    if (it->second.hasAccount) leaving_.emplace(id, std::move(it->second.account));
    const bool host = it->second.host;
    connections_.erase(it);
    clientConnections_.erase(id);
    if (!welcomed) {  // left during the handshake: the game never heard of it
        if (verifying && authenticator_) authenticator_->cancel(id);
        leaving_.erase(id);
        return;
    }
    if (host) leavingHost_ = id;
    if (MapInstance* i = inTransit ? nullptr : instance(where)) i->removeMember(id);
    if (process_) process_->onClientDisconnected(id);
    leaving_.erase(id);
    leavingHost_ = kNoClient;
    if (authenticator_) authenticator_->ended(id);
}

// ---------------------------------------------------------------- handshake

uint32_t ServerHost::pendingConnections() const {
    uint32_t n = 0;
    for (const auto& [link, c] : connections_)
        if (!c.welcomed && !c.rejected) ++n;
    return n;
}

const PlayerAccount* ServerHost::accountOf(ClientId client) const {
    auto it = clientConnections_.find(client);
    if (it == clientConnections_.end()) {
        auto left = leaving_.find(client);  // during OnPlayerDisconnected
        return left != leaving_.end() ? &left->second : nullptr;
    }
    auto c = connections_.find(it->second);
    return c != connections_.end() && c->second.hasAccount ? &c->second.account : nullptr;
}

void ServerHost::handleHello(Connection& c, BitReader& r) {
    const uint32_t version = r.readU32();
    const uint64_t hash = r.readBits(64);
    if (!r.ok()) return;
    if (c.stage != AuthStage::WaitingHello) {
        reject(c.id, reject::kAuthFailed, "Hello sent twice");
        return;
    }
    // The version first: an older client's Hello ends here (it has no credential).
    if (version != proto::kVersion) {
        reject(c.id, reject::kVersion, std::format("protocol version mismatch (client {}, server {})", version, proto::kVersion));
        return;
    }
    AuthRequest request;
    request.client = c.id;
    request.provider = r.readString(64);
    const std::span<const uint8_t> credential = r.readBlob(proto::kMaxCredentialBytes);
    if (!r.ok()) {
        reject(c.id, reject::kAuthFailed, "malformed Hello");
        return;
    }
    request.credential.assign(credential.begin(), credential.end());
    if (hash != schemaHash_) {
        reject(c.id, reject::kSchema, "game data mismatch (client and server built from different code)");
        return;
    }
    if (!authenticator_) {  // no accounts: everyone is welcome, as before
        AuthDecision open;
        open.accepted = true;
        welcome(c, std::move(open));
        return;
    }
    c.stage = AuthStage::Verifying;
    c.since = tick_;
    authenticator_->begin(request);  // the verdict comes back through completeAuth
}

void ServerHost::completeAuth(ClientId client, AuthDecision decision) {
    std::lock_guard lock(authMutex_);
    authDecisions_.emplace_back(client, std::move(decision));
}

void ServerHost::applyAuthDecisions() {
    std::vector<std::pair<ClientId, AuthDecision>> decisions;
    {
        std::lock_guard lock(authMutex_);
        decisions.swap(authDecisions_);
    }
    for (auto& [client, decision] : decisions) {
        Connection* c = connectionOf(client);
        if (!c || c->stage != AuthStage::Verifying || c->rejected) continue;  // gone, timed out, or a verdict nobody asked for
        if (!decision.accepted) {
            reject(client, decision.code.empty() ? reject::kAuthFailed : decision.code,
                   decision.reason.empty() ? "authentication failed" : decision.reason, decision.details);
            continue;
        }
        welcome(*c, std::move(decision));
    }
}

void ServerHost::expireHandshakes() {
    const auto ticks = [this](float seconds) { return static_cast<Tick>(std::max(1.0f, seconds * static_cast<float>(settings_.tickRate))); };
    std::vector<std::pair<ClientId, AuthStage>> late;
    for (const auto& [link, c] : connections_) {
        if (c.welcomed || c.rejected) continue;
        const Tick limit = ticks(c.stage == AuthStage::Verifying ? settings_.authTimeout : settings_.helloTimeout);
        if (tick_ - c.since >= limit) late.emplace_back(c.id, c.stage);
    }
    for (const auto& [client, stage] : late) {
        if (stage == AuthStage::Verifying && authenticator_) authenticator_->cancel(client);
        reject(client, reject::kAuthTimeout,
               stage == AuthStage::Verifying ? "the credential could not be verified in time" : "no Hello in time");
    }
}

void ServerHost::welcome(Connection& c, AuthDecision decision) {
    // New players go to the default map (by its policy), or the first instance without maps.
    const MapDefinition* start = maps_ ? maps_->defaultMap() : nullptr;
    MapInstance* target = nullptr;
    // A loaded saved game: the player goes back where the save left them (by account).
    if (authenticator_ && decision.accepted) {
        if (auto it = restores_.find(decision.account.accountId); it != restores_.end() && instance(it->second.instance)) {
            target = instance(it->second.instance);
            c.restoring = true;
        }
    }
    if (!target && joinPlacement_) target = joinPlacement_(c.id, c.connection);
    if (!target) target = start ? placeFor(start->name, c.id) : maps_ ? nullptr : defaultInstance();
    if (!target) {
        reject(c.id, reject::kNoMap, "the server has no map running");
        return;
    }
    c.welcomed = true;
    c.stage = AuthStage::Done;
    c.hasAccount = authenticator_ != nullptr;
    if (c.hasAccount) {
        c.account = std::move(decision.account);
        if (c.account.claimsJson.empty()) c.account.claimsJson = "{}";
        logInfo("client {} is {} ({}, {})", c.id, c.account.accountId, c.account.displayName, c.account.provider);
    }
    BitWriter w;
    proto::writeMsg(w, Msg::Welcome);
    w.writeVarUInt(c.id);
    w.writeVarUInt(settings_.tickRate);
    w.writeString(c.account.accountId);
    w.writeString(c.account.displayName);
    w.writeString(c.account.provider);
    w.writeBlob(decision.sessionTicket);
    proto::writeMsg(w, Msg::End);
    transport_.send(c.connection, Channel::Reliable, w.bytes());
    if (paused_ || held_ || timeScale_ != 1.0f) sendSimulationState(c.connection);  // joined a paused (or slowed) game
    const ClientId joined = c.id;
    if (process_) process_->onClientConnected(joined);  // global game code first
    if (connectionOf(joined)) transferTo(joined, target->id());  // the client loads the map, then the player joins (Ready)
}

const char* ServerHost::handleMessage(Connection& c, Channel ch, std::span<const uint8_t> data) {
    BitReader r(data);
    constexpr const char* kMalformed = "malformed message";
    // Unreliable messages start with the map epoch: what the client sent for an older map is dropped.
    if (ch == Channel::Unreliable) {
        if (static_cast<Msg>(r.readU8()) != Msg::Epoch) return kMalformed;
        const uint32_t epoch = static_cast<uint32_t>(r.readVarUInt());
        if (!r.ok()) return kMalformed;
        if (epoch != c.epoch) return nullptr;
    }
    while (true) {
        auto type = static_cast<Msg>(r.readU8());
        if (!r.ok()) return kMalformed;  // every message ends with End
        if (type == Msg::End) return nullptr;

        if (c.rejected) return nullptr;  // on its way out
        switch (type) {
            case Msg::Hello: case Msg::Ack: case Msg::RpcToServer: case Msg::Input: case Msg::Ready: case Msg::PauseRequest:
            case Msg::TimeRequest: case Msg::InputStream: case Msg::ExtensionToServer: case Msg::LoadingState: break;
            default: return "an unexpected message type";
        }
        if (!c.welcomed && type != Msg::Hello) return nullptr;  // nothing is accepted before the handshake
        if (type == Msg::Ready) {
            const uint32_t epoch = static_cast<uint32_t>(r.readVarUInt());
            if (!r.ok()) return kMalformed;
            if (epoch == c.epoch && c.inTransit) {
                arrive(c);
                return nullptr;  // game code may have kicked or moved the player
            }
            continue;
        }
        // Between instances (loading a map): RPCs meant for the old map are dropped, unreliable data too.
        MapInstance* in = type == Msg::Hello || c.inTransit ? nullptr : instance(c.instance);
        if (!in && type != Msg::Hello && type != Msg::RpcToServer && type != Msg::PauseRequest) return nullptr;

        switch (type) {
            case Msg::Hello: {
                if (c.welcomed) return "Hello after the handshake";
                handleHello(c, r);
                return nullptr;  // the rest of the message (if any) was sent before the client was taken
            }
            case Msg::Ack: {
                Tick newest = r.readU32();
                uint32_t bits = r.readU32();
                if (!r.ok()) return kMalformed;
                in->handleAck(c.id, newest, bits);
                break;
            }
            case Msg::Input: {
                in->handleInput(c.id, r);
                if (!r.ok()) return kMalformed;
                break;
            }
            case Msg::TimeRequest: {
                in->handleTimeRequest(c.id, r);
                if (!r.ok()) return kMalformed;
                break;
            }
            case Msg::InputStream: {
                in->handleInputStream(c.id, r);
                if (!r.ok()) return kMalformed;
                break;
            }
            case Msg::LoadingState: {
                in->handleLoadingState(c.id, r);
                if (!r.ok()) return kMalformed;
                break;
            }
            case Msg::ExtensionToServer: {
                const ClientId from = c.id;
                in->handleExtension(from, r);
                if (!connectionOf(from)) return nullptr;  // a handler may have kicked the player
                if (!r.ok()) return kMalformed;
                break;
            }
            case Msg::RpcToServer: {
                RpcId id = r.readU32();
                auto payload = r.readBlob(SIZE_MAX);
                if (!r.ok()) return kMalformed;
                const RpcDesc* desc = rpcs_.find(id);
                if (!desc || desc->direction != RpcDirection::ToServer) return "an unknown RPC, or one not meant for the server";
                const ClientId from = c.id;
                if (!c.trusted && !c.rpcBudget.take(1.0, limitClock())) {
                    ++c.abuse.rpcsDropped;
                    if (!c.warned) logWarn("client {} calls more than {:.0f} RPCs a second: RPCs dropped", from, settings_.limits.rpcsPerSecond);
                    c.warned = true;
                    if (strike(c, 1.0f, "too many RPCs")) return nullptr;
                    continue;
                }
                if (process_) {
                    process_->onRpc(from, id, payload);  // global game code (chat, parties) hears every RPC
                    if (!connectionOf(from)) return nullptr;  // ...and may have kicked the player
                    in = c.inTransit ? nullptr : instance(c.instance);  // ...or moved it
                }
                if (!in) break;
                in->handleRpc(from, id, payload);
                // The handler may have kicked this client, which invalidates `c`.
                if (!connectionOf(from)) return nullptr;
                break;
            }
            case Msg::PauseRequest: {
                const bool pause = r.readU8() != 0;
                if (!r.ok()) return kMalformed;
                const ClientId from = c.id;
                handlePauseRequest(c, pause);
                if (!connectionOf(from)) return nullptr;  // game code may have kicked the player
                break;
            }
            default: return "an unexpected message type";
        }
    }
}

// ---------------------------------------------------------------- pause and time scale

void ServerHost::setPaused(bool paused) {
    if (auto* later = deferred()) {  // asked by an instance's game code: after the tick
        later->push_back([this, paused] { setPaused(paused); });
        return;
    }
    if (paused_ == paused) return;
    paused_ = paused;
    logInfo("server {} at tick {}", paused ? "paused" : "resumed", tick_);
    broadcastSimulationState();
}

void ServerHost::setHeld(bool held) {
    if (held_ == held) return;
    held_ = held;
    broadcastSimulationState();
}

void ServerHost::setTimeScale(float scale) {
    if (!std::isfinite(scale)) return;
    scale = std::clamp(scale, 0.0f, 100.0f);
    if (auto* later = deferred()) {
        later->push_back([this, scale] { setTimeScale(scale); });
        return;
    }
    if (timeScale_ == scale) return;
    timeScale_ = scale;
    broadcastSimulationState();
}

void ServerHost::sendSimulationState(ConnectionId connection) {
    // The tick of the player's own map instance: instances count their own (opened later, ticking slower while empty).
    // 0: in none yet; ChangeMap brings the tick of the one it goes to.
    const auto c = connections_.find(connection);
    const MapInstance* at = c != connections_.end() && !c->second.inTransit ? instance(c->second.instance) : nullptr;
    BitWriter w;
    proto::writeMsg(w, Msg::SimulationState);
    w.writeU8(static_cast<uint8_t>((paused_ ? proto::kSimulationPaused : 0) | (held_ ? proto::kSimulationHeld : 0)));
    w.writeFloat(timeScale_);
    w.writeU32(at ? at->currentTick() : 0);
    proto::writeMsg(w, Msg::End);
    transport_.send(connection, Channel::Reliable, w.bytes());
}

void ServerHost::broadcastSimulationState() {
    for (const auto& [connection, c] : connections_)
        if (c.welcomed && !c.rejected) sendSimulationState(connection);
}

void ServerHost::handlePauseRequest(Connection& c, bool pause) {
    // The game's code decides (global game code: C# GlobalSystem.OnPauseRequested); without an opinion only the
    // host of a local game may: a friend in it, or a player of a dedicated server, would stop the others' game.
    int verdict = process_ ? process_->onPauseRequest(c.id, pause) : -1;
    if (verdict < 0) verdict = isHost(c.id) ? 1 : 0;
    if (verdict == 0) {
        logInfo("client {} asked to {} the server: refused", c.id, pause ? "pause" : "resume");
        if (connectionOf(c.id)) sendSimulationState(c.connection);  // the client sees nothing changed
        return;
    }
    setPaused(pause);
}

std::vector<ClientId> ServerHost::clients() const {
    std::vector<ClientId> out;
    for (const auto& [conn, c] : connections_)
        if (c.welcomed) out.push_back(c.id);
    std::sort(out.begin(), out.end());
    return out;
}

void ServerHost::kick(ClientId client, std::string_view reason) { reject(client, reject::kKicked, reason); }

// ---------------------------------------------------------------- limits (docs/design/network-security.md)

double ServerHost::limitClock() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool ServerHost::strike(Connection& c, float points, const char* why) {
    if (c.trusted || c.rejected) return false;
    const bool limit = c.strikes.add(points, limitClock());
    c.abuse.strikes = static_cast<float>(c.strikes.points);
    if (!limit) return false;
    reject(c.id, reject::kProtocol, std::format("too many invalid or excessive messages (last: {})", why));
    return true;
}

bool ServerHost::abuseStats(ClientId client, AbuseStats& out) const {
    auto it = clientConnections_.find(client);
    if (it == clientConnections_.end()) return false;
    auto c = connections_.find(it->second);
    if (c == connections_.end()) return false;
    out = c->second.abuse;
    out.strikes = static_cast<float>(std::max(0.0, c->second.strikes.points - (limitClock() - c->second.strikes.updated) * c->second.strikes.decay));
    return true;
}

void ServerHost::reject(ClientId client, std::string_view code, std::string_view reason, std::string_view details) {
    if (auto* later = deferred()) {
        later->push_back([this, client, c = std::string(code), why = std::string(reason), more = std::string(details)] { reject(client, c, why, more); });
        return;
    }
    Connection* c = connectionOf(client);
    if (!c || c->rejected) return;
    logInfo("{} client {}: {} ({})", c->welcomed ? "kicking" : "refusing", client, reason, code);
    c->rejected = true;
    BitWriter w;
    proto::writeMsg(w, Msg::Reject);
    w.writeString(code);
    w.writeString(reason);
    w.writeString(details);
    proto::writeMsg(w, Msg::End);
    transport_.send(c->connection, Channel::Reliable, w.bytes());
    transport_.disconnect(c->connection);  // a Disconnected event follows and cleans up
}

}  // namespace me
