#include "me/replication/ServerHost.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/netcode/NetComponents.h"
#include "me/physics/PhysicsComponents.h"
#include "me/replication/Protocol.h"
#include "me/world/Builtins.h"

namespace me {

using proto::Msg;

uint64_t combinedSchemaHash(const ComponentRegistry& components, const RpcRegistry& rpcs) {
    return hashCombine(components.schemaHash(), rpcs.schemaHash());
}

ServerHost::ServerHost(ITransport& transport, const ComponentRegistry& components, const RpcRegistry& rpcs,
                       ServerSettings settings)
    : transport_(transport),
      components_(components),
      rpcs_(rpcs),
      settings_(settings),
      world_(components),
      grid_(settings.gridCellSize),
      simulation_(settings.simulation, settings.interestRadius) {
    transformId_ = components.idOf(kTransformName);
    serverOnlyId_ = components.idOf(kServerOnlyName);
    staticId_ = components.idOf(kStaticName);
    relevanceId_ = components.idOf(kRelevanceName);
    alwaysRelevantId_ = components.idOf(kAlwaysRelevantName);
    // Scene-wide lights matter wherever the player is: replicated like AlwaysRelevant.
    for (size_t i = 0; i < components.count(); ++i)
        if (components.get(static_cast<ComponentId>(i)).alwaysRelevant) globalComponents_.push_back(static_cast<ComponentId>(i));
    characterId_ = components.idOf(kCharacterControllerName);
    schemaHash_ = combinedSchemaHash(components, rpcs);
    if (settings_.tickRate == 0) settings_.tickRate = 20;
    world_.trackStructuralChanges(true);  // interest management follows the world incrementally
    cellWokeEvent_ = world_.events().registerType<CellWoke>(kCellWokeName, {
                                                                  FieldDesc{"CellX", offsetof(CellWoke, cellX), sizeof(int32_t), FieldKind::Int},
                                                                  FieldDesc{"CellZ", offsetof(CellWoke, cellZ), sizeof(int32_t), FieldKind::Int},
                                                                  FieldDesc{"Center", offsetof(CellWoke, center), sizeof(Vec3), FieldKind::Vec3},
                                                                  FieldDesc{"SleptSeconds", offsetof(CellWoke, sleptSeconds), sizeof(float), FieldKind::Float},
                                                              });
}

ServerHost::~ServerHost() {
    listener_.reset();  // gameplay goes first: it may still look at the world / physics
}

void ServerHost::setListener(std::unique_ptr<IServerListener> listener) { listener_ = std::move(listener); }

void ServerHost::start() {
    if (listener_) listener_->onStart();
}

void ServerHost::tick() {
    ME_PROFILE_FRAME("Server");
    {
        ME_PROFILE_SCOPE("Network: receive");
        transport_.update();
        NetEvent ev;
        while (transport_.poll(ev)) handleEvent(ev);
    }
    EventBus& events = world_.events();
    events.dispatch();  // what connect / RPC handlers emitted
    const float dt = tickInterval();
    if (physics_) {
        ME_PROFILE_SCOPE("Physics: sync");
        physics_->sync(world_, dt);  // entities created / moved since the last tick
    }
    {
        ME_PROFILE_SCOPE("Simulation cells");
        updateSimulation();
    }
    {
        ME_PROFILE_SCOPE("Characters");
        moveCharacters();
    }
    if (listener_) {
        ME_PROFILE_SCOPE("Gameplay (server)");
        listener_->onTick(dt);
    }
    for (const auto& system : systems_) {
        ME_PROFILE_SCOPE("Package systems (server)");
        system->update(world_, dt);
    }
    if (events.pending()) {
        ME_PROFILE_SCOPE("Events");
        events.dispatch();  // before physics and replication see the world
    }
    if (physics_) {
        ME_PROFILE_SCOPE("Physics: step");
        physics_->sync(world_, dt);  // ...and what gameplay just changed
        physics_->step(world_, dt);
    }
    ME_PROFILE_COUNTER("Server events", events.emittedThisFrame());
    {
        ME_PROFILE_SCOPE("Events");
        events.endFrame();  // delivers what physics emitted; events older than a tick are dropped
    }
    ++tick_;
    {
        ME_PROFILE_SCOPE("Replication");
        replicate();
    }
    {
        ME_PROFILE_SCOPE("Network: send");
        transport_.flush();
    }
    ME_PROFILE_COUNTER("Server entities", world_.entityCount());
    ME_PROFILE_COUNTER("Clients", clients_.size());
}

// ---------------------------------------------------------------- characters

void ServerHost::handleInput(Client& c, BitReader& r) {
    int count = r.readU8();
    uint32_t first = r.readU32();
    if (!r.ok() || count > proto::kMaxCommandsPerMessage) {
        r.fail();
        return;
    }
    for (int i = 0; i < count; ++i) {
        proto::MoveCommand cmd;
        cmd.sequence = first + static_cast<uint32_t>(i);
        cmd.x = static_cast<int8_t>(r.readU8());
        cmd.z = static_cast<int8_t>(r.readU8());
        cmd.buttons = r.readU8();
        if (!r.ok()) return;
        if (cmd.sequence <= c.lastQueuedCommand) continue;  // already have it (commands are sent several times)
        c.lastQueuedCommand = cmd.sequence;
        c.commands.push_back(cmd);
    }
    // A client cannot bank commands to move faster later: keep only the newest ones.
    while (c.commands.size() > 32) c.commands.pop_front();
}

EntityId ServerHost::controlledCharacter(const Client& c) {
    if (!physics_ || characterId_ == kInvalidComponent || c.viewer == kInvalidEntity) return kInvalidEntity;
    if (world_.owner(c.viewer) != c.id || !world_.has(characterId_, c.viewer) || !physics_->hasCharacter(c.viewer)) return kInvalidEntity;
    return c.viewer;
}

void ServerHost::moveCharacters() {
    if (!physics_ || characterId_ == kInvalidComponent) return;
    const float tickDt = tickInterval();
    // Players: their commands, at most as many per tick as real time allows (+ a little slack
    // for jitter). Extra ones wait for the next tick, so a hacked client cannot run faster.
    const size_t perTick = static_cast<size_t>(std::ceil(kCommandRate * tickDt)) + 2;
    std::vector<EntityId> playerControlled;
    for (auto& [conn, c] : clients_) {
        if (!c.welcomed) continue;
        EntityId e = controlledCharacter(c);
        if (e == kInvalidEntity) {
            c.commands.clear();
            continue;
        }
        playerControlled.push_back(e);
        for (size_t n = 0; n < perTick && !c.commands.empty(); ++n) {
            proto::MoveCommand cmd = c.commands.front();
            c.commands.pop_front();
            const auto* cc = static_cast<const CharacterController*>(world_.get(characterId_, e));
            MoveIntent intent{proto::axisValue(cmd.x), proto::axisValue(cmd.z), (cmd.buttons & proto::kButtonJump) != 0};
            CharacterState state = physics_->moveCharacter(e, *cc, intent, kCommandDt);
            physics_->writeCharacter(world_, e, state, Vec3{intent.x, 0.0f, intent.z});
            c.lastProcessedCommand = cmd.sequence;
        }
        // Where the character is after the last command: the client compares it with its prediction.
        CharacterState s = physics_->characterState(e);
        BitWriter& w = c.unreliableRpcs;
        proto::writeMsg(w, Msg::CharacterAck);
        w.writeVarUInt(e);
        w.writeU32(c.lastProcessedCommand);
        for (float v : {s.position.x, s.position.y, s.position.z, s.velocity.x, s.velocity.y, s.velocity.z, s.yaw}) w.writeFloat(v);
        w.writeBool(s.grounded);
    }

    // Everything else with a CharacterController (NPCs): one step per tick towards `move`, while
    // their cell is awake (nobody near: they stand still).
    std::vector<EntityId> npcs(world_.entitiesWith(characterId_).begin(), world_.entitiesWith(characterId_).end());
    for (EntityId e : npcs) {
        if (std::find(playerControlled.begin(), playerControlled.end(), e) != playerControlled.end() || !physics_->hasCharacter(e)) continue;
        if (const auto* t = static_cast<const Transform*>(world_.get(transformId_, e)); t && !simulation_.awake(t->position)) continue;
        const auto* cc = static_cast<const CharacterController*>(world_.get(characterId_, e));
        Vec3 move = cc->move;
        CharacterState state = physics_->moveCharacter(e, *cc, MoveIntent{move.x, move.z, false}, tickDt);
        physics_->writeCharacter(world_, e, state, move);
    }
}

void ServerHost::updateSimulation() {
    viewerPositions_.clear();
    for (const auto& [conn, c] : clients_)
        if (c.welcomed)
            if (const auto* t = static_cast<const Transform*>(world_.get(transformId_, c.viewer))) viewerPositions_.push_back(t->position);
    simulation_.update(viewerPositions_, time());
    if (cellWokeEvent_ >= 0)
        for (const CellWoke& woke : simulation_.woke()) world_.events().emit(static_cast<uint32_t>(cellWokeEvent_), &woke, "Simulation cells");
}

// ---------------------------------------------------------------- connections & input

ServerHost::Client* ServerHost::clientById(ClientId id) {
    auto it = clientConnections_.find(id);
    if (it == clientConnections_.end()) return nullptr;
    auto c = clients_.find(it->second);
    return c == clients_.end() ? nullptr : &c->second;
}

void ServerHost::handleEvent(NetEvent& ev) {
    switch (ev.type) {
        case NetEvent::Type::Connected: {
            if (clients_.size() >= settings_.maxClients) {
                transport_.disconnect(ev.connection);
                return;
            }
            Client c;
            c.id = nextClientId_++;
            c.connection = ev.connection;
            clientConnections_[c.id] = ev.connection;
            clients_.emplace(ev.connection, std::move(c));
            break;
        }
        case NetEvent::Type::Disconnected: dropClient(ev.connection); break;
        case NetEvent::Type::Message: {
            auto it = clients_.find(ev.connection);
            if (it != clients_.end()) handleMessage(it->second, ev.channel, ev.data);
            break;
        }
    }
}

void ServerHost::dropClient(ConnectionId connection) {
    auto it = clients_.find(connection);
    if (it == clients_.end()) return;
    ClientId id = it->second.id;
    bool welcomed = it->second.welcomed;
    clients_.erase(it);
    clientConnections_.erase(id);
    if (welcomed && listener_) listener_->onClientDisconnected(id);
}

void ServerHost::handleMessage(Client& c, Channel ch, std::span<const uint8_t> data) {
    BitReader r(data);
    while (r.ok()) {
        auto type = static_cast<Msg>(r.readU8());
        if (!r.ok() || type == Msg::End) return;

        if (!c.welcomed && type != Msg::Hello) return;  // nothing is accepted before the handshake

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
                c.welcomed = true;
                BitWriter w;
                proto::writeMsg(w, Msg::Welcome);
                w.writeVarUInt(c.id);
                w.writeVarUInt(settings_.tickRate);
                w.writeU32(tick_);
                proto::writeMsg(w, Msg::End);
                transport_.send(c.connection, Channel::Reliable, w.bytes());
                if (listener_) listener_->onClientConnected(c.id);
                return;  // the listener may have kicked or modified clients_
            }
            case Msg::Ack: {
                Tick newest = r.readU32();
                uint32_t bits = r.readU32();
                if (!r.ok()) return;
                handleAck(c, newest, bits);
                break;
            }
            case Msg::Input: {
                handleInput(c, r);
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
                ClientId from = c.id;
                if (listener_) listener_->onRpc(from, id, payload);
                // The handler may have kicked this client, which invalidates `c`.
                if (!clientById(from)) return;
                break;
            }
            default:
                logWarn("client {} sent unexpected message type {} on {} channel", c.id, static_cast<int>(type),
                        ch == Channel::Reliable ? "reliable" : "unreliable");
                return;
        }
    }
}

