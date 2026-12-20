#pragma once
// The bones of a person (the humanoid profile) and named bone chains: what a skeleton's bones are, for
// tools and features that need to know (retargeting, mirroring, body-region masks, rig templates). A
// skeleton (.skel v2) carries its profile and chains; skeletons without a profile work the same, they
// just do not get those presets.
#include <cstddef>
#include <cstdint>
#include <string>

namespace me::anim {

enum class HumanBone : uint8_t {
    Hips, Spine, Chest, UpperChest, Neck, Head,
    LeftShoulder, LeftUpperArm, LeftLowerArm, LeftHand,
    RightShoulder, RightUpperArm, RightLowerArm, RightHand,
    LeftUpperLeg, LeftLowerLeg, LeftFoot, LeftToes,
    RightUpperLeg, RightLowerLeg, RightFoot, RightToes,
    Count
};
inline constexpr size_t kHumanBones = static_cast<size_t>(HumanBone::Count);
const char* humanBoneName(HumanBone b);  // "Hips", "LeftUpperArm", ...
// Bones a humanoid needs (the others are optional: upper chest, shoulders, neck, toes).
bool humanBoneRequired(HumanBone b);

struct BoneChainDef {
    std::string name, start, end;  // end: a descendant of start
};

}  // namespace me::anim
