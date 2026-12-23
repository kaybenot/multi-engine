#pragma once
// How a RigidBody becomes a Jolt body: its mass (RigidBody.mass, inertia, locked axes, center of mass) and the settings that
// change in place while it lives (friction, damping, speed limits, continuous collision detection, ...). Only the package's own
// sources see this header: it uses Jolt types.
#include <cstdint>

// clang-format off
#include <Jolt/Jolt.h>
// clang-format on
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>

#include "me/physics/PhysicsComponents.h"
#include "me/physics/PhysicsSettings.h"

namespace me::physics {

// The shape with its center of mass moved by RigidBody.centerOfMass (the same shape when it is not).
JPH::RefConst<JPH::Shape> withCenterOfMass(JPH::RefConst<JPH::Shape> shape, const RigidBody& rb, Vec3 scale);

// The axes a body may move along and turn around. None: every axis is locked (Jolt simulates no such body: make it kinematic).
JPH::EAllowedDOFs allowedAxes(const RigidBody& rb);

// Mass and moment of inertia of a dynamic body with this shape (RigidBody.mass or the shape's volume, inertiaScale).
JPH::MassProperties massOf(const RigidBody& rb, const JPH::Shape& shape);

// Gives a dynamic body its mass, inertia (minInertia too) and locked axes, for the shape it has. Also after its shape changed.
void applyMass(JPH::Body& body, const RigidBody& rb);
// Changes when applyMass has something to do.
uint64_t massKey(const RigidBody& rb);

// Friction and bounce: of the PhysicsSurface, else of the RigidBody, else the project's.
struct SurfaceValues {
    float friction, restitution;
};
SurfaceValues surfaceOf(const RigidBody* rb, const PhysicsSurface* surface, const PhysicsSettings& settings);

// Everything else of a RigidBody (rb: null for a collider without one). The body must not be locked by the caller.
void tuneBody(JPH::BodyInterface& bodies, const JPH::BodyLockInterface& locks, JPH::BodyID id, const RigidBody* rb, SurfaceValues surface);
uint64_t tuningKey(const RigidBody* rb, SurfaceValues surface);

}  // namespace me::physics