void ServerHost::handleAck(Client& c, Tick newest, uint32_t bits) {
    if (newest > tick_) return;  // acks for the future are bogus
    // Oldest first, so newer data always wins.
    for (int i = 32; i >= 1; --i) {
        if ((bits & (1u << (i - 1))) && newest >= static_cast<Tick>(i)) applyAck(c, newest - static_cast<Tick>(i));
    }
    applyAck(c, newest);
}

void ServerHost::applyAck(Client& c, Tick tick) {
    SentSnapshot& snap = c.history[tick % kSnapshotHistory];
    if (snap.tick != tick || snap.acked) return;
    snap.acked = true;
    for (const SentEntry& entry : snap.entries) {
        auto view = c.known.find(entry.entity);
        if (view == c.known.end() || tick < view->second.spawnTick) continue;  // entity was re-spawned since
        auto shadow = view->second.comps.find(entry.component);
        if (shadow == view->second.comps.end() || tick <= shadow->second.ackedTick) continue;
        proto::copyFields(components_.get(entry.component), shadow->second.acked.data(), entry.values.data(), entry.mask);
        shadow->second.ackedTick = tick;
    }
    snap.entries.clear();
}

// ---------------------------------------------------------------- gameplay API

void ServerHost::setViewer(ClientId client, EntityId entity) {
    if (Client* c = clientById(client)) c->viewer = entity;
}

