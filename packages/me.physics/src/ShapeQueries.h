#pragma once
// Queries that return everything they hit. Jolt types: only for the package's own sources.
#include <algorithm>
#include <cstddef>

// clang-format off
#include <Jolt/Jolt.h>
// clang-format on
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include "me/physics/PhysicsWorld.h"

namespace me::physics {

// How far a query looks. A game asks for "everything in that direction" with infinity or the largest float: Jolt multiplies
// the direction by it, and what it computes from that is no number any more. This is farther than any world reaches.
constexpr float kFarthest = 1.0e8f;
inline float farthest(float maxDistance) { return std::min(maxDistance, kFarthest); }

// Both write up to `capacity` hits, each entity once (its nearest), nearest first (then by entity), and return how many.
size_t rayHits(const JPH::PhysicsSystem& system, const WorldPosition& origin, Vec3 direction, float maxDistance, const JPH::ObjectLayerFilter& layers,
               const JPH::BodyFilter& bodies, RaycastHit* out, size_t capacity);
// `start`: where the shape's center of mass is.
size_t castHits(const JPH::PhysicsSystem& system, const JPH::Shape& shape, JPH::RMat44Arg start, Vec3 direction, float maxDistance,
                const JPH::ObjectLayerFilter& layers, const JPH::BodyFilter& bodies, RaycastHit* out, size_t capacity);

}  // namespace me::physics
