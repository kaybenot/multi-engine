#pragma once
// Joint limits of a skeleton's bones: how far a bone may turn away from its rest pose. Set in a rig (.rig,
// Rig.h) and baked into the skeleton (.skel v2), so the editor's posing and run-time IK (AnimationIk) keep
// elbows and knees bending the right way. Pure functions on a bone's local rotation; no world, no editor.
//
// A limit works on the bone's turn relative to its rest pose, in the bone's own frame:
//   local rotation = rest rotation * delta
// (delta is what limitRotation clamps). Axes are in that frame: for a Mixamo-style rig whose bones point
// along +Y, a ball joint's twist axis is +Y. Angles are radians here and degrees in files.
#include <cstdint>
#include <string_view>

#include "me/animation/AnimMath.h"

namespace me::anim {

enum class JointType : uint8_t {
    Free,   // no limit on the rotation (locks and stiffness still apply)
    Hinge,  // turns only about `axis`, between minAngle and maxAngle (elbows, knees, fingers)
    Ball,   // a cone of swing around `axis` (swing[0] towards swingAxis, swing[1] across) and a twist range about it
};
const char* jointTypeName(JointType t);  // "free", "hinge", "ball"
bool jointTypeFrom(std::string_view name, JointType& out);

struct JointLimit {
    JointType type = JointType::Free;
    Vec3 axis{0, 1, 0};        // hinge: the axis it turns about; ball: the bone's direction (twist axis)
    float minAngle = 0.0f;     // hinge: radians, positive = the right-hand turn about axis
    float maxAngle = 0.0f;
    Vec3 swingAxis{0, 0, 0};   // ball: the direction swing[0] is measured towards (zero: swingAxisOf(axis))
    float swing[2] = {0, 0};   // ball: half-angles of the cone (radians) towards swingAxis and across it
    float twistMin = 0.0f;     // ball: radians about axis
    float twistMax = 0.0f;
    bool lockRotation[3] = {false, false, false};     // no turn about the bone's local x / y / z
    bool lockTranslation[3] = {false, false, false};  // the local position keeps its rest value on that axis
    float stiffness = 1.0f;    // 0..1: how much the bone takes part in full-body pulls (1: fully)

    // Whether it changes anything (a default limit is no limit).
    bool any() const;
};

// The direction a ball joint's cone is measured from (swing[0]) when the limit does not set one:
// perpendicular to `axis`, chosen the same way everywhere (the rig editor draws it, limitRotation uses it).
Vec3 swingAxisOf(Vec3 axis);
// The limit's own swing direction (swingAxis made perpendicular to axis), or swingAxisOf(axis).
Vec3 swingAxisOf(const JointLimit& limit);

// `delta` (the turn from the rest pose, in the bone's frame) split into a twist about `axis` and the swing
// left: delta = swing * twist.
void swingTwist(Quat delta, Vec3 axis, Quat& swing, Quat& twist);

// The signed angle of a twist about `axis` (radians, -pi..pi).
float twistAngle(Quat twist, Vec3 axis);

// A bone's local rotation brought within its limit. `rest` is the bone's rest rotation.
Quat limitRotation(const JointLimit& limit, Quat rest, Quat local);
// A bone's local position with the locked axes put back to the rest position.
Vec3 limitTranslation(const JointLimit& limit, Vec3 rest, Vec3 local);
// Whether a local rotation is at (or past) one of the limit's ends, within `tolerance` radians: the editor
// colours such a joint.
bool atLimit(const JointLimit& limit, Quat rest, Quat local, float tolerance = 0.01f);

}  // namespace me::anim
