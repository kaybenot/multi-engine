#include "me/replication/ServerHost.h"

#include <algorithm>
#include <cstring>

#include "me/core/Hash.h"
#include "me/core/Log.h"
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
      grid_(settings.gridCellSize) {
    transformId_ = components.idOf(kTransformName);
    serverOnlyId_ = components.idOf(kServerOnlyName);
    schemaHash_ = combinedSchemaHash(components, rpcs);
    if (settings_.tickRate == 0) settings_.tickRate = 20;
}

ServerHost::~ServerHost() = default;

void ServerHost::setListener(std::unique_ptr<IServerListener> listener) { listener_ = std::move(listener); }

void ServerHost::start() {
    if (listener_) listener_->onStart();
}

void ServerHost::tick() {
    transport_.update();
    NetEvent ev;
    while (transport_.poll(ev)) handleEvent(ev);

    if (listener_) listener_->onTick(tickInterval());
    ++tick_;
    replicate();
    transport_.flush();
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

void ServerHost::replicate() {
    // One pass over the world: index positioned entities into the grid and collect
    // "global" entities (replicated but without a Transform) and owned entities.
    grid_.clear();
    std::vector<EntityId> globals;
    std::unordered_map<ClientId, std::vector<EntityId>> owned;
    world_.forEachEntity([&](EntityId e) {
        const auto* comps = world_.componentsOf(e);
        if (serverOnlyId_ != kInvalidComponent && world_.has(serverOnlyId_, e)) return;  // never leaves the server
        bool replicated = false;
        for (ComponentId id : *comps)
            if (components_.get(id).replicated()) {
                replicated = true;
                break;
            }
        if (!replicated) return;
        if (ClientId o = world_.owner(e); o != kNoClient) owned[o].push_back(e);
        if (const auto* t = static_cast<const Transform*>(world_.get(transformId_, e))) grid_.insert(e, t->position);
        else globals.push_back(e);
    });

    for (auto& [conn, c] : clients_) {
        if (!c.welcomed) continue;

        // --- who should this client see?
        std::unordered_map<EntityId, float> relevant;
        for (EntityId e : globals) relevant[e] = 0.0f;
        if (auto it = owned.find(c.id); it != owned.end())
            for (EntityId e : it->second) relevant[e] = 0.0f;
        if (const auto* t = static_cast<const Transform*>(world_.get(transformId_, c.viewer))) {
            const float enter = settings_.interestRadius;
            const float leave = enter * settings_.interestHysteresis;
            grid_.query(t->position, leave, [&](EntityId e, float d2) {
                if (d2 <= enter * enter || c.known.count(e)) relevant.emplace(e, d2);
            });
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
