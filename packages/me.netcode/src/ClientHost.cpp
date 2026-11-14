#include "me/replication/ClientHost.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/replication/Protocol.h"
#include "me/replication/ServerHost.h"  // combinedSchemaHash

namespace me {

using proto::Msg;

ClientHost::ClientHost(std::unique_ptr<ITransport> transport, const ComponentRegistry& components,
                       const RpcRegistry& rpcs, ClientSettings settings)
    : transport_(std::move(transport)),
      components_(components),
      rpcs_(rpcs),
      settings_(settings),
      world_(components) {
    world_.useLocalIdRange();
    // Field names and kinds as C# describes MultiEngine.MapChanged.
    mapChangedEvent_ = world_.events().registerType<MapChanged>(kMapChangedName, {
        FieldDesc{"Map", offsetof(MapChanged, map), sizeof(MapChanged::map), FieldKind::String},
        FieldDesc{"Instance", offsetof(MapChanged, instance), sizeof(uint32_t), FieldKind::UInt},
    });
    transformId_ = components.idOf(kTransformName);
    characterId_ = components.idOf(kCharacterControllerName);
}

ClientHost::~ClientHost() {
    listener_.reset();  // gameplay goes first: it may still look at the world / physics
}

void ClientHost::setListener(std::unique_ptr<IClientListener> listener) { listener_ = std::move(listener); }

void ClientHost::disconnect() {
    if (closed_) return;
    transport_->disconnect(1);
    closed_ = true;
    connected_ = false;
}

void ClientHost::sendRpc(RpcId id, std::span<const uint8_t> payload, bool reliable) {
    BitWriter& w = reliable ? outReliable_ : outUnreliable_;
    proto::writeMsg(w, Msg::RpcToServer);
    w.writeU32(id);
    w.writeBlob(payload);
}

InputState& ClientHost::input() {
    if (input_) return *input_;
    noInput_.clear();  // game code may have written into it
    return noInput_;
}

void ClientHost::update(float dt) {
    time_ += dt;
    // Local events: whatever is still queued is delivered and the frame ends, on every path out.
    struct EventFrame {
        EventBus& events;
        ~EventFrame() {
            ME_PROFILE_COUNTER("Client events", events.emittedThisFrame());
            events.endFrame();
        }
    } eventFrame{world_.events()};
    if (closed_) return;

    {
        ME_PROFILE_SCOPE("Network: receive");
        transport_->update();
        NetEvent ev;
        while (!closed_ && transport_->poll(ev)) {
            switch (ev.type) {
                case NetEvent::Type::Connected: {
                    BitWriter w;
                    proto::writeMsg(w, Msg::Hello);
                    w.writeU32(proto::kVersion);
                    w.writeBits(combinedSchemaHash(components_, rpcs_), 64);
                    proto::writeMsg(w, Msg::End);
                    transport_->send(1, Channel::Reliable, w.bytes());
                    break;
                }
                case NetEvent::Type::Disconnected:
                    connected_ = false;
                    closed_ = true;
                    if (listener_) listener_->onDisconnected("connection closed");
                    break;
                case NetEvent::Type::Message:
                    stats_.bytesReceived += ev.data.size();
                    handleMessage(ev.channel, ev.data);
                    break;
            }
        }
    }

    // Early data for entities whose spawn never arrived (e.g. despawned in between).
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (time_ - it->second.receivedAt > settings_.pendingTimeout) it = pending_.erase(it);
        else ++it;
    }

    world_.events().dispatch();  // what spawn / change / RPC handlers emitted
    if (!connected_) return;

    // Render time follows an estimate of the server clock (advanced locally, pulled forward by
    // every tick we hear about), a fixed delay behind it, so there are (almost) always two
    // samples to interpolate between.
    serverTickEstimate_ += static_cast<double>(dt) * tickRate_;
    if (latestTick_ > serverTickEstimate_) serverTickEstimate_ = latestTick_;
    renderTick_ = serverTickEstimate_ - settings_.interpolationDelay * tickRate_;