EntityId ServerHost::viewerOf(ClientId client) const {
    auto it = clientConnections_.find(client);
    if (it == clientConnections_.end()) return kInvalidEntity;
    auto c = clients_.find(it->second);
    return c == clients_.end() ? kInvalidEntity : c->second.viewer;
}

std::vector<ClientId> ServerHost::clients() const {
    std::vector<ClientId> out;
    for (const auto& [conn, c] : clients_)
        if (c.welcomed) out.push_back(c.id);
    std::sort(out.begin(), out.end());
    return out;
}

bool ServerHost::knows(ClientId client, EntityId entity) const {
    auto it = clientConnections_.find(client);
    if (it == clientConnections_.end()) return false;
    auto c = clients_.find(it->second);
    return c != clients_.end() && c->second.known.count(entity) != 0;
}

void ServerHost::queueRpc(Client& c, RpcId id, std::span<const uint8_t> payload, bool reliable) {
    BitWriter& w = reliable ? c.reliableRpcs : c.unreliableRpcs;
    proto::writeMsg(w, Msg::RpcToClient);
    w.writeU32(id);
    w.writeBlob(payload);
}

void ServerHost::sendRpc(ClientId client, RpcId id, std::span<const uint8_t> payload, bool reliable) {
    if (Client* c = clientById(client); c && c->welcomed) queueRpc(*c, id, payload, reliable);
}

