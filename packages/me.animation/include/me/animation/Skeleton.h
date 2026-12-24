#pragma once
// The skeleton of a skinned model: Library/Imported/<id>.skel, written by the model importer
// next to the model's .mesh (whose SkinVertex::joints index these bones). Version 2 adds what the bones are
// (the humanoid profile and named chains) and their joint limits, baked from the model's settings and rig
// (docs/design/animation-studio.md): one kind of skeleton, the profile only turns on presets. Version 3 adds the hit
// capsules set in the rig (docs/design/rig-hit-capsules.md) and the direction a ball joint's cone is measured towards.
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "me/animation/AnimMath.h"
#include "me/animation/HumanBones.h"
#include "me/animation/JointLimits.h"

namespace me::anim {

struct Bone {
    std::string name;
    uint32_t nameHash = 0;     // nameHash(name)
    int32_t parent = -1;       // index of the parent bone (always smaller), -1 = a root
    BoneTransform rest;        // relative to the parent when no clip moves the bone
    Mat34 inverseBind;         // model space (bind pose) -> bone space
    // Box around the vertices this bone moves, in bone space (empty when min > max): the posed
    // model's bounds are these boxes moved by the pose (no per-vertex work on the CPU).
    Vec3 boundsMin{1, 1, 1}, boundsMax{-1, -1, -1};

    bool hasBounds() const { return boundsMin.x <= boundsMax.x; }
};

// A capsule fixed to a bone: a segment in the bone's space and a radius (HitCapsules.h).
struct BoneCapsule {
    int bone = -1;
    Vec3 a, b;
    float radius = 0.0f;
};

struct Skeleton {
    std::vector<Bone> bones;  // parents before children
    // The humanoid profile: the bone of each HumanBone (-1: none). All -1: not a humanoid.
    std::array<int32_t, kHumanBones> humanoid = emptyHumanoid();
    std::vector<BoneChainDef> chains;  // named chains (tails, tentacles, a quadruped's legs)
    std::vector<JointLimit> limits;    // empty, or one per bone (from the model's rig)
    // Hit capsules set in the model's rig, instead of the one made from the bone's box: any number per bone; radius 0:
    // that bone has none. Bones without an entry keep their automatic one, or have none when autoCapsules is false.
    std::vector<BoneCapsule> capsules;
    bool autoCapsules = true;

    int find(std::string_view name) const;  // -1 when missing
    int findHash(uint32_t hash) const;
    bool hasHumanoid() const;
    int human(HumanBone b) const { return humanoid[static_cast<size_t>(b)]; }
    // The limit of a bone, or null when it has none.
    const JointLimit* limit(int bone) const {
        return bone >= 0 && static_cast<size_t>(bone) < limits.size() && limits[static_cast<size_t>(bone)].any() ? &limits[static_cast<size_t>(bone)] : nullptr;
    }
    static std::array<int32_t, kHumanBones> emptyHumanoid() {
        std::array<int32_t, kHumanBones> a;
        a.fill(-1);
        return a;
    }
};

// 3: hit capsules from the rig, JointLimit::swingAxis. 2: the humanoid profile, chains and joint limits. Older files are
// still read (without what they lack).
inline constexpr uint32_t kSkeletonFileVersion = 3;
bool writeSkeleton(const std::filesystem::path& path, const Skeleton& skeleton, std::string* error = nullptr);
bool readSkeleton(const std::filesystem::path& path, Skeleton& skeleton, std::string* error = nullptr);
// The format version of a .skel file (0: missing or not one): the model importer makes older ones again.
uint32_t skeletonFileVersion(const std::filesystem::path& path);

}  // namespace me::anim
