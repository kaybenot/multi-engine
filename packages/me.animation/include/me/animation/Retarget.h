#pragma once
// Retargeting: animations of one skeleton made into clips of another, offline (the Retarget window,
// the animation_retarget tool): nothing of it runs in a game, the result is an ordinary clip.
//
//   names     a table of bones (source -> target, filled in from normalized names: "mixamorig:LeftArm"
//             and "upperarm_l" do not match, "LeftArm" and "Left_Arm" do); a bone turns by what its
//             source turned relative to the source's rest pose
//   humanoid  the bones of a person (hips, spine, arms, legs ...) found on both skeletons (Mixamo, UE
//             Mannequin, Rigify, VRM, BVH / CMU, by name) or set by hand: the same, plus the rest poses
//             aligned bone by bone (a T-pose and an A-pose agree on where an arm points), the hips'
//             movement scaled by the length of the legs and, optionally, the feet kept where the
//             source's are (two-bone IK)
//   chains    any skeletons (tentacles, tails, wings, quadrupeds' legs): chains of bones (start, end)
//             mapped to chains with another number of bones; a chain's bend is spread along its length
// A profile (.retarget, JSON) keeps the choices; a model's humanoid description and chains live in its
// .meta ("humanoid", "chains").
#include <array>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/animation/AnimationClip.h"
#include "me/animation/Skeleton.h"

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

struct Humanoid {
    std::array<std::string, kHumanBones> bones;  // the skeleton's bone for each (empty: none)
    const std::string& operator[](HumanBone b) const { return bones[static_cast<size_t>(b)]; }
    std::string& operator[](HumanBone b) { return bones[static_cast<size_t>(b)]; }
    size_t mapped() const;
    bool complete() const;  // every required bone is there
    nlohmann::json toJson() const;
    static Humanoid fromJson(const nlohmann::json& j);
};
// The humanoid bones of a skeleton found by their names (empty where nothing fits).
Humanoid detectHumanoid(const Skeleton& skeleton);

// A bone's name made comparable: prefixes ("mixamorig:", "DEF-", "ORG-", "Bip01 ", "J_Bip_C_"...) and
// separators gone, lower case, the side as a trailing ".l" / ".r" ("LeftArm", "Arm_L", "arm.L" -> "arm.l").
std::string normalizeBoneName(std::string_view name);
// Source -> target bones whose normalized names match.
std::vector<std::pair<std::string, std::string>> autoMapNames(const Skeleton& source, const Skeleton& target);

struct BoneChainDef {
    std::string name, start, end;  // end: a descendant of start
};
enum class ChainRotation : uint8_t { Relative, Copy, Off };  // relative to the rest poses / the source's local rotations / none
enum class ChainTranslation : uint8_t { None, Scaled, Absolute };  // the chain start's movement
struct ChainMap {
    std::string source, target;  // chain names
    ChainRotation rotation = ChainRotation::Relative;
    ChainTranslation translation = ChainTranslation::None;
    bool ik = false;  // the end where the source's end is (reach scaled by the chains' lengths)
};

enum class RetargetMode : uint8_t { Names, Humanoid, Chains };
const char* retargetModeName(RetargetMode m);  // "names", "humanoid", "chains"

struct RetargetProfile {
    RetargetMode mode = RetargetMode::Humanoid;
    uint64_t source = 0, target = 0;  // model files (the editor; tools)
    std::vector<std::pair<std::string, std::string>> names;  // names mode: source bone -> target bone
    Humanoid sourceHumanoid, targetHumanoid;                  // humanoid mode
    std::vector<BoneChainDef> sourceChains, targetChains;     // chains mode
    std::vector<ChainMap> chains;
    bool scaleHips = true;  // the hips' movement times target / source leg length (humanoid; names: hip height)
    bool footIk = false;    // humanoid: the feet where the source's are (scaled), two-bone IK on the legs

    nlohmann::json toJson() const;
    static bool fromJson(const nlohmann::json& j, RetargetProfile& out, std::string* error = nullptr);
};
bool readRetargetProfile(const std::filesystem::path& path, RetargetProfile& out, std::string* error = nullptr);
bool writeRetargetProfile(const std::filesystem::path& path, const RetargetProfile& profile, std::string* error = nullptr);

// A clip of the source skeleton as a clip of the target skeleton (same length and rate): rotations of the
// mapped bones, the hips' translation. False (and why) when the profile does not fit the skeletons.
bool retargetClip(const AnimationClip& clip, const Skeleton& source, const Skeleton& target, const RetargetProfile& profile, AnimationClip& out,
                  std::string* error = nullptr);

}  // namespace me::anim