void ServerHost::sendRpcNearby(EntityId center, RpcId id, std::span<const uint8_t> payload, bool reliable) {
    for (auto& [conn, c] : clients_)
        if (c.welcomed && (c.known.count(center) || c.viewer == center)) queueRpc(c, id, payload, reliable);
}

void ServerHost::broadcastRpc(RpcId id, std::span<const uint8_t> payload, bool reliable) {
    for (auto& [conn, c] : clients_)
        if (c.welcomed) queueRpc(c, id, payload, reliable);
}

void ServerHost::kick(ClientId client, std::string_view reason) {
    Client* c = clientById(client);
    if (!c) return;
    logInfo("kicking client {}: {}", client, reason);
    BitWriter w;
    proto::writeMsg(w, Msg::Reject);
    w.writeString(reason);
    proto::writeMsg(w, Msg::End);
    transport_.send(c->connection, Channel::Reliable, w.bytes());
    transport_.disconnect(c->connection);  // a Disconnected event follows and cleans up
}

// ---------------------------------------------------------------- replication

uint64_t ServerHost::replicatedMask(const ComponentDesc& desc, bool isOwner) const {
    return desc.unreliableMask | desc.reliableMask | (isOwner ? desc.ownerOnlyMask : 0);
}

void ServerHost::writeComponentFull(BitWriter& w, const ComponentDesc& desc, const uint8_t* data, bool isOwner) {
    uint64_t mask = replicatedMask(desc, isOwner);
    w.writeVarUInt(desc.id);
    proto::writeMask(w, desc, mask);
    proto::writeFields(w, desc, data, mask);
}

