#pragma once
// What the soft bodies of a physics world (me/physics/SoftBodies.h) need from it. Private to the package: Jolt types.
// clang-format off
#include <Jolt/Jolt.h>
// clang-format on
#include <Jolt/Core/JobSystem.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <functional>
#include <memory>

#include "PlacedBodies.h"
#include "me/physics/SoftBodies.h"

namespace me {

struct SoftBodyHost {
    bool server = false;
    JPH::PhysicsSystem* system = nullptr;
    JPH::JobSystem* jobs = nullptr;
    const JPH::BroadPhaseLayerInterface* broadPhaseLayers = nullptr;
    const JPH::ObjectVsBroadPhaseLayerFilter* objectVsBroadPhase = nullptr;
    const JPH::ObjectLayerPairFilter* pairs = nullptr;
    unsigned maxBodies = 1024;
    // the object layer of something that moves on a collision layer
    JPH::ObjectLayer (*movingLayer)(uint32_t layer) = nullptr;
    // Colliders of these two entities never touch (Collider.ignore). Called from the simulation's threads.
    std::function<bool(EntityId, EntityId)> passThrough;
    // Clients: characters that are no bodies of `system` (the predicted one).
    using Character = std::function<void(EntityId, const JPH::Shape&, JPH::RVec3Arg, JPH::QuatArg, JPH::ObjectLayer)>;
    std::function<void(const Character&)> characters;
    // Clients: makes sure the ground in the box (terrains, trunks of plants) is in `system`; hold the lock while looking at its bodies.
    std::function<physics::GroundBodies::Reading(const JPH::AABox&)> ground;
};

std::unique_ptr<SoftBodies> createSoftBodies(SoftBodyHost host);

}  // namespace me
