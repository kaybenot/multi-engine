// clang-format off
#include <Jolt/Jolt.h>
// clang-format on
#include "PathJoint.h"

#include <algorithm>
#include <cmath>

namespace me {

namespace {

JPH::Vec3 toJolt(Vec3 v) { return JPH::Vec3(v.x, v.y, v.z); }
JPH::Quat toJolt(const Quat& q) { return JPH::Quat(q.x, q.y, q.z, q.w).Normalized(); }

// The curve as Jolt asks for it. Its "fraction" is meters from the lower limit: motors aim in meters, and the ends of the
// path, where Jolt stops the body, are the limits.
class JoltPath final : public JPH::PathConstraintPath {
public:
    JoltPath(std::shared_ptr<const SplineCurve> curve, float lo, float hi, bool loops) : curve_(std::move(curve)), lo_(lo), hi_(hi) { SetIsLooping(loops); }

    float GetPathMaxFraction() const override { return hi_ - lo_; }

    float GetClosestPoint(JPH::Vec3Arg position, float hint) const override {
        const Vec3 p{position.GetX(), position.GetY(), position.GetZ()};
        const float length = hi_ - lo_;
        const float lo = IsLooping() ? lo_ - length : lo_, hi = IsLooping() ? hi_ + length : hi_;
        float s = curve_->closestFrom(p, lo_ + hint, lo, hi);
        // far off its place: game code put the body elsewhere, look everywhere
        if (const float off = distanceSq(curve_->at(s).position, p); off > 1.0f) {
            float other = curve_->closest(p);
            if (curve_->closed() && other < lo_) other += curve_->length();
            if (curve_->closed() && other > hi_) other -= curve_->length();
            other = std::clamp(other, lo_, hi_);
            if (distanceSq(curve_->at(other).position, p) < 0.25f * off) s = other;
        }
        if (!IsLooping()) return std::clamp(s - lo_, 0.0f, length);
        const float around = std::fmod(s - lo_ + 2.0f * length, length);
        return around;
    }

    void GetPointOnPath(float fraction, JPH::Vec3& position, JPH::Vec3& tangent, JPH::Vec3& normal, JPH::Vec3& binormal) const override {
        const SplinePlace place = curve_->at(lo_ + fraction);
        position = toJolt(place.position);
        tangent = toJolt(place.tangent).Normalized();
        binormal = toJolt(place.up).Cross(tangent).Normalized();
        normal = tangent.Cross(binormal);
    }

private:
    std::shared_ptr<const SplineCurve> curve_;
    float lo_, hi_;
};

}  // namespace

void PathJoint::setLimits(bool limited, float limitMin, float limitMax) {
    lo = 0.0f;
    hi = curve->length();
    loops = curve->closed() && !limited;
    if (!limited) return;
    if (!std::isfinite(limitMin)) limitMin = 0.0f;
    if (!std::isfinite(limitMax)) limitMax = hi;
    if (curve->closed()) {  // any stretch of it, also across the start (-5 .. 5)
        lo = std::clamp(limitMin, -hi, hi);
        hi = std::clamp(limitMax, lo, lo + hi);
    } else {
        lo = std::clamp(limitMin, 0.0f, hi);
        hi = std::clamp(limitMax, lo, hi);
    }
}

float PathJoint::along(const JPH::PathConstraint& c) const { return lo + c.GetPathFraction(); }

float PathJoint::fraction(float at) const {
    if (!loops) return std::clamp(at - lo, 0.0f, hi - lo);
    const float around = std::fmod(at - lo, hi - lo);
    return around < 0.0f ? around + (hi - lo) : around;
}

JPH::Ref<JPH::TwoBodyConstraint> makePathConstraint(const PathJoint& path, PathTurn turn, JPH::Body& connected, JPH::Body& body, Vec3 anchor, float from,
                                                    const Quat& rotation) {
    JPH::PathConstraintSettings s;
    s.mPath = new JoltPath(path.curve, path.lo, path.hi, path.loops);
    s.mPathPosition = toJolt(path.position);
    s.mPathRotation = toJolt(path.rotation);
    s.mPathFraction = path.fraction(from);
    switch (turn) {
        case PathTurn::Free: s.mRotationConstraintType = JPH::EPathRotationConstraintType::Free; break;
        case PathTurn::Keep: s.mRotationConstraintType = JPH::EPathRotationConstraintType::FullyConstrained; break;
        case PathTurn::Roll: s.mRotationConstraintType = JPH::EPathRotationConstraintType::ConstrainAroundTangent; break;
        case PathTurn::Yaw: s.mRotationConstraintType = JPH::EPathRotationConstraintType::ConstrainAroundNormal; break;
        case PathTurn::Pitch: s.mRotationConstraintType = JPH::EPathRotationConstraintType::ConstrainAroundBinormal; break;
        default: s.mRotationConstraintType = JPH::EPathRotationConstraintType::ConstrainToPath; break;
    }
    // Jolt takes where the bodies stand as their place on the path, whatever lies between them. The joint's place is its
    // anchor on the curve: the body stands there while the constraint is made, and the solver takes it there afterwards.
    const JPH::RVec3 position = body.GetPosition();
    const JPH::Quat turned = body.GetRotation();
    const SplinePlace place = path.curve->at(path.lo + s.mPathFraction);
    const JPH::RMat44 connectedFrame = JPH::RMat44::sRotationTranslation(connected.GetRotation(), connected.GetPosition());
    const JPH::Quat there = (connected.GetRotation() * toJolt(rotation)).Normalized();
    const JPH::RVec3 point = connectedFrame * (toJolt(path.position) + toJolt(path.rotation) * toJolt(place.position));
    body.SetPositionAndRotationInternal(point - there * toJolt(anchor), there, false);
    JPH::Ref<JPH::TwoBodyConstraint> constraint = s.Create(connected, body);
    body.SetPositionAndRotationInternal(position, turned, false);
    return constraint;
}

}  // namespace me
