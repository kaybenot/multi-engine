#pragma once
// How a client shows high-fidelity groups (docs/design/realtime-interactions.md, stage 4): every member of a group
// with the same delay D behind the network time (view_time = now - D), never one delay per entity, so the blows
// between members line up on screen. D follows the tier the server gives the group:
//   Engaged:   the smallest delay that is still smooth: the measured age of the newest state, its variation, a tick;
//   Observing: Engaged + observingExtraMs, so the results of interactions arrive before their contacts show.
// D moves by changing the playback speed (catching up at most maxPlaybackRate, falling behind at least
// minPlaybackRate and only while no window is open in the group), never by jumping. An entity that changes groups
// (joins, merges, leaves) keeps the delay it had and drifts to its new one the same way.
#include <cstdint>
#include <functional>
#include <span>
#include <unordered_map>
#include <vector>

#include "me/core/Types.h"
#include "me/netcode/NetGroups.h"
#include "me/netcode/NetTime.h"

namespace me {

struct ClientGroup {
    uint32_t id = 0;
    ViewTier tier = ViewTier::None;
    std::vector<EntityId> members;
};

class GroupViews {
public:
    void setSettings(const GroupSettings& s) { settings_ = s; }
    const GroupSettings& settings() const { return settings_; }

    // The server's list of groups this client sees (replaces the previous one). classicDelay: the delay of entities
    // outside groups now (the interpolation time).
    void apply(std::span<const ClientGroup> groups, NetTime classicDelay);
    // Every frame. stateAge / stateAgeDev: how old the newest state is when it arrives (us, smoothed) and how much
    // that varies; tickInterval: the server's; busy(group): a window of an action is open in the group (no slowing).
    void update(float dt, NetTime classicDelay, double stateAge, double stateAgeDev, NetTime tickInterval,
                const std::function<bool(uint32_t group, std::span<const EntityId> members)>& busy);

    // The delay this client shows an entity with (false: the entity is not and was not recently in a group).
    bool delayOf(EntityId e, NetTime classicDelay, NetTime& out) const;
    uint32_t groupOf(EntityId e) const;
    ViewTier tier(uint32_t group) const;
    NetTime groupDelay(uint32_t group) const;   // the group's D now (-1: no such group)
    NetTime targetDelay(uint32_t group) const;  // where D is heading
    const std::vector<ClientGroup>& groups() const { return groups_; }
    double playbackRate(uint32_t group) const;  // 1 = real time; >1 catching up, <1 falling behind

    // An elastic stop (hit-stop): the entity stands still on screen at least `minimum`, at most `maximum` (us), until
    // release(token) after the minimum; then it catches up (plays faster) like any change of delay. classicDelay: the
    // delay it has now when it is in no group.
    void hold(EntityId e, NetTime minimum, NetTime maximum, uint64_t token, NetTime classicDelay);
    void release(uint64_t token);
    bool held(EntityId e) const;

    // The groups whose D changed by a millisecond or more since it was last reported (the client sends them in its
    // input stream: the server judges with them).
    template <class F>
    void takeReports(F&& f) {
        for (GroupState& g : states_) {
            const int64_t ms = (static_cast<int64_t>(g.delay) + 500) / 1000;
            if (ms == g.reportedMs) continue;
            g.reportedMs = ms;
            f(g.id, static_cast<NetTime>(ms * 1000));
        }
    }

private:
    struct GroupState {
        uint32_t id = 0;
        ViewTier tier = ViewTier::None;
        double delay = -1.0;   // us; < 0: not set yet
        double target = 0.0;
        double rate = 1.0;
        int64_t reportedMs = -1;
    };
    struct Member {
        uint32_t group = 0;    // 0: left its group, drifting back to the classic delay
        double offset = 0.0;   // us on top of its group's (or the classic) delay, fading to 0
        // an elastic stop: its view stands still (the offset grows) while held
        bool held = false, released = false;
        double heldFor = 0.0, holdMin = 0.0, holdMax = 0.0;
        uint64_t token = 0;
    };
    GroupState* state(uint32_t id);
    const GroupState* state(uint32_t id) const;
    double baseDelay(const Member& m, NetTime classicDelay) const;

    GroupSettings settings_;
    std::vector<ClientGroup> groups_;
    std::vector<GroupState> states_;
    std::unordered_map<EntityId, Member> members_;
};

}  // namespace me
