#pragma once
// Blend trees (.blendtree, JSON under Assets/): several clips mixed by one or two parameters, like
// Unity's blend trees. 1D: clips at thresholds of one parameter (idle 0, walk 1.4, run 4 by
// "Speed"); 2D: clips at points of two parameters (strafing: X = right, Y = forward), weights by
// gradient band interpolation (Unity's "freeform cartesian").
//
// Clips of a tree play in step: they share one normalized time, so a walk and a run put their
// feet down together while they blend. Parameters come from the entity's AnimationParameters.
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/animation/AnimMath.h"

namespace me::anim {

enum class BlendTreeType : uint8_t { Simple1D, Freeform2D };

struct BlendMotion {
    uint64_t model = 0;      // AssetId of the model file holding the clip
    std::string clip;        // the clip's name in it
    float threshold = 0.0f;  // 1D
    float x = 0.0f, y = 0.0f;  // 2D
    float speed = 1.0f;      // playback speed of this clip
};

struct BlendTree {
    BlendTreeType type = BlendTreeType::Simple1D;
    std::string parameterX = "Speed";  // 1D: the parameter; 2D: horizontal axis
    std::string parameterY = "Direction";  // 2D: vertical axis
    std::vector<BlendMotion> motions;

    nlohmann::json toJson() const;
    static bool fromJson(const nlohmann::json& j, BlendTree& out, std::string* error = nullptr);
};

bool readBlendTree(const std::filesystem::path& path, BlendTree& out, std::string* error = nullptr);
bool writeBlendTree(const std::filesystem::path& path, const BlendTree& tree, std::string* error = nullptr);

// Weight of every motion for parameter values (x, y); they add up to 1 (all zero if there are
// no motions).
void blendWeights(const BlendTree& tree, float x, float y, std::vector<float>& weights);

}  // namespace me::anim
