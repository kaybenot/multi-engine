#pragma once
// Posing a skeleton through its rig: what Animation Studio does when the animator drags a limb or turns a bone
// (docs/design/animation-studio.md). Pure functions on a local pose in the skeleton's model space, so tests and
// tools (MCP) run them without the editor:
//
//   dragBone    the bone goes to a point: its rig chain (or the bones above it) solved within the joint
//               limits; with fullBody the body above the chain follows by each bone's stiffness
//   rotateBone  the bone turned (FK), kept within its limit
//
// Both then put pinned bones back where they were pinned (their chains bend to reach) and, with symmetry, mirror
// what changed onto the other side.
#include <vector>

#include "me/animation/Rig.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

struct PosePin {
    int bone = -1;
    Vec3 position;  // model space: where the bone stays
};

struct PoseEditOptions {
    bool limits = true;     // keep to the joint limits (false: the editor's Shift while dragging)
    bool fullBody = false;  // the body above the chain follows (by stiffness) when the chain alone cannot reach
    bool symmetry = false;  // what changed is mirrored onto the other side (needs `mirror`)
    int fallbackChain = 2;  // bones turned when the rig has no chain for the bone (2: two-bone)
    const std::vector<int>* mirror = nullptr;  // mirrorMap() of the skeleton
};

// The rig chain a drag of `bone` moves: one that ends at the bone, else one that contains it (cut at the bone);
// without one, `fallback` bones above it (two-bone when that is 2). Bones top first; `solver` says how to solve.
std::vector<int> chainForBone(const Skeleton& skeleton, const Rig* rig, int bone, int fallback, RigSolver& solver);

// Drags `bone` to `target` (model space). Returns the bones whose transform changed.
std::vector<int> dragBone(const Skeleton& skeleton, const Rig* rig, std::vector<BoneTransform>& pose, int bone, Vec3 target,
                          const std::vector<PosePin>& pins, const PoseEditOptions& options);

// Turns `bone` by `delta` (a rotation in model space about its joint). Returns the bones whose transform changed.
std::vector<int> rotateBone(const Skeleton& skeleton, const Rig* rig, std::vector<BoneTransform>& pose, int bone, Quat delta,
                            const std::vector<PosePin>& pins, const PoseEditOptions& options);

// Pinned bones back at their positions: each pin's chain (from the rig, else two bones above it) is solved to reach
// it, unless that chain contains one of `keep` (the bones the animator is moving: a pin yields to them).
void applyPins(const Skeleton& skeleton, const Rig* rig, std::vector<BoneTransform>& pose, const std::vector<PosePin>& pins,
               const std::vector<int>& keep, bool limits, std::vector<int>& changed);

// The mirror partners of `changed` take the mirrored pose of their partner (bones in the middle mirror themselves);
// the partners are added to `changed`.
void mirrorChanged(const Skeleton& skeleton, const std::vector<int>& mirror, std::vector<BoneTransform>& pose, std::vector<int>& changed);

// Foot roll on a foot control (RigControl::rollHeel = the foot / ankle bone, rollBall = the toes): `roll` radians
// about the foot's side axis. Positive lifts the heel: the foot turns about the ball and the toes stay where they
// are (a step's push-off); negative lifts the toes: the foot turns about the heel (below the ankle at the ball's
// height). The leg's chain reaches the moved ankle. Returns the bones whose transform changed.
std::vector<int> rollFoot(const Skeleton& skeleton, const Rig* rig, std::vector<BoneTransform>& pose, const RigControl& control, float roll,
                          const std::vector<PosePin>& pins, const PoseEditOptions& options);

// The axis of `bone` (its own frame) that points along `modelDirection` in the rest pose: what lookAt aims, e.g.
// the head's forward from the character's forward (+Z for a humanoid facing +Z).
Vec3 aimAxis(const Skeleton& skeleton, int bone, Vec3 modelDirection);

// Look-at: `bones` (top first, e.g. neck then head) turn so that the last one's `aim` axis (its own frame) points at
// `target` (model space), each taking its share of the turn by `weights` (empty: equal shares), within its limit
// when `limits`. Returns the bones whose transform changed.
std::vector<int> lookAt(const Skeleton& skeleton, std::vector<BoneTransform>& pose, const std::vector<int>& bones, Vec3 target, Vec3 aim,
                        const std::vector<float>& weights, bool limits);
// Which way the character faces in model space: from its humanoid profile (forward = side axis x up, the side axis
// from the right leg to the left), else +Z.
Vec3 characterForward(const Skeleton& skeleton);
// The bones a look-at control turns: the control's bone and its parent (the neck for a head), top first.
std::vector<int> lookAtBones(const Skeleton& skeleton, const RigControl& control);

// The model-space position of a bone in a pose.
Vec3 bonePosition(const Skeleton& skeleton, const std::vector<BoneTransform>& pose, int bone);

}  // namespace me::anim
