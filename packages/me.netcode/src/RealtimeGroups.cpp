// MapInstance: high-fidelity groups, their history and the view tiers of players (me/netcode/NetGroups.h,
// StateHistory.h, GroupViews.h; docs/design/realtime-interactions.md, stage 4).
#include <algorithm>
#include <chrono>
#include <cmath>

#include <nlohmann/json.hpp>

#include "me/replication/MapInstance.h"
#include "me/world/Builtins.h"

namespace me {

using proto::Msg;

void MapInstance::hintGroup(EntityId a, EntityId b, float seconds) {
    if (!groups_) {
        groups_ = std::make_unique<NetGroups>();
        groups_->setSettings(settings_.groups);
    }
    groups_->hint(a, b, tick_ + static_cast<Tick>(std::ceil(std::max(0.0f, seconds) * static_cast<float>(settings_.tickRate))));
}

void MapInstance::describeRealtime(nlohmann::json& out) const {
    if (!groups_ && history_.entities() == 0) return;
    nlohmann::json values = nlohmann::json::array();
    values.push_back({"groups", stats_.groups});
    values.push_back({"members", stats_.groupMembers});
    values.push_back({"history entities", stats_.historyEntities});
    values.push_back({"history KB", std::round(static_cast<double>(history_.bytes()) / 10.24) / 100.0});
    if (groups_) {
        values.push_back({"merges", groups_->stats().merges});
        values.push_back({"splits", groups_->stats().splits});
    }
    values.push_back({"groups ms per tick", std::round(stats_.groupsMs * 1000.0f) / 1000.0f});
    values.push_back({"history ms per tick", std::round(stats_.historyMs * 1000.0f) / 1000.0f});
    out["groups"] = {{"title", "High-fidelity groups"}, {"values", std::move(values)}};
}

void MapInstance::updateGroups() {
    if (!groups_) {
        groups_ = std::make_unique<NetGroups>();
        groups_->setSettings(settings_.groups);
    }
    groups_->update(world_, fidelityId_, transformId_, tick_);
    const auto historyStarted = std::chrono::steady_clock::now();
    // the history: every member, and an entity for a while after it left its group
    const Tick linger = static_cast<Tick>(std::ceil(std::max(0.0f, settings_.groups.lingerSeconds) * static_cast<float>(settings_.tickRate)));
    for (const NetGroup& g : groups_->groups())
        for (EntityId e : g.members) historyUntil_[e] = tick_ + linger;
    // an entity with a shape for the past is always recorded (hitscan lag compensation: raycastPast), in a group or not
    if (historyShapeId_ != kInvalidComponent)
        for (EntityId e : world_.entitiesWith(historyShapeId_)) {
            Tick& until = historyUntil_[e];
            until = std::max(until, tick_);
        }
    const NetTime now = netNow();  // the time of the state this tick produced
    for (auto it = historyUntil_.begin(); it != historyUntil_.end();) {
        const EntityId e = it->first;
        const auto* t = static_cast<const Transform*>(world_.get(transformId_, e));
        if (!t || it->second < tick_) {
            history_.forget(e);
            it = historyUntil_.erase(it);
            continue;
        }
        // the owner's time of a player's entity: its last command (what the owner saw of it then)
        NetTime ownerTime = kNoNetTime;
        if (const ClientId owner = world_.owner(e); owner != kNoClient)
            if (auto m = members_.find(owner); m != members_.end() && m->second.viewer == e) ownerTime = m->second.lastCommandTime;
        history_.record(e, now, ownerTime, t->position, t->rotation, 0);
        if (historyShapeId_ != kInvalidComponent)
            if (const auto* shape = static_cast<const HistoryShape*>(world_.get(historyShapeId_, e))) history_.setShape(e, *shape);
        ++it;
    }
    stats_.groups = static_cast<uint32_t>(groups_->groups().size());
    stats_.groupMembers = static_cast<uint32_t>(groups_->members());
    stats_.historyEntities = static_cast<uint32_t>(history_.entities());
    stats_.groupsMs = groups_->stats().ms;
    stats_.historyMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - historyStarted).count();
}

ViewTier MapInstance::viewTier(ClientId client, uint32_t group) const {
    auto it = members_.find(client);
    if (it == members_.end()) return ViewTier::None;
    for (const ClientGroup& g : it->second.sentGroups)
        if (g.id == group) return g.tier;
    return ViewTier::None;
}

void MapInstance::writeGroups(Member& m, BitWriter& reliable) {
    // the groups this player sees (it knows a member of), and how: Engaged when its entity is in the group or close
    // to a member (it may interact with them soon), Observing otherwise
    const auto* viewer = static_cast<const Transform*>(world_.get(transformId_, m.viewer));
    const float approach = settings_.groups.approach;
    thread_local std::vector<ClientGroup> now;
    now.clear();
    for (const NetGroup& g : groups_->groups()) {
        bool known = false, engaged = false;
        for (EntityId e : g.members) {
            if (e == m.viewer || world_.owner(e) == m.id) engaged = true;
            if (m.known.count(e)) known = true;
            if (!engaged && viewer) {
                if (const auto* t = static_cast<const Transform*>(world_.get(transformId_, e))) {
                    const Vec3 d = t->position - viewer->position;
                    if (dot(d, d) <= approach * approach) engaged = true;
                }
            }
        }
        if (!known && !engaged) continue;
        ClientGroup cg;
        cg.id = g.id;
        cg.tier = engaged ? ViewTier::Engaged : ViewTier::Observing;
        for (EntityId e : g.members)
            if (m.known.count(e) || e == m.viewer) cg.members.push_back(e);
        now.push_back(std::move(cg));
    }
    bool same = now.size() == m.sentGroups.size();
    for (size_t i = 0; same && i < now.size(); ++i)
        same = now[i].id == m.sentGroups[i].id && now[i].tier == m.sentGroups[i].tier && now[i].members == m.sentGroups[i].members;
    if (same) return;
    proto::writeMsg(reliable, Msg::Groups);
    reliable.writeVarUInt(now.size());
    for (const ClientGroup& g : now) {
        reliable.writeVarUInt(g.id);
        reliable.writeU8(static_cast<uint8_t>(g.tier));
        reliable.writeVarUInt(g.members.size());
        for (EntityId e : g.members) reliable.writeVarUInt(e);
    }
    m.sentGroups = now;
}

