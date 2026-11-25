#pragma once
// Inverse kinematics on a skeleton's local pose: two-bone (arms, legs, with a pole for the elbow /
// knee), FABRIK and CCD for longer chains. No editor and no world: the retargeting, the Animation
// window's posing and a future run-time IK package use the same solvers. Positions are in the
// skeleton's model space; the pose is changed in place (rotations only, bone lengths kept).
#include <vector>

#include "me/animation/Skeleton.h"

namespace me::anim {

// The rotation that turns direction a into direction b (both need not be unit length).
Quat rotationBetween(Vec3 a, Vec3 b);

// Turns a bone by `delta` in model space (its children follow). `model` is updated (localToModel).
void rotateBoneModel(const Skeleton& skeleton, std::vector<BoneTransform>& local, std::vector<Mat34>& model, int bone, Quat delta);

// Two-bone IK: `upper` (shoulder / hip), `lower` (elbow / knee) and `end` (hand / foot, a child of lower)
// so that end reaches `target`; the middle joint bends towards `pole`. A target out of reach is
// approached in a straight line. Returns whether it was reached (within 1 mm).
bool solveTwoBone(const Skeleton& skeleton, std::vector<BoneTransform>& local, int upper, int lower, int end, Vec3 target, Vec3 pole);

// FABRIK on a chain (bones from its start to its end, each the parent of the next): the end reaches
// `target`. Returns the distance left.
float solveFabrik(const Skeleton& skeleton, std::vector<BoneTransform>& local, const std::vector<int>& chain, Vec3 target, int iterations = 16,
                  float tolerance = 1e-3f);

// CCD on a chain (the same order): each bone from the end up turns towards the target.
float solveCcd(const Skeleton& skeleton, std::vector<BoneTransform>& local, const std::vector<int>& chain, Vec3 target, int iterations = 16,
               float tolerance = 1e-3f);

// The bones from `start` down to `end` (end a descendant of start), start first; empty when end is not below start.
std::vector<int> boneChain(const Skeleton& skeleton, int start, int end);

}  // namespace me::anim