    if (streamer_) {  // the map's cells around the camera, before game code looks at the world
        lastCenter_ = streamingCenter();
        streamer_->update(world_, lastCenter_);
    }
    showPredicted();  // snapshots may have overwritten the own character with older server state
    for (const auto& system : systems_) system->preUpdate(world_, dt);  // e.g. the UI takes its clicks first
    if (listener_) {
        ME_PROFILE_SCOPE("Gameplay (client)");
        listener_->onTick(dt);
    }
    for (const auto& system : systems_) system->update(world_, dt);
    if (world_.events().pending()) {
        ME_PROFILE_SCOPE("Events");
        world_.events().dispatch();
    }
    {
        ME_PROFILE_SCOPE("Prediction");
        predict(dt);
    }
    ME_PROFILE_SCOPE("Network: send");
    flush();
}

void ClientHost::flush() {
    if (ackDirty_) {
        proto::writeMsg(outUnreliable_, Msg::Ack);
        outUnreliable_.writeU32(ackNewest_);
        outUnreliable_.writeU32(ackBits_);
        ackDirty_ = false;
    }
    if (!outUnreliable_.empty()) {
        // The map epoch first: the server drops what was meant for a map this client already left.
        BitWriter packet;
        proto::writeMsg(packet, Msg::Epoch);
        packet.writeVarUInt(epoch_);
        packet.append(outUnreliable_);
        proto::writeMsg(packet, Msg::End);
        transport_->send(1, Channel::Unreliable, packet.bytes());
        outUnreliable_.clear();
    }
    if (!outReliable_.empty()) {
        proto::writeMsg(outReliable_, Msg::End);
        transport_->send(1, Channel::Reliable, outReliable_.bytes());
        outReliable_.clear();
    }
    transport_->flush();
}

// ---------------------------------------------------------------- incoming

void ClientHost::handleMessage(Channel channel, std::span<const uint8_t> data) {
    BitReader r(data);
    // Unreliable messages start with the map epoch: what is left of an instance this client left is dropped.
    if (channel == Channel::Unreliable &&
        (static_cast<Msg>(r.readU8()) != Msg::Epoch || static_cast<uint32_t>(r.readVarUInt()) != epoch_ || !r.ok()))
        return;
    while (r.ok()) {
        auto type = static_cast<Msg>(r.readU8());
        if (!r.ok() || type == Msg::End) return;
        switch (type) {
            case Msg::Welcome: {
                id_ = static_cast<ClientId>(r.readVarUInt());
                tickRate_ = std::max<uint32_t>(1, static_cast<uint32_t>(r.readVarUInt()));
                if (!r.ok()) break;
                connected_ = true;
                if (listener_) listener_->onConnected(id_);
                break;
            }
            case Msg::ChangeMap: changeMap(r); break;
            case Msg::Reject: {
                std::string reason = r.readString();
                logError("server rejected the connection: {}", reason);
                connected_ = false;
                closed_ = true;
                if (listener_) listener_->onDisconnected(reason);
                return;
            }
            case Msg::Spawn: readSpawn(r); break;
            case Msg::Despawn: {
                EntityId e = static_cast<EntityId>(r.readVarUInt());
                if (!r.ok()) break;
                if (world_.alive(e)) {
                    if (listener_) listener_->onEntityDespawned(e);
                    world_.destroy(e);
                }
                forgetEntity(e);
                break;
            }
            case Msg::AddComponent: {
                EntityId e = static_cast<EntityId>(r.readVarUInt());
                Tick tick = r.readU32();
                ComponentId id;
                uint64_t mask;
                if (readComponentInto(r, e, tick, &id, &mask) && world_.alive(e) && listener_)
                    listener_->onComponentChanged(e, id, mask);
                break;
            }
            case Msg::RemoveComponent: {
                EntityId e = static_cast<EntityId>(r.readVarUInt());
                ComponentId id = static_cast<ComponentId>(r.readVarUInt());
                if (!r.ok()) break;
                if (world_.has(id, e)) {
                    world_.remove(id, e);
                    baseline_.erase(key(e, id));
                    if (listener_) listener_->onComponentRemoved(e, id);
                }
                break;
            }
            case Msg::ReliableUpdate: {
                EntityId e = static_cast<EntityId>(r.readVarUInt());
                ComponentId id = static_cast<ComponentId>(r.readVarUInt());
                if (!r.ok() || id >= components_.count()) {
                    r.fail();
                    break;
                }
                const ComponentDesc& desc = components_.get(id);
                uint64_t mask = proto::readMask(r, desc);
                auto* dst = static_cast<uint8_t*>(world_.get(id, e));
                if (!dst) {
                    scratch_.assign(desc.size, 0);
                    dst = scratch_.data();
                }
                if (proto::readFields(r, desc, dst, mask) && dst != scratch_.data() && listener_)
                    listener_->onComponentChanged(e, id, mask);
                break;
            }
            case Msg::Snapshot: applySnapshot(r); break;
            case Msg::CharacterAck: readCharacterAck(r); break;
            case Msg::RpcToClient: {
                RpcId id = r.readU32();
                auto payload = r.readBlob();
                if (!r.ok()) break;
                const RpcDesc* desc = rpcs_.find(id);
                if (!desc || desc->direction != RpcDirection::ToClient) {
                    logWarn("server sent unknown rpc {:#x}", id);
                    break;
                }
                if (listener_) listener_->onRpc(id, payload);
                break;
            }
            default:
                logWarn("unexpected message type {} from server", static_cast<int>(type));
                return;
        }
    }
    if (!r.ok()) logWarn("malformed message from server");
}

