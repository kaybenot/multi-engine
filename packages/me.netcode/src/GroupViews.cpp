#include "me/netcode/GroupViews.h"

#include <algorithm>
#include <cmath>

namespace me {

GroupViews::GroupState* GroupViews::state(uint32_t id) {
    for (GroupState& g : states_)
        if (g.id == id) return &g;
    return nullptr;
}

const GroupViews::GroupState* GroupViews::state(uint32_t id) const {
    for (const GroupState& g : states_)
        if (g.id == id) return &g;
    return nullptr;
}

double GroupViews::baseDelay(const Member& m, NetTime classicDelay) const {
    if (m.group != 0)
        if (const GroupState* g = state(m.group); g && g->delay >= 0.0) return g->delay;
    return static_cast<double>(classicDelay);
}

void GroupViews::apply(std::span<const ClientGroup> groups, NetTime classicDelay) {
    // what every member shows now: kept through the change (offsets), then drifting
    std::unordered_map<EntityId, double> shown;
    for (const auto& [e, m] : members_) shown[e] = baseDelay(m, classicDelay) + m.offset;
    std::vector<GroupState> states;
    for (const ClientGroup& g : groups) {
        GroupState s;
        s.id = g.id;
        s.tier = g.tier;
        if (const GroupState* old = state(g.id)) {
            s = *old;
            s.tier = g.tier;
        } else {
            // a new group (or one this client had not seen): start where its members are shown, at the smallest delay
            // of them (the others fall behind to it, which needs no catching up)
            double d = -1.0;
            for (EntityId e : g.members) {
                auto it = shown.find(e);
                const double v = it != shown.end() ? it->second : static_cast<double>(classicDelay);
                d = d < 0.0 ? v : std::min(d, v);
            }
            s.delay = d < 0.0 ? static_cast<double>(classicDelay) : d;
        }
        states.push_back(s);
    }
    states_ = std::move(states);
    groups_.assign(groups.begin(), groups.end());
    // members: a new group or none (left: back to the classic delay), the shown delay kept as an offset
    std::unordered_map<EntityId, uint32_t> now;
    for (const ClientGroup& g : groups_)
        for (EntityId e : g.members) now[e] = g.id;
    for (auto& [e, m] : members_)
        if (!now.count(e)) {
            const double before = shown.count(e) ? shown[e] : baseDelay(m, classicDelay) + m.offset;
            m.group = 0;
            m.offset = before - static_cast<double>(classicDelay);
        }
    for (const auto& [e, id] : now) {
        Member& m = members_[e];
        const double before = shown.count(e) ? shown[e] : static_cast<double>(classicDelay);
        m.group = id;
        m.offset = before - baseDelay(m, classicDelay);
    }
}

void GroupViews::update(float dt, NetTime classicDelay, double stateAge, double stateAgeDev, NetTime tickInterval,
                        const std::function<bool(uint32_t, std::span<const EntityId>)>& busy) {
    const double step = static_cast<double>(dt) * 1e6;  // us of real time this frame
    const double faster = (settings_.maxPlaybackRate - 1.0) * step;  // how much a delay may shrink this frame
    const double slower = (1.0 - settings_.minPlaybackRate) * step;  // ...and grow
    // Engaged: the newest state is that old when it comes, plus its variation, plus a tick to interpolate towards
    const double engaged = std::max(0.0, stateAge) + 2.0 * std::max(0.0, stateAgeDev) + static_cast<double>(tickInterval) + 2000.0;
    for (size_t i = 0; i < states_.size(); ++i) {
        GroupState& g = states_[i];
        g.target = engaged + (g.tier == ViewTier::Observing ? settings_.observingExtraMs * 1000.0 : 0.0);
        if (g.delay < 0.0) g.delay = g.target;
        const double before = g.delay;
        if (g.delay > g.target) {
            g.delay = std::max(g.target, g.delay - faster);  // play faster: catch up
        } else if (g.delay < g.target) {
            // play slower only while no window is open in the group (a window would stretch on screen)
            const bool open = busy && i < groups_.size() && busy(g.id, groups_[i].members);
            if (!open) g.delay = std::min(g.target, g.delay + slower);
        }
        g.rate = step > 0.0 ? 1.0 - (g.delay - before) / step : 1.0;
    }
    // members drift to their group's delay (or the classic one) the same way; a held one stands still
    for (auto it = members_.begin(); it != members_.end();) {
        Member& m = it->second;
        if (m.held) {
            m.heldFor += step;
            m.offset += step;  // the view time of the entity does not move
            if ((m.released && m.heldFor >= m.holdMin) || m.heldFor >= m.holdMax) m.held = false;
            ++it;
            continue;
        }
        if (m.offset > 0.0) m.offset = std::max(0.0, m.offset - faster);
        else if (m.offset < 0.0) m.offset = std::min(0.0, m.offset + slower);
        if (m.group == 0 && m.offset == 0.0) it = members_.erase(it);  // back on the classic delay
        else ++it;
    }
    (void)classicDelay;
}

void GroupViews::hold(EntityId e, NetTime minimum, NetTime maximum, uint64_t token, NetTime classicDelay) {
    (void)classicDelay;
    Member& m = members_[e];  // a new one (no group): on the classic delay, offset 0
    m.held = true;
    m.released = false;
    m.heldFor = 0.0;
    m.holdMin = static_cast<double>(std::max<NetTime>(0, minimum));
    m.holdMax = static_cast<double>(std::max(minimum, maximum));
    m.token = token;
}

void GroupViews::release(uint64_t token) {
    for (auto& [e, m] : members_)
        if (m.held && m.token == token) m.released = true;
}

bool GroupViews::held(EntityId e) const {
    auto it = members_.find(e);
    return it != members_.end() && it->second.held;
}

bool GroupViews::delayOf(EntityId e, NetTime classicDelay, NetTime& out) const {
    auto it = members_.find(e);
    if (it == members_.end()) return false;
    out = static_cast<NetTime>(baseDelay(it->second, classicDelay) + it->second.offset);
    return true;
}

uint32_t GroupViews::groupOf(EntityId e) const {
    auto it = members_.find(e);
    return it == members_.end() ? 0 : it->second.group;
}

ViewTier GroupViews::tier(uint32_t group) const {
    const GroupState* g = state(group);
    return g ? g->tier : ViewTier::None;
}

NetTime GroupViews::groupDelay(uint32_t group) const {
    const GroupState* g = state(group);
    return g ? static_cast<NetTime>(g->delay) : -1;
}

NetTime GroupViews::targetDelay(uint32_t group) const {
    const GroupState* g = state(group);
    return g ? static_cast<NetTime>(g->target) : -1;
}

double GroupViews::playbackRate(uint32_t group) const {
    const GroupState* g = state(group);
    return g ? g->rate : 1.0;
}

}  // namespace me
