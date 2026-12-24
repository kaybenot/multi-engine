#pragma once
// The history of entities in high-fidelity groups (docs/design/realtime-interactions.md, stage 4): what they were at a
// moment in the past, on two time axes: the server's (what other players saw of them) and, for entities a player
// moves, the owner's (what the owner saw of its own entity: the state after its last command up to that time). A ring
// of samples per entity (fixed length, ~1 s), dense storage, timeline events packages add (an action started, was
// interrupted). Recording starts when an entity enters a group and stops a while after it left.
//
// Queries in the past use simple shapes (HistoryShape: a capsule on the entity), not physics.
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "me/core/Math.h"
#include "me/core/Types.h"
#include "me/netcode/NetTime.h"

namespace me {

// The shape of an entity for queries in the past (package me.netcode): a capsule standing on the entity's position.
struct HistoryShape {
    float radius = 0.4f;
    float height = 1.8f;  // the capsule's total height (a sphere when <= 2 * radius)
    Vec3 offset;          // from the entity's position to the capsule's bottom
};
inline constexpr const char* kHistoryShapeName = "MultiEngine.HistoryShape";

enum class HistoryAxis : uint8_t {
    Server = 0,  // the server's time: what everyone else saw of the entity (interpolated around that time)
    Owner = 1,   // the owner's time: what the player saw of its own entity (its commands up to that time)
};

struct HistoryState {
    NetTime time = 0;
    WorldPosition position;
    Quat rotation;
    uint32_t flags = 0;  // game flags (History.SetFlags)
    bool exact = false;  // a recorded sample (not interpolated between two)
};

struct HistoryEvent {
    NetTime time = 0;
    uint32_t kind = 0;  // what (packages choose: me.actions: 1 start, 2 interrupt, 3 end)
    uint64_t data = 0;
};

// A segment with a radius (capsule) or a point with a radius (sphere: a == b).
struct HistoryCapsule {
    WorldPosition a, b;
    float radius = 0.0f;
};

class StateHistory {
public:
    // capacity: samples kept per entity (the tick rate times the seconds of history, + a little).
    explicit StateHistory(uint32_t capacity = 64);

    void setCapacity(uint32_t capacity);
    uint32_t capacity() const { return capacity_; }

    // Recording (the map instance, every tick for the entities in groups): `time` the server's time of the state,
    // `ownerTime` the owner's time it reflects (kNoNetTime: not moved by a player).
    void record(EntityId e, NetTime time, NetTime ownerTime, const WorldPosition& position, const Quat& rotation, uint32_t flags);
    void addEvent(EntityId e, NetTime time, uint32_t kind, uint64_t data);
    // Stops keeping an entity (it left its group long enough ago, or is gone).
    void forget(EntityId e);
    bool recording(EntityId e) const { return index_.count(e) != 0; }
    size_t entities() const { return index_.size(); }
    template <class F>
    void forEachEntity(F&& f) const {
        for (const auto& [e, slot] : index_) f(e);
    }

    // The state at `time` on an axis: interpolated between the samples around it (position lerp, rotation nlerp),
    // the nearest one outside the recorded span. False: no history of the entity.
    bool tryGet(EntityId e, NetTime time, HistoryAxis axis, HistoryState& out) const;
    // The recorded span (server axis).
    bool span(EntityId e, NetTime& oldest, NetTime& newest) const;
    // Timeline events of the entity in [from, to], in order.
    template <class F>
    void forEachEvent(EntityId e, NetTime from, NetTime to, F&& f) const {
        auto it = index_.find(e);
        if (it == index_.end()) return;
        const Slot& s = slots_[it->second];
        const uint32_t n = s.eventCount < kEvents ? s.eventCount : kEvents;
        for (uint32_t i = 0; i < n; ++i) {
            const HistoryEvent& ev = s.events[(s.eventCount - n + i) % kEvents];
            if (ev.time >= from && ev.time <= to) f(ev);
        }
    }

    // --- shapes in the past (entities with a HistoryShape given to setShape)
    void setShape(EntityId e, const HistoryShape& shape);
    // The entity's capsule at `time` (false: no history or no shape).
    bool capsuleAt(EntityId e, NetTime time, HistoryAxis axis, HistoryCapsule& out) const;
    // Entities whose capsule at `time` touches the query capsule (sphere: a == b), into `out` (cleared).
    void overlap(const HistoryCapsule& query, NetTime time, HistoryAxis axis, std::vector<EntityId>& out, EntityId ignore = kInvalidEntity) const;
    // The first entity a moving sphere (from -> to, radius) touches at `time` (false: none); t: 0..1 along the way.
    bool sweep(const WorldPosition& from, const WorldPosition& to, float radius, NetTime time, HistoryAxis axis, EntityId& hit, float& t, EntityId ignore = kInvalidEntity) const;

    // Bytes the history takes (statistics).
    size_t bytes() const;

private:
    static constexpr uint32_t kEvents = 16;
    struct Sample {
        NetTime time = 0;
        NetTime ownerTime = kNoNetTime;
        WorldPosition position;
        Quat rotation;
        uint32_t flags = 0;
    };
    struct Slot {
        EntityId entity = kInvalidEntity;
        uint32_t first = 0;  // into samples_: capacity_ samples from here
        uint32_t count = 0;  // recorded so far (the newest is at (count - 1) % capacity)
        HistoryEvent events[kEvents];
        uint32_t eventCount = 0;
        bool hasShape = false;
        HistoryShape shape;
    };
    const Sample& at(const Slot& s, uint32_t i) const { return samples_[s.first + (s.count - recorded(s) + i) % capacity_]; }
    uint32_t recorded(const Slot& s) const { return s.count < capacity_ ? s.count : capacity_; }
    uint32_t slotOf(EntityId e);

    uint32_t capacity_ = 64;
    std::vector<Sample> samples_;   // slots_.size() * capacity_
    std::vector<Slot> slots_;
    std::vector<uint32_t> free_;
    std::unordered_map<EntityId, uint32_t> index_;
};

// Geometry of the queries (exposed for tests and other packages).
float segmentDistance(const WorldPosition& p1, const WorldPosition& q1, const WorldPosition& p2, const WorldPosition& q2);  // the shortest distance between two segments

}  // namespace me