bool ClientHost::readComponentInto(BitReader& r, EntityId e, Tick baseline, ComponentId* outId, uint64_t* outMask) {
    ComponentId id = static_cast<ComponentId>(r.readVarUInt());
    if (!r.ok() || id >= components_.count()) {
        r.fail();
        return false;
    }
    const ComponentDesc& desc = components_.get(id);
    uint64_t mask = proto::readMask(r, desc);
    uint8_t* data = world_.alive(e) ? static_cast<uint8_t*>(world_.add(id, e)) : nullptr;
    if (!data) {
        scratch_.assign(desc.size, 0);
        data = scratch_.data();
    }
    if (!proto::readFields(r, desc, data, mask)) return false;
    if (data != scratch_.data()) {
        baseline_[key(e, id)] = baseline;
        applyPending(e, id, baseline);
    }
    *outId = id;
    *outMask = mask;
    return true;
}

bool ClientHost::readSpawn(BitReader& r) {
    EntityId e = static_cast<EntityId>(r.readVarUInt());
    Tick tick = r.readU32();
    bool isOwner = r.readBool();
    uint64_t count = r.readVarUInt();
    if (!r.ok() || e == kInvalidEntity || count > components_.count()) {
        r.fail();
        return false;
    }
    if (world_.alive(e)) {  // should not happen, but never trust stale state
        world_.destroy(e);
        forgetEntity(e);
    }
    world_.createWithId(e);
    world_.setOwner(e, isOwner ? id_ : kNoClient);
    for (uint64_t i = 0; i < count; ++i) {
        ComponentId id;
        uint64_t mask;
        if (!readComponentInto(r, e, tick, &id, &mask)) return false;
    }
    latestTick_ = std::max(latestTick_, tick);
    recordTransform(e, tick);
    mapReady_ = true;
    if (listener_) listener_->onEntitySpawned(e);
    return true;
}

// ---------------------------------------------------------------- maps

void ClientHost::preloadMap(const std::string& map) {
    if (!mapLoader_ || map == loadedMap_) return;
    if (streamer_) {  // the old map's cells go with it
        streamer_->unloadAll(world_);
        streamer_.reset();
    }
    for (EntityId e : mapEntities_) world_.destroy(e);
    mapEntities_ = mapLoader_(*this, map);
    loadedMap_ = map;
}

void ClientHost::setCellStreamer(std::unique_ptr<CellStreamer> streamer) {
    if (streamer_) streamer_->unloadAll(world_);
    streamer_ = std::move(streamer);
}

