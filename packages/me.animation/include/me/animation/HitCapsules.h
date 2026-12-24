#pragma once
// Hit capsules on bones (docs/design/animation-stage3.md): what a shot or a blade hits of a skinned character, bone by
// bone (a head shot, a hand). The capsules come from the skeleton (one per bone that moves vertices, from the bone's
// box), so every imported model has them without setup; a rig can replace them (docs/design/rig-hit-capsules.md). The server poses bones only when game code asks
// (AnimationServerSystem::hitCapsules, C#: Animation.RaycastBones), at the present or at a moment of lag compensation;
// clients have the pose they show. Pure (no world): tests and tools call these directly.
#include <vector>

#include "me/animation/AnimMath.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

// The automatic capsules: one per bone with a box (Bone::boundsMin / boundsMax, the vertices it moves in the bone's space): along the
// box's longest side, as thick as the average of its two other half sides; the ends stop a radius short of the box's
// ends, so the round caps stay inside it. Bones whose box is thinner than `minRadius` get none (finger tips, helper
// bones that move a few vertices).
std::vector<BoneCapsule> boxCapsules(const Skeleton& skeleton, float minRadius = 0.015f);
// The capsules hits are tested against, in the order of the bones: those of the model's rig (Skeleton::capsules, however
// thin) for the bones that have some there, the automatic one for the others (Skeleton::autoCapsules).
std::vector<BoneCapsule> hitCapsules(const Skeleton& skeleton, float minRadius = 0.015f);

// A capsule on `bone` around everything it and the bones below it move, at rest (a hand with its fingers). False: they
// move no vertices.
bool coverCapsule(const Skeleton& skeleton, int bone, BoneCapsule& out);
// A bone's capsule for its partner on the character's other side: mirrored across the model's x = 0 plane at rest.
BoneCapsule mirrorCapsule(const Skeleton& skeleton, const BoneCapsule& capsule, int partner);

// A capsule in the world (or in the model's space with an identity placement).
struct PlacedCapsule {
    int bone = -1;
    WorldPosition a, b;
    float radius = 0.0f;
};

// The capsules moved by a pose (model-space bone matrices, localToModel) and by the entity's placement (its Transform:
// position, rotation, scale; a non-uniform scale makes the radius follow the largest axis).
void placeCapsules(const std::vector<BoneCapsule>& capsules, const std::vector<Mat34>& model, const WorldPosition& position, Quat rotation, Vec3 scale,
                   std::vector<PlacedCapsule>& out);

struct CapsuleHit {
    int bone = -1;
    int capsule = -1;  // index into the placed capsules
    float distance = 0.0f;
    WorldPosition point;
    Vec3 normal;
};

// Where a ray (radius > 0: a sphere moving along it) first touches a capsule, within maxDistance. A ray that starts
// inside a capsule hits it at distance 0.
bool rayCapsule(Vec3 origin, Vec3 direction, float maxDistance, Vec3 a, Vec3 b, float radius, float& distance);
// The nearest capsule a ray (or a sphere, radius > 0) hits. `direction` need not be normalized.
bool raycastCapsules(const std::vector<PlacedCapsule>& capsules, const WorldPosition& origin, Vec3 direction, float maxDistance, float radius, CapsuleHit& out);
// The capsule nearest to a sphere's center among those it touches (a blade's tip, an explosion's core): false when it
// touches none.
bool overlapCapsules(const std::vector<PlacedCapsule>& capsules, const WorldPosition& center, float radius, CapsuleHit& out);

}  // namespace me::anim
