#pragma once
// Components of package me.animation. C# mirrors them (MultiEngine.AnimationPlayer) with the same
// name and memory layout.
#include <cstdint>

#include "me/world/ComponentRegistry.h"

namespace me {

// Plays a clip on the entity's skinned Model, cross-fading when the clip changes. Set it on the
// server (or with Animation.Play in C#): it replicates like any component, and every client
// poses the model on its own - poses never travel over the network.
struct AnimationPlayer {
    char clip[64] = {};       // clip name ("Run"); empty = the bind pose
    uint64_t clips = 0;       // AssetId of the model file whose clips are used; 0 = the Model's own
    float speed = 1.0f;       // 1 = normal, negative plays backwards
    float fade = 0.2f;        // seconds of cross-fade from the previous clip
    uint32_t flags = 0;       // AnimationPlayerFlags
    uint32_t sequence = 0;    // bumped by Animation.Play to restart the same clip
};

enum AnimationPlayerFlags : uint32_t {
    kAnimationOnce = 1u << 0,    // play once and hold the last frame (default: loop)
    kAnimationPaused = 1u << 1,  // keep the current frame
};

inline constexpr const char* kAnimationPlayerName = "MultiEngine.AnimationPlayer";

void registerAnimationComponents(ComponentRegistry& registry);

}  // namespace me
