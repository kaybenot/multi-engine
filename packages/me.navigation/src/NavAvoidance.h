#pragma once
// Local avoidance of agents (package me.navigation): optimal reciprocal collision avoidance (ORCA) on the
// ground plane. Every agent picks the velocity closest to the one steering wants that does not hit any
// neighbor within the time horizon, assuming the neighbor does its share; the share follows avoidance
// priorities. Neighbors come from a spatial hash of the previous tick's positions and velocities (a double
// buffer), so every agent can be computed on any thread in any order with the same result.
#include <cstdint>
#include <vector>

#include "me/core/Types.h"

namespace me::nav {

// What one agent (or a static obstacle) looks like to the others: last tick's state.
struct Neighbor {
    double x = 0, z = 0;   // position (exact in a world of any size)
    float vx = 0, vz = 0;  // velocity
    float y = 0;           // height (agents on another floor are not neighbors)
    float radius = 0.4f;
    float weight = 0.5f;   // how much it gives way (0 = never: an obstacle or the most important agent)
    uint32_t id = 0;       // entity: ties of equal distance are broken by it
};

// A uniform grid of cells (cellSize m) over the ground plane, rebuilt every tick from the neighbor table.
class SpatialHash {
public:
    void build(const std::vector<Neighbor>& items, float cellSize);
    // Indices of items within `range` of (x, z), at most maxCount of the nearest (ties: lower id), sorted by
    // distance. Returns how many were written.
    int query(const std::vector<Neighbor>& items, double x, double z, float y, float height, float range, uint32_t self, uint32_t* out, int maxCount) const;

private:
    // offset, so no cell (not even -1, -1) has the key of an empty bucket (~0)
    uint64_t key(int32_t cx, int32_t cz) const {
        return (static_cast<uint64_t>(static_cast<uint32_t>(cx) + 0x40000000u) << 32) | (static_cast<uint32_t>(cz) + 0x40000000u);
    }
    uint32_t slot(uint64_t k) const;
    float cellSize_ = 4.0f;
    uint32_t mask_ = 0;
    std::vector<uint64_t> keys_;      // open addressing: cell key per bucket (~0 = empty)
    std::vector<uint32_t> start_, count_;
    std::vector<uint32_t> items_;     // item indices grouped by cell
    std::vector<uint32_t> scratch_;   // the bucket of every item (build)
};

struct OrcaParams {
    float timeHorizon = 1.5f;   // s ahead agents look
    float timeStep = 0.05f;     // the tick (collisions already happening are solved within it)
};

// ORCA: the new velocity of an agent at (x, z) with velocity v, radius r, wanting `preferred`, at most
// maxSpeed, among `neighbors` (indices into items). selfWeight: its share of avoiding (0..1).
Vec3 orcaVelocity(double x, double z, Vec3 v, float r, float selfWeight, Vec3 preferred, float maxSpeed, const std::vector<Neighbor>& items,
                  const uint32_t* neighbors, int count, const OrcaParams& params);

// Separation only (far from players, NavQuality::Separation): pushes away from overlapping neighbors.
Vec3 separationVelocity(double x, double z, float r, Vec3 preferred, float maxSpeed, const std::vector<Neighbor>& items, const uint32_t* neighbors,
                        int count);

}  // namespace me::nav
