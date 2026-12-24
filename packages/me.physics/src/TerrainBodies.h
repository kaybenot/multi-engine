#pragma once
// The terrains of a physics world (package me.terrain): static height fields made from their collision files
// (Library/Imported/<id>.hcol, written by the editor). Jolt types: only for the package's own sources.
//
// Small worlds have the collision of all their terrains all the time. When it would take more than
// PhysicsSettings::terrainCollisionMemory, only terrains something needs are in memory:
//   - under bodies that move and characters: read in the background while they are still on their way there,
//     and at once if they were faster (a teleport);
//   - what a query reaches: read before it answers, so rays and overlaps find what they would find if
//     everything were loaded.
// Beyond the limit those not needed for the longest time are dropped. Sleeping bodies do not need the ground
// they lie on: it comes back before the step in which they wake up. (One that another body wakes in the middle
// of a step falls for the rest of that step.)
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <utility>
#include <vector>

// clang-format off
#include <Jolt/Jolt.h>
// clang-format on
#include <Jolt/Geometry/AABox.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include "me/assets/AssetManager.h"
#include "me/core/Types.h"
#include "me/physics/LiveHeightFields.h"

namespace me::physics {

// The shape, shared by every physics world of the process and made again when the file changes (the terrain
// was sculpted and saved).
struct HeightFieldShapeAsset {
    JPH::RefConst<JPH::Shape> shape;
};
// How large a terrain is, without its heights.
struct HeightFieldInfoAsset {
    uint32_t samples = 0;
    float cellSize = 1.0f;
    float minHeight = 0.0f, maxHeight = 0.0f;
};
// `jolt`: makes Jolt ready (a job thread may be the first to make a shape).
void registerHeightFieldLoaders(AssetManager& manager, void (*jolt)());
void unregisterHeightFieldLoaders(AssetManager& manager);

class TerrainBodies {
public:
    // `memoryLimit`: bytes (0: everything stays loaded). `layer`: the object layer of the bodies.
    TerrainBodies(JPH::PhysicsSystem& system, JPH::ObjectLayer layer, uint64_t memoryLimit) : system_(system), layer_(layer), limit_(memoryLimit) {}
    ~TerrainBodies();
    TerrainBodies(const TerrainBodies&) = delete;
    TerrainBodies& operator=(const TerrainBodies&) = delete;

    // ---- every sync: the terrains of the world
    void beginSync();
    // At the entity's position, never rotated (terrains tile). `wake`: called with a body that is about to go
    // away or to change (what lies on it falls).
    template <class Wake>
    void sync(EntityId e, uint64_t asset, const WorldPosition& position, float friction, Wake&& wake) {
        LiveHeightField live;
        const LiveHeightFields* changed = liveHeightFields();
        const bool isLive = changed && changed->find(asset, live);
        if (const JPH::BodyID old = update(e, isLive ? live.original : asset, position, friction); !old.IsInvalid()) {
            wake(old);
            destroy(old);
        }
        updateLive(e, isLive ? asset : 0, live);
    }
    template <class Wake>
    void endSync(Wake&& wake) {
        for (const JPH::BodyID id : takeUnseen()) {
            wake(id);
            destroy(id);
        }
        finishSync();
    }

    // ---- what is needed now (only when not everything is loaded: cheap otherwise)
    // Something is at `box` and moves with `velocity`: what is there within `dt` is loaded before this returns.
    void need(const JPH::AABox& box, JPH::Vec3 velocity, float dt);
    // The active bodies, before a step of dt.
    void needForBodies(float dt);
    // A query looks at this box, or sweeps `extent` around a line (all of it is loaded before this returns).
    void needBox(const JPH::AABox& box);
    void needSweep(JPH::Vec3 from, JPH::Vec3 to, JPH::Vec3 extent);
    // Held by a query while it looks at the bodies: another thread's query adds a terrain only between them.
    std::shared_lock<std::shared_mutex> reading() const { return streaming_ ? std::shared_lock(mutex_) : std::shared_lock<std::shared_mutex>(); }
    // The nearest hit of a sweep: `cast` looks (returns the fraction of the way to the nearest hit, > 1: none)
    // and is asked again only while a terrain that is not loaded could be hit before that.
    template <class Cast>
    void nearest(JPH::Vec3 from, JPH::Vec3 to, JPH::Vec3 extent, Cast&& cast) {
        if (!streaming_) {
            cast();
            return;
        }
        std::vector<std::pair<float, uint32_t>> missing = missingAlong(from, to, extent);
        size_t next = 0;
        for (;;) {
            const float hit = [&] {
                const auto lock = reading();
                return cast();
            }();
            if (next == missing.size() || hit <= missing[next].first) return;
            load(missing[next++].second);
        }
    }
    // Drops what is over the limit (after a step, or once a tick on a client).
    void trim(float dt);

