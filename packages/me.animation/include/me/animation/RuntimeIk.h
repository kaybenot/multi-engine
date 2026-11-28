#pragma once
// Run-time IK of package me.animation (AnimationIk) and the aim of a running action (AnimationAim): the client's
// AnimationSystem runs them on the pose it shows, in the model's space (before the entity's Transform). Pure (no
// world): tests and tools call them directly. The solvers are the editor's (IkSolvers.h).
#include <vector>

#include "me/animation/AnimationComponents.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

// One goal of AnimationIk with its bone found, its target and pole in the model's space and its weight as reached
// this frame.
struct IkGoalSolve {
    uint32_t solver = kAnimationIkOff;
    int bone = -1;
    int chain = 0;  // how many bones turn (0: defaultIkChain)
    bool hasPole = false;
    Vec3 target, pole;
    Vec3 axis{0, 1, 0};
    float weight = 0.0f;
};

// How many bones a solver turns when the goal does not say (AnimationIkGoal::chain 0): TwoBone 2, Chain and Ccd 3,
// Aim 1.
int defaultIkChain(uint32_t solver);

// The aim of an action on a pose: each bone (parents before children) turns in the model's space, about its own
// joint, by aimBoneRotation(pitch, yaw, weights[i]); the bones below follow. `model` is the pose's model space on
// return.
void applyAimPose(const Skeleton& skeleton, std::vector<BoneTransform>& local, std::vector<Mat34>& model, const int* bones, const float* weights,
                  int count, float pitch, float yaw);

// Solves one goal and blends the result into `local` by the goal's weight. `scratch` and `model` are buffers the
// caller keeps (no allocation once they have grown). False: the goal could not be solved (no such bones).
bool applyIkGoal(const Skeleton& skeleton, std::vector<BoneTransform>& local, std::vector<BoneTransform>& scratch, std::vector<Mat34>& model,
                 const IkGoalSolve& goal);

}  // namespace me::anim
