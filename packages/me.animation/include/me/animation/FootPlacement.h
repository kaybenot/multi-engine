#pragma once
// Automatic foot placement (docs/design/animation-stage3.md): feet that stand on the ground the character walks on
// (stairs, slopes, rocks) instead of on the flat floor the clip was made on. Each client casts a ray down under
// each foot (FootPlacement component; the system in AnimationSystem.cpp), lowers the hips by what the lower foot
// needs, bends the legs with two-bone IK so each ankle keeps its height above the ground found under it, and turns
// the feet to the ground's slope. Cosmetic, like AnimationIk: the server never sees it. Pure (no world): tests and
// tools call these directly.
#include <vector>

#include "me/animation/AnimationComponents.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

// One frame's foot placement in the model's space (the character's ground under its root is y = 0, as in its clips).
struct FootSolve {
    int foot[2] = {-1, -1};   // left, right: the ankle bones (each the end of a two-bone leg)
    int pelvis = -1;          // the bone both legs hang from (moved up and down)
    float offset[2] = {};     // how far each foot goes up (+) or down (-) from where the clip puts it
    Vec3 normal[2] = {{0, 1, 0}, {0, 1, 0}};  // the ground's normal under each foot
    float pelvisOffset = 0.0f;  // how far the hips go down (<= 0)
    float weight = 0.0f;        // 0..1: how much of the placed pose
    bool align = true;          // turn the feet to the slope
    float maxSlope = 0.7854f;   // radians: steeper ground turns the foot this much
};

// The legs of a skeleton: the feet of its humanoid profile, or the bones named by the component (hashes; 0: the
// profile's); the pelvis is the parent of the left upper leg. False: no two-bone legs to place.
bool findFootBones(const Skeleton& skeleton, uint32_t leftHash, uint32_t rightHash, FootSolve& out);

// Places the feet on a pose: `local` changes, `model` is its model space on return (scratch buffers kept by the caller).
// Applied before AnimationIk's goals, which therefore win where both move a leg.
void applyFootPlacement(const Skeleton& skeleton, std::vector<BoneTransform>& local, std::vector<BoneTransform>& scratch,
                        std::vector<Mat34>& model, const FootSolve& solve);

// Where a foot's ray hit the ground, in the model's space.
struct FootGround {
    bool hit = false;
    Vec3 point;
    Vec3 normal{0, 1, 0};
};
// One frame of smoothing (frame-rate independent, rate `speed` per second): each foot's offset and normal move towards
// the ground found under it (no ground: back to the clip), within [-down, up]; the pelvis follows the lower foot.
void stepFootPlacement(FootSolve& solve, const FootGround ground[2], float up, float down, float speed, float dt);

}  // namespace me::anim
