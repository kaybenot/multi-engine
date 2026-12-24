#pragma once
// JointKind::Path: a body on the curve of a Spline, as Jolt's PathConstraint. Included after <Jolt/Jolt.h>.
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Constraints/PathConstraint.h>

#include <memory>

#include "me/physics/PhysicsComponents.h"
#include "me/world/Spline.h"

namespace me {

struct PathJoint {
    std::shared_ptr<const SplineCurve> curve;
    // The part of the curve the body may use, in meters from its start, and whether it goes round (a closed curve without limits).
    float lo = 0.0f, hi = 0.0f;
    bool loops = false;
    // where the curve is, seen from the connected body (from the world without one)
    Vec3 position;
    Quat rotation;

    // The curve and its limits; null curve: nothing to ride on.
    void setLimits(bool limited, float limitMin, float limitMax);
    // Meters from the start of the curve for a place the constraint reports.
    float along(const JPH::PathConstraint& c) const;
    float fraction(float along) const;  // and back, within the limits
};

// The constraint that keeps `anchor` (in the body's space) on the curve near `from` meters. `rotation`: the body's when it
// is there, in the space of the connected body.
JPH::Ref<JPH::TwoBodyConstraint> makePathConstraint(const PathJoint& path, PathTurn turn, JPH::Body& connected, JPH::Body& body, Vec3 anchor, float from,
                                                    const Quat& rotation);

}  // namespace me