void ServerHost::writeSpawn(BitWriter& w, Client& c, EntityId e) {
    const bool isOwner = world_.owner(e) == c.id;
    EntityView& view = c.known[e];
    view = EntityView{};
    view.spawnTick = tick_;
    view.isOwner = isOwner;

    const auto* comps = world_.componentsOf(e);
    uint32_t count = 0;
    for (ComponentId id : *comps)
        if (components_.get(id).replicated()) ++count;

    proto::writeMsg(w, Msg::Spawn);
    w.writeVarUInt(e);
    w.writeU32(tick_);
    w.writeBool(isOwner);
    w.writeVarUInt(count);
    for (ComponentId id : *comps) {
        const ComponentDesc& desc = components_.get(id);
        if (!desc.replicated()) continue;
        const auto* data = static_cast<const uint8_t*>(world_.get(id, e));
        writeComponentFull(w, desc, data, isOwner);
        CompShadow& shadow = view.comps[id];
        shadow.acked.assign(data, data + desc.size);
        shadow.reliableSent.assign(data, data + desc.size);
        shadow.ackedTick = tick_;
    }
}

void ServerHost::reclassify(EntityId e) {
    // Replicated at all? (ServerOnly never leaves the server, every client has its own Static copy.)
    bool replicated = false;
    if (const auto* comps = world_.componentsOf(e);
        comps && !(serverOnlyId_ != kInvalidComponent && world_.has(serverOnlyId_, e)) && !(staticId_ != kInvalidComponent && world_.has(staticId_, e)))
        for (ComponentId id : *comps)
            if (components_.get(id).replicated()) {
                replicated = true;
                break;
            }

    auto it = tracked_.find(e);
    if (it != tracked_.end()) {  // forget where it was
        const Tracked& old = it->second;
        if (old.placement == Placement::Grid) grid_.remove(e);
        else if (old.placement == Placement::Wide) wide_.erase(e);
        else globals_.erase(e);
        if (old.owner != kNoClient)
            if (auto o = owned_.find(old.owner); o != owned_.end() && o->second.erase(e) && o->second.empty()) owned_.erase(o);
        if (!replicated) tracked_.erase(it);
    }
    if (!replicated) return;

    Tracked& now = tracked_[e];
    now.owner = world_.owner(e);
    const auto* relevance = relevanceId_ != kInvalidComponent ? static_cast<const Relevance*>(world_.get(relevanceId_, e)) : nullptr;
    now.radius = relevance ? std::max(relevance->radius, 0.0f) : 0.0f;
    const auto* t = static_cast<const Transform*>(world_.get(transformId_, e));
    bool global = alwaysRelevantId_ != kInvalidComponent && world_.has(alwaysRelevantId_, e);
    for (size_t g = 0; !global && g < globalComponents_.size(); ++g) global = world_.has(globalComponents_[g], e);
    if (!t || global) {
        now.placement = Placement::Global;
        globals_.insert(e);
    } else if (now.radius > settings_.interestRadius) {
        now.placement = Placement::Wide;  // checked against every client: a grid query that big would cost everyone
        wide_.insert(e);
    } else {
        now.placement = Placement::Grid;
        grid_.update(e, t->position, now.radius);
    }
    if (now.owner != kNoClient) owned_[now.owner].insert(e);
}