    // The entity's body, loaded if it is not (a joint to a terrain); invalid: it is no terrain with collision.
    JPH::BodyID bodyOf(EntityId e);
    bool has(EntityId e) const { return byEntity_.count(e) != 0; }
    size_t loaded() const { return loaded_.load(std::memory_order_relaxed); }
    uint64_t bytes() const { return bytes_.load(std::memory_order_relaxed); }
    bool streaming() const { return streaming_; }

private:
    struct Tile {
        EntityId entity = kInvalidEntity;
        uint64_t asset = 0;
        WorldPosition position;
        float friction = 0.0f;
        uint32_t samples = 0;  // a side
        float size = 0.0f, minHeight = 0.0f, maxHeight = 0.0f;
        uint64_t estimate = 0;  // bytes its shape will take
        uint64_t infoVersion = 0;
        AssetRef<HeightFieldShapeAsset> ref;  // held while it is loading or loaded
        uint64_t version = 0;                 // of the shape the body was made from
        uint64_t bytes = 0;
        uint64_t live = 0;         // the id of a changed copy (me/physics/LiveHeightFields.h); asset: what it was made from
        uint64_t liveVersion = 0;  // of the copy the body has
        JPH::BodyID body;
        bool seen = false;
        std::atomic<double> used{0.0};  // clock_ when it was last needed
    };

    JPH::BodyID update(EntityId e, uint64_t asset, const WorldPosition& position, float friction);
    // The ground was changed while the game runs (live: 0, it is as in its file).
    void updateLive(EntityId e, uint64_t live, const LiveHeightField& field);
    // The shape of a tile with what changed since `since`; nothing changed: `shape` itself. `changed`: where (local space).
    static JPH::RefConst<JPH::Shape> changedShape(const Tile& t, const JPH::RefConst<JPH::Shape>& shape, uint64_t since, JPH::AABox* changed);
    std::vector<JPH::BodyID> takeUnseen();
    void finishSync();
    void destroy(JPH::BodyID id);
    bool makeBody(Tile& t);     // from t.ref (lock held)
    void load(uint32_t index);  // now
    void collectMissing(const JPH::AABox& box, std::vector<uint32_t>& missing);  // touched, and without a body
    void loadAll(std::vector<uint32_t>& missing);                                  // now, on all cores
    void ask(uint32_t index);   // in the background
    void rebuildGrid();
    static bool overlaps(const Tile& t, const JPH::AABox& box);
    template <class Visit>
    void visit(const JPH::AABox& box, Visit&& each) const;
    std::vector<std::pair<float, uint32_t>> missingAlong(JPH::Vec3 from, JPH::Vec3 to, JPH::Vec3 extent);
    static uint64_t cellKey(int x, int z) { return uint64_t{static_cast<uint32_t>(x)} << 32 | static_cast<uint32_t>(z); }

    JPH::PhysicsSystem& system_;
    JPH::ObjectLayer layer_;
    uint64_t limit_;
    bool streaming_ = false;  // changes in finishSync() only
    bool gridDirty_ = false;
    double clock_ = 0.0;  // s of simulated time
    std::vector<std::unique_ptr<Tile>> tiles_;
    std::unordered_map<EntityId, uint32_t> byEntity_;
    // which terrains are in a square of the ground (streaming only; squares as large as the largest terrain)
    std::unordered_map<uint64_t, std::vector<uint32_t>> grid_;
    float gridCell_ = 1.0f;
    std::atomic<size_t> loaded_{0};
    std::atomic<uint64_t> bytes_{0};
    // Queries come from several threads: what they load goes in under the lock (tiles_, byEntity_ and grid_
    // change only in the sync, when nobody asks).
    mutable std::shared_mutex mutex_;
};

}  // namespace me::physics
