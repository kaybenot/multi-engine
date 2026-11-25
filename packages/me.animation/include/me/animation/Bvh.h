#pragma once
// BVH motion capture files (the CMU library and others): the hierarchy becomes a skeleton, the motion a
// clip. Rotation channels are applied in the order the file lists them (ZXY, XYZ, ...), positions are
// scaled into meters, the clip is resampled at 30 (or 60) frames per second. The rest pose is the file's
// offsets with no rotation, or a frame of the motion (often a T-pose at frame 0).
#include <filesystem>
#include <string>
#include <string_view>

#include "me/animation/AnimationClip.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

struct BvhSettings {
    float scale = 0.01f;      // file units -> meters (centimeters by default)
    int restFrame = -1;       // -1: the offsets (no rotation); n: frame n of the motion is the rest pose
    float sampleRate = 30.0f; // of the clip (30 or 60)
    bool endSites = true;     // "End Site" as leaf bones (bone directions for retargeting)
};

struct BvhResult {
    Skeleton skeleton;
    AnimationClip clip;
    uint32_t fileFrames = 0;
    float fileFrameTime = 0.0f;
};

bool parseBvh(std::string_view text, const BvhSettings& settings, BvhResult& out, std::string* error = nullptr);
bool readBvh(const std::filesystem::path& path, const BvhSettings& settings, BvhResult& out, std::string* error = nullptr);

}  // namespace me::anim
