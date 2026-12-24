#pragma once
// Bodies of things that stand around in great numbers and are no entities (me/physics/StaticColliders.h: the trunks of a
// forest): a static body per square of the ground with all that stands there. Squares are made where something needs them -
// under what moves, along a ray - and dropped when nothing did for a while. Jolt types: only for the package's own sources.
#include <atomic>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "TerrainBodies.h"
#include "me/physics/StaticColliders.h"

namespace me {
class World;
}

namespace me::physics {

class PlacedBodies {
public:
    PlacedBodies(JPH::PhysicsSystem& system, JPH::ObjectLayer layer) : system_(system), layer_(layer) {}
    ~PlacedBodies();
    PlacedBodies(const PlacedBodies&) = delete;
    PlacedBodies& operator=(const PlacedBodies&) = delete;

    // What there is in the world now. `wake`: called with a body that is about to go away because something else stands there.
    template <class Wake>
    void sync(const World& world, Wake&& wake) {
        if (!lookAgain(world)) return;
        for (const JPH::BodyID id : takeChanged()) {
            wake(id);
            destroy(id);
        }
    }

    // As in TerrainBodies: what is there within dt is made before this returns, what comes later is prepared.
    void need(const JPH::AABox& now, const JPH::AABox& soon);
    void needBox(const JPH::AABox& box);
    std::shared_lock<std::shared_mutex> reading() const { return any() ? std::shared_lock(mutex_) : std::shared_lock<std::shared_mutex>(); }
    // The nearest hit of a sweep (TerrainBodies::nearest): squares are made along the way until `cast` hits before them.
    template <class Cast>
    void nearest(JPH::Vec3 from, JPH::Vec3 to, JPH::Vec3 extent, Cast&& cast) {
        if (!any()) {
            cast();
            return;
        }
        uint64_t seen = 0;
        const auto look = [&] {
            const auto lock = reading();
            seen = made_.load(std::memory_order_relaxed);
            return cast();
        };
        float hit = look();  // (the ground is near for most of them: little is looked at)
        const std::vector<std::pair<float, uint64_t>> missing = missingAlong(from, to, extent, std::min(hit, 1.0f));
        if (made_.load(std::memory_order_relaxed) != seen) hit = look();  // another query's: neither seen nor missing
        for (size_t next = 0; next < missing.size() && missing[next].first < hit;) {
            bool made = false;  // some of them at a time: a long ray over a forest
            for (size_t end = std::min(next + 8, missing.size()); next < end && missing[next].first < hit; ++next) made |= make(missing[next].second);
            if (made) hit = look();
        }
    }
    void needSweep(JPH::Vec3 from, JPH::Vec3 to, JPH::Vec3 extent);
    void trim(float dt);

    bool any() const { return !fields_.empty(); }  // changes in sync() only
    size_t loaded() const { return loaded_.load(std::memory_order_relaxed); }

private:
    struct Square {
        std::vector<JPH::BodyID> bodies;  // one per entity (usually one terrain); none: nothing stands there
        uint64_t content = 0;             // hash of what they were made from
        std::atomic<double> used{0.0};
    };
    static uint64_t keyOf(int x, int z) { return uint64_t{static_cast<uint32_t>(x)} << 32 | static_cast<uint32_t>(z); }
    static StaticColliderRect rectOf(uint64_t key);

    bool lookAgain(const World& world);
    std::vector<JPH::BodyID> takeChanged();
    void destroy(JPH::BodyID id);
    std::vector<StaticCapsule> collect(uint64_t key) const;
    std::vector<JPH::BodyCreationSettings> bodiesOf(const std::vector<StaticCapsule>& capsules) const;
    bool make(uint64_t key);  // true: something stands there (made now, or by another query meanwhile)
    template <class Visit>
    void visit(const JPH::AABox& box, Visit&& each) const;  // the squares whose things may touch the box
    std::vector<std::pair<float, uint64_t>> missingAlong(JPH::Vec3 from, JPH::Vec3 to, JPH::Vec3 extent, float until) const;

    JPH::PhysicsSystem& system_;
    JPH::ObjectLayer layer_;
    std::vector<std::pair<std::string, std::shared_ptr<const StaticColliderField>>> fields_;
    float reach_ = 0.0f;
    double clock_ = 0.0, trimmed_ = 0.0;  // s of simulated time
    std::unordered_map<uint64_t, std::unique_ptr<Square>> squares_;
    std::atomic<size_t> loaded_{0};
    std::atomic<uint64_t> made_{0};  // squares so far
    mutable std::shared_mutex mutex_;  // squares_, and the bodies: changed only while no query looks at them
};

// Everything the ground is made of. Locks are taken in this order: placed things, then terrains.
class GroundBodies {
public:
    GroundBodies(JPH::PhysicsSystem& system, JPH::ObjectLayer layer, uint64_t memoryLimit) : terrains(system, layer, memoryLimit), placed(system, layer), system_(system) {}

    TerrainBodies terrains;
    PlacedBodies placed;

    bool partial() const { return terrains.streaming() || placed.any(); }  // not all of it is there without asking
    struct Reading {
        std::shared_lock<std::shared_mutex> placed, terrains;
    };
    // Held by a query while it looks at the bodies: another thread's query adds some only between them.
    Reading reading() const {
        Reading r;
        r.placed = placed.reading();
        r.terrains = terrains.reading();
        return r;
    }
    template <class Cast>
    void nearest(JPH::Vec3 from, JPH::Vec3 to, JPH::Vec3 extent, Cast&& cast) {
        placed.nearest(from, to, extent, [&] {
            float hit = 2.0f;
            terrains.nearest(from, to, extent, [&] { return hit = cast(); });
            return hit;
        });
    }
    void need(const JPH::AABox& box, JPH::Vec3 velocity, float dt);
    void needForBodies(float dt);  // the active bodies, before a step of dt
    void needBox(const JPH::AABox& box) {
        terrains.needBox(box);
        placed.needBox(box);
    }
    void needSweep(JPH::Vec3 from, JPH::Vec3 to, JPH::Vec3 extent) {
        terrains.needSweep(from, to, extent);
        placed.needSweep(from, to, extent);
    }
    void trim(float dt) {
        terrains.trim(dt);
        placed.trim(dt);
    }
    size_t loaded() const { return terrains.loaded() + placed.loaded(); }

private:
    JPH::PhysicsSystem& system_;
};

}  // namespace me::physics
