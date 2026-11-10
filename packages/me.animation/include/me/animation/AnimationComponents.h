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
    uint64_t clips = 0;       // AssetId of the model file whose clips are used (0 = the Model's own),
                              // or of a .blendtree, which then plays (clip is ignored)
    float speed = 1.0f;       // 1 = normal, negative plays backwards
    float fade = 0.2f;        // seconds of cross-fade from the previous clip
    uint32_t flags = 0;       // AnimationPlayerFlags
    uint32_t sequence = 0;    // bumped by Animation.Play to restart the same clip
};

enum AnimationPlayerFlags : uint32_t {
    kAnimationOnce = 1u << 0,    // play once and hold the last frame (default: loop)
    kAnimationPaused = 1u << 1,  // keep the current frame
};

// Named float values blend trees read ("Speed", "X", "Y"): set on the server with
// Animation.SetFloat (replicated, unreliable: they change often) or on a client for local
// entities. Eight slots; a slot is a name (nameHash of the parameter) and its value.
struct AnimationParameters {
    uint32_t name0 = 0, name1 = 0, name2 = 0, name3 = 0, name4 = 0, name5 = 0, name6 = 0, name7 = 0;
    float value0 = 0, value1 = 0, value2 = 0, value3 = 0, value4 = 0, value5 = 0, value6 = 0, value7 = 0;

    static constexpr int kSlots = 8;
    const uint32_t* names() const { return &name0; }
    const float* values() const { return &value0; }
    // The value of a parameter (by nameHash), or `fallback` when it was never set.
    float get(uint32_t hash, float fallback = 0.0f) const {
        for (int i = 0; i < kSlots; ++i)
            if (names()[i] == hash) return values()[i];
        return fallback;
    }
};

// Plays an animator controller (.animator): a state machine of clips and blend trees driven by
// AnimationParameters. The server runs the machine and writes the state it enters; clients
// cross-fade to that state and pose the model. Takes precedence over AnimationPlayer.
struct Animator {
    uint64_t controller = 0;  // AssetId of the .animator
    uint32_t state = 0;       // nameHash of the state the server entered last (0 = not started)
    uint32_t sequence = 0;    // bumped on every state entry (re-entering the same state counts)
    float speed = 1.0f;       // playback speed of the whole machine
};

// An event of an animator state ("Hit" at 40% of "Attack"), emitted into the world's EventBus:
// gameplay events on the server, cosmetic ones on every client. C#: MultiEngine.AnimationEvent.
struct AnimationEvent {
    uint32_t entity = 0;
    uint32_t nameHash = 0;
    char name[64] = {};
    char state[64] = {};
};

inline constexpr const char* kAnimatorName = "MultiEngine.Animator";
inline constexpr const char* kAnimationEventName = "MultiEngine.AnimationEvent";
inline constexpr const char* kAnimationPlayerName = "MultiEngine.AnimationPlayer";
inline constexpr const char* kAnimationParametersName = "MultiEngine.AnimationParameters";

void registerAnimationComponents(ComponentRegistry& registry);

}  // namespace me
