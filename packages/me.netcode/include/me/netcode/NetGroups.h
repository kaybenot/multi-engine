#pragma once
// High-fidelity groups (docs/design/realtime-interactions.md, stage 4): clusters of entities that interact or are about
// to. The server builds them every tick from the entities with NetFidelity (interaction reach): two entities closer
// than the sum of their reaches plus a margin are in one group (they stay together up to that distance times the
// hysteresis), as are entities game code hinted (NetGroups.Hint: a target lock) and pairs packages hint (an
// interaction waiting to be judged). Groups merge (the older id stays) and split (the part with the member that was
// in the group longest keeps the id). Members of groups are recorded into the history, sent first within the snapshot
// budget, and every client shows all members of a group with one delay (ViewTier).
//
// Entities without NetFidelity are never in a group: a game without it pays nothing.
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "me/core/Math.h"
#include "me/core/Types.h"
#include "me/world/World.h"

namespace me {

// Marker: the entity can be in high-fidelity groups (players, enemies that fight, projectiles simulated on the
// server). reach: how far it interacts (m): the reach of a weapon, a lunge.
struct NetFidelity {
    float reach = 2.5f;
};
inline constexpr const char* kNetFidelityName = "MultiEngine.NetFidelity";

// How a client shows a group (the server decides and tells it).
enum class ViewTier : uint8_t {
    None = 0,       // not a group the client sees
    Engaged = 1,    // the client may interact with it soon: the smallest delay that is still smooth
    Observing = 2,  // the client only watches: a bigger delay, so results arrive before contacts show
};

// Project Settings > Network > Realtime > Groups.
struct GroupSettings {
    float margin = 3.0f;           // m on top of the two reaches (a lunge, a step)
    float hysteresis = 1.25f;      // a pair stays together until (reachA + reachB + margin) * hysteresis
    float approach = 12.0f;        // m: a client whose entity is this close to a member is Engaged (and its members warm up)
    float lingerSeconds = 1.0f;    // history of an entity is kept this long after it left its group
    float historySeconds = 1.0f;   // history kept per entity
    float observingExtraMs = 100.0f;  // the Observing delay on top of the Engaged one
    float maxPlaybackRate = 1.25f; // a client catching up a group's delay plays it at most this fast...
    float minPlaybackRate = 0.8f;  // ...and at least this slow (slowing only while no window is open in the group)
};

struct NetGroup {
    uint32_t id = 0;
    std::vector<EntityId> members;  // sorted
    Tick created = 0;
};

class NetGroups {
public:
    void setSettings(const GroupSettings& s) { settings_ = s; }
    const GroupSettings& settings() const { return settings_; }

    // Rebuilds the groups from the world (every tick). fidelity / transform: the components' ids.
    void update(const World& world, ComponentId fidelity, ComponentId transform, Tick tick);
    // a and b belong together until `until` (a target lock, an interaction being judged).
    void hint(EntityId a, EntityId b, Tick until);

    const std::vector<NetGroup>& groups() const { return groups_; }
    uint32_t groupOf(EntityId e) const;  // 0: none
    const NetGroup* find(uint32_t id) const;
    size_t members() const { return groupOf_.size(); }

    struct Stats {
        uint64_t merges = 0;   // a group took in another one
        uint64_t splits = 0;   // a group fell apart into several
        uint64_t created = 0;
        float ms = 0.0f;       // the last update
    };
    const Stats& stats() const { return stats_; }

private:
    GroupSettings settings_;
    std::vector<NetGroup> groups_;
    std::unordered_map<EntityId, uint32_t> groupOf_;   // members only
    std::unordered_map<EntityId, Tick> joined_;        // when a member entered its current group
    struct Hint {
        EntityId a, b;
        Tick until;
    };
    std::vector<Hint> hints_;
    uint32_t nextId_ = 1;
    Stats stats_;
    // scratch (kept between updates: no allocation per tick once warm)
    struct Candidate {
        EntityId entity;
        WorldPosition position;
        float reach;
        uint32_t previous;  // its group before this update
    };
    std::vector<Candidate> candidates_;
    std::vector<std::pair<uint64_t, uint32_t>> cells_;  // (cell key, candidate) sorted
    std::vector<uint32_t> parent_;
    std::vector<uint32_t> rootIndex_;
    std::vector<NetGroup> next_;          // components of this update
    std::vector<NetGroup> groupsBefore_;  // the previous update's groups (ids, creation ticks)
    struct Claim {
        uint32_t id;           // a previous group's id...
        size_t component;      // ...kept by this component
        Tick oldestJoin;
        EntityId oldestEntity;
    };
    std::vector<Claim> claims_;
    std::vector<uint32_t> wanted_;
    std::unordered_map<EntityId, uint32_t> nextGroupOf_;
};

}  // namespace me