Vec3 ClientHost::streamingCenter() const {
    // the camera with the highest priority (package me.rendering's Camera, found by name)
    if (const ComponentDesc* camera = components_.find("MultiEngine.Camera")) {
        uint32_t priorityOffset = UINT32_MAX;
        for (const FieldDesc& f : camera->fields)
            if (f.name == "priority" && f.size == sizeof(int32_t)) priorityOffset = f.offset;
        EntityId best = kInvalidEntity;
        int32_t bestPriority = INT32_MIN;
        for (EntityId e : world_.entitiesWith(camera->id)) {
            int32_t priority = 0;
            if (priorityOffset != UINT32_MAX) std::memcpy(&priority, static_cast<const uint8_t*>(world_.get(camera->id, e)) + priorityOffset, sizeof(priority));
            if (world_.has(transformId_, e) && (best == kInvalidEntity || priority > bestPriority)) {
                best = e;
                bestPriority = priority;
            }
        }
        Transform t;
        if (best != kInvalidEntity && sampleTransform(best, t)) return t.position;
    }
    if (hasPredictedPose_) return predictedPose_.position;
    return lastCenter_;
}

void ClientHost::changeMap(BitReader& r) {
    const uint32_t epoch = static_cast<uint32_t>(r.readVarUInt());
    std::string map = r.readString();
    r.readBits(64);  // the map's asset id (maps are found by name)
    const uint32_t instance = static_cast<uint32_t>(r.readVarUInt());
    const Tick tick = r.readU32();
    if (!r.ok() || epoch <= epoch_) return;
    epoch_ = epoch;
    // Everything from the old instance goes (its ids mean nothing in the new one).
    std::vector<EntityId> replicated;
    world_.forEachEntity([&](EntityId e) {
        if (e < kFirstLocalEntity) replicated.push_back(e);
    });
    for (EntityId e : replicated) {
        if (listener_) listener_->onEntityDespawned(e);
        world_.destroy(e);
    }
    pending_.clear();
    baseline_.clear();
    history_.clear();
    ackNewest_ = 0;
    ackBits_ = 0;
    ackDirty_ = false;
    outUnreliable_.clear();  // acks and commands of the old instance
    resetPrediction();
    latestTick_ = tick;
    serverTickEstimate_ = tick;
    renderTick_ = tick - settings_.interpolationDelay * tickRate_;
    // The new map's own entities (the same map in another instance: they stay).
    map_ = std::move(map);
    instance_ = instance;
    preloadMap(map_);
    mapReady_ = false;
    mapChangedAt_ = time_;
    if (listener_) listener_->onMapChanged(map_, instance_);
    if (mapChangedEvent_ >= 0) {
        MapChanged event;
        std::strncpy(event.map, map_.c_str(), sizeof(event.map) - 1);
        event.instance = instance_;
        world_.events().emit(static_cast<uint32_t>(mapChangedEvent_), &event, "Maps");
    }
    // After whatever was queued for the old map (the server drops that), sent with the next flush.
    proto::writeMsg(outReliable_, Msg::Ready);
    outReliable_.writeVarUInt(epoch_);
}

void ClientHost::applyPending(EntityId e, ComponentId c, Tick baseline) {
    auto it = pending_.find(key(e, c));
    if (it == pending_.end()) return;
    if (it->second.tick > baseline) {
        const ComponentDesc& desc = components_.get(c);
        proto::copyFields(desc, static_cast<uint8_t*>(world_.get(c, e)), it->second.bytes.data(), it->second.mask);
        baseline_[key(e, c)] = it->second.tick;
    }
    pending_.erase(it);
}