NetTime MapInstance::maxViewOffset(ClientId client, ViewTier tier) const {
    // what the player's measured lag allows: its inputs' lag, a tick to interpolate, four times its variation and a
    // margin; Observing adds its extra delay
    const InputLag lag = inputLag(client);
    const NetTime engaged = msToNetTime(std::max(0.0f, lag.ms) + 4.0f * lag.jitterMs + 50.0f) + tickToTime(1, settings_.tickRate);
    return tier == ViewTier::Observing ? engaged + msToNetTime(settings_.groups.observingExtraMs + 50.0f) : engaged;
}

void MapInstance::readViewOffsets(Member& m) {
    for (const InputEvent& e : m.newInputs) {
        if (e.channel != kInputChannelViewOffset || e.size < 8) continue;
        const uint32_t group = e.u(0);
        ViewTier tier = ViewTier::Engaged;
        for (const ClientGroup& g : m.sentGroups)
            if (g.id == group) tier = g.tier;
        const NetTime most = maxViewOffset(m.id, tier);
        if (static_cast<NetTime>(e.u(1)) > most) ++m.offsetsLimited;  // claims to see later than its lag allows
        const NetTime delay = std::clamp<NetTime>(static_cast<NetTime>(e.u(1)), 0, most);
        m.viewOffsets.push_back({e.time, group, delay});
    }
    // keep about two seconds of reports per player (and the last one of every group)
    if (m.viewOffsets.size() > 256) m.viewOffsets.erase(m.viewOffsets.begin(), m.viewOffsets.begin() + static_cast<long>(m.viewOffsets.size() - 256));
}

NetTime MapInstance::viewOffset(ClientId client, uint32_t group, NetTime clientTime) const {
    auto it = members_.find(client);
    if (it == members_.end()) return 0;
    const Member& m = it->second;
    // a step function: the last report of the group at or before that time
    for (auto r = m.viewOffsets.rbegin(); r != m.viewOffsets.rend(); ++r)
        if (r->group == group && r->time <= clientTime) return r->delay;
    // before any report: the oldest one of the group, else the estimate of the Engaged delay
    for (const auto& r : m.viewOffsets)
        if (r.group == group) return r.delay;
    const InputLag lag = inputLag(client);
    return msToNetTime(std::max(0.0f, lag.ms)) + tickToTime(1, settings_.tickRate);
}

NetTime MapInstance::judgeTime(ClientId client, uint32_t group, NetTime moment) const {
    // the first j with j - D(j) >= moment; D is a step function of the client's time, so try each step
    auto it = members_.find(client);
    NetTime best = moment + viewOffset(client, group, moment);
    if (it == members_.end()) return best;
    const Member& m = it->second;
    // walk the reports of the group in time order: within a step D is constant, so j = moment + D if it falls in it
    NetTime stepStart = INT64_MIN;
    NetTime delay = viewOffset(client, group, INT64_MIN + 1);
    auto tryStep = [&](NetTime from, NetTime to, NetTime d) -> bool {
        NetTime j = moment + d;
        if (j < from) j = from;  // the step starts later: the first moment in it
        if (j < to && j - d >= moment) {
            best = j;
            return true;
        }
        return false;
    };
    for (const auto& r : m.viewOffsets) {
        if (r.group != group) continue;
        if (tryStep(stepStart, r.time, delay)) return best;
        stepStart = r.time;
        delay = r.delay;
    }
    tryStep(stepStart, INT64_MAX, delay);
    return best;
}

void MapInstance::sendExtension(ClientId client, uint32_t extension, std::span<const uint8_t> data, bool reliable) {
    Member* m = member(client);
    if (!m || data.size() > proto::kMaxExtensionBytes) return;
    BitWriter& w = reliable ? m->reliableRpcs : m->unreliableRpcs;
    proto::writeMsg(w, Msg::Extension);
    w.writeU32(extension);
    w.writeBlob(data);
}

void MapInstance::sendExtensionNearby(EntityId entity, uint32_t extension, std::span<const uint8_t> data, bool reliable) {
    for (auto& [id, m] : members_)
        if (m.known.count(entity) || m.viewer == entity) sendExtension(id, extension, data, reliable);
}

void MapInstance::setExtensionHandler(uint32_t extension, ExtensionHandler handler) {
    if (handler) extensionHandlers_[extension] = std::move(handler);
    else extensionHandlers_.erase(extension);
}

void MapInstance::handleExtension(ClientId client, BitReader& r) {
    const uint32_t extension = r.readU32();
    const std::span<const uint8_t> data = r.readBlob(proto::kMaxExtensionBytes);
    if (!r.ok()) return;
    auto it = extensionHandlers_.find(extension);
    if (it == extensionHandlers_.end()) return;  // a package this server does not have: skipped
    BitReader inner(data);
    it->second(client, inner);
}

NetTime MapInstance::commandTime(ClientId client) const {
    auto it = members_.find(client);
    return it == members_.end() ? kNoNetTime : it->second.lastCommandTime;
}

}  // namespace me