void ServerHost::syncInterest() {
    // Entities created / destroyed, components added / removed, owners changed.
    for (EntityId e : world_.takeStructuralChanges()) reclassify(e);
    // Relevance radii are plain fields: game code may change them any time.
    if (relevanceId_ != kInvalidComponent) {
        std::vector<EntityId> changed;
        world_.forEachWith(relevanceId_, [&](EntityId e, const void* data) {
            auto it = tracked_.find(e);
            if (it != tracked_.end() && std::max(static_cast<const Relevance*>(data)->radius, 0.0f) != it->second.radius) changed.push_back(e);
        });
        for (EntityId e : changed) reclassify(e);
    }
    // Positions: an entity changes its grid cell only when it crossed a cell border.
    world_.forEachWith(transformId_, [&](EntityId e, const void* data) {
        if (grid_.contains(e)) {
            auto it = tracked_.find(e);
            grid_.update(e, static_cast<const Transform*>(data)->position, it != tracked_.end() ? it->second.radius : 0.0f);
        }
    });
}

void ServerHost::replicate() {
    syncInterest();

    for (auto& [conn, c] : clients_) {
        if (!c.welcomed) continue;

        // --- who should this client see?
        std::unordered_map<EntityId, float> relevant;
        for (EntityId e : globals_) relevant[e] = 0.0f;
        if (auto it = owned_.find(c.id); it != owned_.end())
            for (EntityId e : it->second) relevant[e] = 0.0f;
        if (const auto* t = static_cast<const Transform*>(world_.get(transformId_, c.viewer))) {
            // An entity comes into view within its radius and leaves beyond radius * hysteresis.
            const float view = settings_.interestRadius, hysteresis = settings_.interestHysteresis;
            auto consider = [&](EntityId e, float d2, float radius) {
                const float enter = radius > 0.0f ? radius : view;
                const float leave = enter * hysteresis;
                if (d2 <= enter * enter || (d2 <= leave * leave && c.known.count(e))) relevant.emplace(e, d2);
            };
            grid_.query(t->position, view * hysteresis, consider);
            for (EntityId e : wide_) {
                const auto* wt = static_cast<const Transform*>(world_.get(transformId_, e));
                if (!wt) continue;
                const float dx = wt->position.x - t->position.x, dz = wt->position.z - t->position.z;
                consider(e, dx * dx + dz * dz, tracked_[e].radius);
            }
        }

        BitWriter reliable;

        // --- despawn what is no longer relevant
        for (auto it = c.known.begin(); it != c.known.end();) {
            if (!relevant.count(it->first)) {
                proto::writeMsg(reliable, Msg::Despawn);
                reliable.writeVarUInt(it->first);
                it = c.known.erase(it);
            } else {
                ++it;
            }
        }

        // --- update known entities, spawn new ones
        struct Candidate {
            EntityId entity;
            float distSq;
            uint32_t starvation;
            std::vector<std::pair<ComponentId, uint64_t>> comps;
        };
        std::vector<Candidate> candidates;

        for (const auto& [e, d2] : relevant) {
            auto known = c.known.find(e);
            if (known == c.known.end()) {
                writeSpawn(reliable, c, e);
                continue;
            }
            EntityView& view = known->second;
            const bool isOwner = world_.owner(e) == c.id;
            const auto* comps = world_.componentsOf(e);

            if (view.isOwner != isOwner) {
                // Ownership changed: owner-only fields must be (re)sent, simplest is a re-spawn.
                proto::writeMsg(reliable, Msg::Despawn);
                reliable.writeVarUInt(e);
                writeSpawn(reliable, c, e);
                continue;
            }

            // removed components
            for (auto it = view.comps.begin(); it != view.comps.end();) {
                if (!world_.has(it->first, e)) {
                    proto::writeMsg(reliable, Msg::RemoveComponent);
                    reliable.writeVarUInt(e);
                    reliable.writeVarUInt(it->first);
                    it = view.comps.erase(it);
                } else {
                    ++it;
                }
            }

            Candidate cand{e, d2, view.starvation, {}};
            for (ComponentId id : *comps) {
                const ComponentDesc& desc = components_.get(id);
                if (!desc.replicated()) continue;
                const auto* data = static_cast<const uint8_t*>(world_.get(id, e));
                auto shadowIt = view.comps.find(id);
                if (shadowIt == view.comps.end()) {  // added component
                    proto::writeMsg(reliable, Msg::AddComponent);
                    reliable.writeVarUInt(e);
                    reliable.writeU32(tick_);
                    writeComponentFull(reliable, desc, data, isOwner);
                    CompShadow& s = view.comps[id];
                    s.acked.assign(data, data + desc.size);
                    s.reliableSent.assign(data, data + desc.size);
                    s.ackedTick = tick_;
                    continue;
                }
                CompShadow& shadow = shadowIt->second;
                uint64_t reliableFields = desc.reliableMask | (isOwner ? desc.ownerOnlyMask : 0);
                if (uint64_t mask = proto::diffFields(desc, data, shadow.reliableSent.data(), reliableFields)) {
                    proto::writeMsg(reliable, Msg::ReliableUpdate);
                    reliable.writeVarUInt(e);
                    reliable.writeVarUInt(id);
                    proto::writeMask(reliable, desc, mask);
                    proto::writeFields(reliable, desc, data, mask);
                    proto::copyFields(desc, shadow.reliableSent.data(), data, mask);
                }
                if (uint64_t mask = proto::diffFields(desc, data, shadow.acked.data(), desc.unreliableMask))
                    cand.comps.emplace_back(id, mask);
            }
            if (!cand.comps.empty()) candidates.push_back(std::move(cand));
        }

        // --- unreliable snapshot: most starved first, then closest, until the budget is used
        std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
            return a.starvation != b.starvation ? a.starvation > b.starvation : a.distSq < b.distSq;
        });

        BitWriter unreliable;
        SentSnapshot& record = c.history[tick_ % kSnapshotHistory];
        record = SentSnapshot{};
        record.tick = tick_;
        if (!candidates.empty()) {
            proto::writeMsg(unreliable, Msg::Snapshot);
            unreliable.writeU32(tick_);
            const size_t budgetBits = size_t{settings_.snapshotBudgetBytes} * 8;
            BitWriter entityBits;
            bool truncated = false;
            for (Candidate& cand : candidates) {
                EntityView& view = c.known[cand.entity];
                if (truncated) {
                    ++view.starvation;
                    continue;
                }
                entityBits.clear();
                entityBits.writeVarUInt(cand.entity);
                entityBits.writeVarUInt(cand.comps.size());
                for (auto [id, mask] : cand.comps) {
                    const ComponentDesc& desc = components_.get(id);
                    entityBits.writeVarUInt(id);
                    proto::writeMask(entityBits, desc, mask);
                    proto::writeFields(entityBits, desc, static_cast<const uint8_t*>(world_.get(id, cand.entity)), mask);
                }
                // Always send at least one entity, even if it alone exceeds the budget.
                if (!record.entries.empty() && unreliable.bitCount() + entityBits.bitCount() > budgetBits) {
                    truncated = true;
                    ++view.starvation;
                    continue;
                }
                unreliable.append(entityBits);
                view.starvation = 0;
                for (auto [id, mask] : cand.comps) {
                    const auto* data = static_cast<const uint8_t*>(world_.get(id, cand.entity));
                    record.entries.push_back(
                        SentEntry{cand.entity, id, mask, std::vector<uint8_t>(data, data + components_.get(id).size)});
                }
            }
            unreliable.writeVarUInt(kInvalidEntity);  // end of snapshot
            ++stats_.snapshotsSent;
            if (truncated) ++stats_.snapshotsTruncated;
        }

        // --- RPCs go after state, so handlers see up-to-date components
        reliable.append(c.reliableRpcs);
        unreliable.append(c.unreliableRpcs);
        c.reliableRpcs.clear();
        c.unreliableRpcs.clear();

        if (!reliable.empty()) {
            proto::writeMsg(reliable, Msg::End);
            transport_.send(c.connection, Channel::Reliable, reliable.bytes());
            stats_.reliableBytes += reliable.byteCount();
        }
        if (!unreliable.empty()) {
            proto::writeMsg(unreliable, Msg::End);
            transport_.send(c.connection, Channel::Unreliable, unreliable.bytes());
            stats_.unreliableBytes += unreliable.byteCount();
        }
    }
}

}  // namespace me
