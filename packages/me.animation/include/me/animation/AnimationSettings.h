#pragma once
// Project Settings > Animation (ProjectSettings/Animation.json): pose update LOD on clients and the server's hit
// capsules (docs/design/animation-stage3.md, animation-stage4.md).
#include <nlohmann/json_fwd.hpp>

namespace me::anim {

struct AnimationSettings {
    static constexpr const char* kSection = "Animation";
    // Pose update LOD: a skinned model farther than distances[i] from the nearest camera gets new bones every
    // 2^(i+1)-th frame (its clips' time still runs every frame; transitions and the frame it comes back pose at
    // once). 0 switches a step off.
    bool poseLod = true;
    float lodDistances[3] = {25.0f, 50.0f, 100.0f};
    // A model outside every camera's view (and farther than offscreenMargin meters from its edges: shadows and quick
    // turns) gets new bones this many times less often still; the frame it comes into view poses it at once. 1: off.
    int offscreenInterval = 4;
    float offscreenMargin = 4.0f;
    // Hit capsules: bones whose box is thinner than this (meters) get no capsule.
    float hitCapsuleMinRadius = 0.015f;

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
    // How many frames apart a model this far from the nearest camera is posed (1, 2, 4 or 8).
    unsigned poseInterval(float distance) const {
        if (!poseLod) return 1;
        unsigned interval = 1;
        for (float d : lodDistances)
            if (d > 0.0f && distance > d) interval *= 2;
        return interval;
    }
};

}  // namespace me::anim
