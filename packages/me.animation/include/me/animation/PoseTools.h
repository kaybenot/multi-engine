#pragma once
// Poses for posing tools (the Animation window, the editor's C# API): mirroring left <-> right and pose
// libraries (.poselib: named poses of a skeleton, inserted into clips as keys with a weight).
#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/animation/Retarget.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

// For every bone its mirror partner (LeftArm <-> RightArm; a bone in the middle is its own): from a
// humanoid description when given, else by names ("_l" / "Left" / ".L" against the other side).
std::vector<int> mirrorMap(const Skeleton& skeleton, const Humanoid* humanoid = nullptr);

// A pose mirrored across the model's YZ plane (left becomes right): each bone takes its partner's turn
// relative to the rest pose, mirrored, so rigs whose two sides have differently oriented bones mirror
// correctly as long as their rest pose is symmetric. The roots' movement is mirrored too.
void mirrorPose(const Skeleton& skeleton, const std::vector<int>& map, const std::vector<BoneTransform>& local, std::vector<BoneTransform>& out);

struct LibraryPose {
    std::string name;
    std::vector<std::pair<std::string, BoneTransform>> bones;  // by bone name (local transforms)
};
struct PoseLibrary {
    uint64_t skeleton = 0;  // the model it was made with (the editor's default for previews)
    std::vector<LibraryPose> poses;
    nlohmann::json toJson() const;
    static bool fromJson(const nlohmann::json& j, PoseLibrary& out, std::string* error = nullptr);
};
bool readPoseLibrary(const std::filesystem::path& path, PoseLibrary& out, std::string* error = nullptr);
bool writePoseLibrary(const std::filesystem::path& path, const PoseLibrary& library, std::string* error = nullptr);

// A pose of a skeleton as a library pose (every bone, or the listed ones).
LibraryPose capturePose(const std::string& name, const Skeleton& skeleton, const std::vector<BoneTransform>& local, const std::vector<int>& bones = {});
// A library pose over a pose: each bone it has moves `weight` of the way to it (rotations slerp, the rest lerp).
void blendPose(const Skeleton& skeleton, const LibraryPose& pose, float weight, std::vector<BoneTransform>& local);

}  // namespace me::anim