bool ClientHost::applySnapshot(BitReader& r) {
    Tick tick = r.readU32();
    if (!r.ok()) return false;
    // Snapshots can arrive out of order. An older one carries nothing the newer one did not
    // (the server always sends every field the client has not confirmed), so it is skipped.
    const bool apply = tick > ackNewest_;

    struct Changed {
        EntityId e;
        ComponentId c;
        uint64_t mask;
    };
    std::vector<Changed> changed;
    std::vector<EntityId> moved;

    while (r.ok()) {
        EntityId e = static_cast<EntityId>(r.readVarUInt());
        if (!r.ok() || e == kInvalidEntity) break;
        uint64_t count = r.readVarUInt();
        if (count > components_.count()) {
            r.fail();
            break;
        }
        for (uint64_t i = 0; i < count && r.ok(); ++i) {
            ComponentId id = static_cast<ComponentId>(r.readVarUInt());
            if (!r.ok() || id >= components_.count()) {
                r.fail();
                break;
            }
            const ComponentDesc& desc = components_.get(id);
            uint64_t mask = proto::readMask(r, desc);

            auto* live = static_cast<uint8_t*>(world_.get(id, e));
            auto base = baseline_.find(key(e, id));
            if (apply && live && base != baseline_.end() && tick > base->second) {
                if (!proto::readFields(r, desc, live, mask)) break;
                changed.push_back({e, id, mask});
                if (id == transformId_) moved.push_back(e);
                continue;
            }
            scratch_.assign(desc.size, 0);
            if (!proto::readFields(r, desc, scratch_.data(), mask)) break;
            if (apply && !live) {
                // The reliable Spawn/AddComponent has not arrived yet (channels are independent).
                // Keep the data; it is applied when the component appears.
                PendingComp& p = pending_[key(e, id)];
                if (p.bytes.empty()) p.bytes.assign(desc.size, 0);
                proto::copyFields(desc, p.bytes.data(), scratch_.data(), mask);
                p.mask |= mask;
                p.tick = tick;
                p.receivedAt = time_;
            }
        }
    }
    if (!r.ok()) return false;

    if (!apply) {
        ++stats_.snapshotsDiscarded;
        return true;
    }

    // Acknowledge: newest applied tick + bitfield of the 32 ticks before it.
    if (ackNewest_ == 0 || tick - ackNewest_ > 32) {
        ackBits_ = 0;
    } else {
        uint32_t shift = tick - ackNewest_;
        ackBits_ = (shift < 32 ? (ackBits_ << shift) : 0) | (1u << (shift - 1));
    }
    ackNewest_ = tick;
    latestTick_ = std::max(latestTick_, tick);
    ackDirty_ = true;
    mapReady_ = true;
    ++stats_.snapshotsApplied;

    for (EntityId e : moved) recordTransform(e, tick);
    if (listener_)
        for (const Changed& c : changed)
            if (world_.alive(c.e)) listener_->onComponentChanged(c.e, c.c, c.mask);
    return true;
}

// ---------------------------------------------------------------- interpolation

void ClientHost::recordTransform(EntityId e, Tick tick) {
    const auto* t = static_cast<const Transform*>(world_.get(transformId_, e));
    if (!t) return;
    auto& h = history_[e];
    if (!h.empty()) {
        if (h.back().tick >= tick) {
            if (h.back().tick == tick) h.back().transform = *t;
            return;
        }
        // The server only sends changes. After a pause, hold the old position until the
        // tick right before the new one, otherwise the entity would slowly slide.
        if (h.back().tick + 1 < tick) h.push_back({tick - 1, h.back().transform});
    }
    h.push_back({tick, *t});
    while (h.size() > 2 && h[1].tick <= renderTick_) h.pop_front();
    while (h.size() > 64) h.pop_front();
}

bool ClientHost::sampleTransform(EntityId e, Transform& out) const {
    if (e == predicted_ && hasPredictedPose_) {  // own character: predicted, not interpolated
        out = predictedPose_;
        return true;
    }
    auto it = history_.find(e);
    if (it == history_.end() || it->second.empty()) {
        const auto* t = static_cast<const Transform*>(world_.get(transformId_, e));
        if (!t) return false;
        out = *t;
        return true;
    }
    const auto& h = it->second;
    const double rt = renderTick_;
    if (rt <= h.front().tick) {
        out = h.front().transform;
        return true;
    }
    for (size_t i = 0; i + 1 < h.size(); ++i) {
        if (rt >= h[i].tick && rt < h[i + 1].tick) {
            float t = static_cast<float>((rt - h[i].tick) / static_cast<double>(h[i + 1].tick - h[i].tick));
            out.position = lerp(h[i].transform.position, h[i + 1].transform.position, t);
            out.yaw = lerpAngle(h[i].transform.yaw, h[i + 1].transform.yaw, t);
            return true;
        }
    }
    out = h.back().transform;
    return true;
}

void ClientHost::forgetEntity(EntityId e) {
    history_.erase(e);
    for (ComponentId c = 0; c < components_.count(); ++c) {
        baseline_.erase(key(e, c));
        pending_.erase(key(e, c));
    }
}

}  // namespace me
