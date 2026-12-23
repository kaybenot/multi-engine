#include "BodySettings.h"

#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>

#include <algorithm>
#include <cmath>
#include <string_view>

#include "me/core/Hash.h"

namespace me::physics {

namespace {

float finiteOr(float v, float fallback) { return std::isfinite(v) ? v : fallback; }
float atLeast0(float v) { return std::max(0.0f, finiteOr(v, 0.0f)); }
// 0 = no limit: a speed whose square is still a float
float speedLimit(float v) { return v > 0.0f && v < 1.0e18f ? v : 1.0e18f; }

uint64_t hashFloats(std::initializer_list<float> values) {
    return fnv1a64(std::string_view(reinterpret_cast<const char*>(values.begin()), values.size() * sizeof(float)));
}

}  // namespace

JPH::RefConst<JPH::Shape> withCenterOfMass(JPH::RefConst<JPH::Shape> shape, const RigidBody& rb, Vec3 scale) {
    const JPH::Vec3 offset(finiteOr(rb.centerOfMass.x * scale.x, 0.0f), finiteOr(rb.centerOfMass.y * scale.y, 0.0f), finiteOr(rb.centerOfMass.z * scale.z, 0.0f));
    if (!shape || offset == JPH::Vec3::sZero()) return shape;
    const auto moved = JPH::OffsetCenterOfMassShapeSettings(offset, shape).Create();
    return moved.HasError() ? shape : moved.Get();
}

JPH::EAllowedDOFs allowedAxes(const RigidBody& rb) {
    // RigidBody.lockAxes has Jolt's bits: moving along x, y, z, then turning around them
    static_assert(static_cast<int>(JPH::EAllowedDOFs::TranslationX) == 1 && static_cast<int>(JPH::EAllowedDOFs::RotationZ) == 1 << 5);
    auto allowed = static_cast<JPH::EAllowedDOFs>(~rb.lockAxes & 0x3Fu);
    if (rb.lockRotation) allowed &= ~(JPH::EAllowedDOFs::RotationX | JPH::EAllowedDOFs::RotationZ);
    return allowed & JPH::EAllowedDOFs::All;
}

JPH::MassProperties massOf(const RigidBody& rb, const JPH::Shape& shape) {
    JPH::MassProperties mass = shape.GetMassProperties();
    if (rb.mass > 0.0f && std::isfinite(rb.mass)) {
        if (mass.mMass > 0.0f) mass.ScaleToMass(rb.mass);
        else mass.mMass = rb.mass;
    }
    if (!(mass.mMass > 0.0f)) mass.mMass = 1.0f;  // (a shape without a volume)
    const float scale = finiteOr(rb.inertiaScale, 1.0f);
    if (scale > 0.0f && scale != 1.0f) mass.mInertia *= scale;
    mass.mInertia(3, 3) = 1.0f;
    return mass;
}

void applyMass(JPH::Body& body, const RigidBody& rb) {
    const JPH::EAllowedDOFs allowed = allowedAxes(rb);
    if (!body.IsDynamic() || allowed == JPH::EAllowedDOFs::None) return;
    JPH::MotionProperties& mp = *body.GetMotionProperties();
    mp.SetMassProperties(allowed, massOf(rb, *body.GetShape()));
    if (std::isfinite(rb.minInertia) && rb.minInertia > 0.0f)
        mp.SetInverseInertia(JPH::Vec3::sMin(mp.GetInverseInertiaDiagonal(), JPH::Vec3::sReplicate(1.0f / rb.minInertia)), mp.GetInertiaRotation());
    // what it did along an axis that is locked now ends
    mp.SetLinearVelocityClamped(mp.GetLinearVelocity());
    mp.SetAngularVelocityClamped(mp.GetAngularVelocity());
}

uint64_t massKey(const RigidBody& rb) {
    return hashCombine(hashCombine(hashFloats({rb.mass, rb.minInertia, rb.inertiaScale}), rb.lockAxes), rb.lockRotation);
}

SurfaceValues surfaceOf(const RigidBody* rb, const PhysicsSurface* surface, const PhysicsSettings& settings) {
    if (surface) return {atLeast0(surface->friction), atLeast0(surface->restitution)};
    if (rb) return {atLeast0(rb->friction), atLeast0(rb->restitution)};
    return {settings.defaultFriction, settings.defaultRestitution};
}

void tuneBody(JPH::BodyInterface& bodies, const JPH::BodyLockInterface& locks, JPH::BodyID id, const RigidBody* rb, SurfaceValues surface) {
    bool dynamic = false;
    {
        JPH::BodyLockWrite lock(locks, id);
        if (!lock.Succeeded()) return;
        JPH::Body& body = lock.GetBody();
        body.SetFriction(surface.friction);
        body.SetRestitution(surface.restitution);
        dynamic = body.IsDynamic();
        if (!rb || body.IsStatic()) return;
        // a kinematic body touches static and other kinematic ones only when somebody wants to know
        body.SetCollideKinematicVsNonDynamic(body.IsKinematic() && rb->reportContacts != 0);
        if (!dynamic) return;
        body.SetApplyGyroscopicForce(rb->gyroscopic != 0);
        body.SetEnhancedInternalEdgeRemoval(rb->smoothContacts != 0);
        if (body.GetAllowSleeping() != (rb->allowSleep != 0)) body.SetAllowSleeping(rb->allowSleep != 0);
        JPH::MotionProperties& mp = *body.GetMotionProperties();
        mp.SetLinearDamping(atLeast0(rb->linearDamping));
        mp.SetAngularDamping(atLeast0(rb->angularDamping));
        mp.SetGravityFactor(finiteOr(rb->gravityScale, 1.0f));
        mp.SetMaxLinearVelocity(speedLimit(rb->maxSpeed));
        mp.SetMaxAngularVelocity(speedLimit(rb->maxAngularSpeed));
        mp.SetNumVelocityStepsOverride(std::min(rb->iterations, 255u));  // (Jolt keeps 8 bits)
        mp.SetNumPositionStepsOverride(std::min(rb->positionIterations, 255u));
    }
    bodies.SetMotionQuality(id, rb->continuous ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete);
}

uint64_t tuningKey(const RigidBody* rb, SurfaceValues surface) {
    uint64_t h = hashFloats({surface.friction, surface.restitution});
    if (!rb) return h;
    h = hashCombine(h, hashFloats({rb->linearDamping, rb->angularDamping, rb->gravityScale, rb->maxSpeed, rb->maxAngularSpeed}));
    const uint32_t flags = (rb->allowSleep ? 1u : 0u) | (rb->gyroscopic ? 2u : 0u) | (rb->smoothContacts ? 4u : 0u) | (rb->continuous ? 8u : 0u) |
                           (rb->reportContacts ? 16u : 0u);
    return hashCombine(hashCombine(h, flags), hashCombine(rb->iterations, rb->positionIterations));
}

}  // namespace me::physics
