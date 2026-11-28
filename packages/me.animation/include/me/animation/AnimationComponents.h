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
    char clip[64] = {};       // clip name ("Run"); empty = the bind pose (a .clip asset: its clip)
    uint64_t clips = 0;       // AssetId of the model file whose clips are used (0 = the Model's own),
                              // of a .clip (its one clip plays), or of a .blendtree, which then plays (clip is ignored)
    float speed = 1.0f;       // 1 = normal, negative plays backwards
    float fade = 0.2f;        // seconds of cross-fade from the previous clip
    uint32_t flags = 0;       // AnimationPlayerFlags
    uint32_t sequence = 0;    // bumped by Animation.Play to restart the same clip
    // When the clip started, written by the server's animation system (game code leaves them alone):
    // the clip's time is startTime + (tick - startTick) / tickRate * speed (paused: startTime). Clients
    // count from it on their interpolation time, so animated fields match the rest of the world and a
    // player who joins late sees the right phase. 0 = not started by a server (local entities: from dt).
    uint32_t startTick = 0;
    float startTime = 0.0f;
    // kAnimationExplicitStart: the tick the clip stops at (an action's end, moved when it is interrupted; 0 = at the
    // clip's end). On an entity whose Animator plays, such a clip is laid over the machine's pose until then and
    // fades out (`fade`), so actions animate characters whose movement an animator controller plays.
    uint32_t endTick = 0;
};

enum AnimationPlayerFlags : uint32_t {
    kAnimationOnce = 1u << 0,          // play once and hold the last frame (default: loop)
    kAnimationPaused = 1u << 1,        // keep the current frame
    kAnimationLoopFromClip = 1u << 2,  // loop as the clip says (a .clip's Loop setting), not by kAnimationOnce
    // startTick / startTime were set by whoever started the clip (package me.actions: the clip of an action starts
    // when the action started, possibly before this tick): the server's animation system keeps them
    kAnimationExplicitStart = 1u << 3,
    // bits 8..15: with kAnimationExplicitStart over an Animator, the bones the clip takes: 0 = all of them, else
    // 1 + the index of a preset of kAnimationMaskPresets (e.g. an action's guard on the upper body while the legs walk)
    kAnimationMaskShift = 8,
    kAnimationMaskBits = 0xFFu << kAnimationMaskShift,
};

// The humanoid parts a mask can name (animator layers and action clips): bones found by name (Retarget.h).
inline constexpr const char* kAnimationMaskPresets[] = {"upperBody", "lowerBody", "head", "arms", "leftArm", "rightArm", "legs"};
inline constexpr uint32_t kAnimationMaskPresetCount = sizeof(kAnimationMaskPresets) / sizeof(kAnimationMaskPresets[0]);
// 1 + the preset's index for kAnimationMaskBits; 0 for "" or an unknown name (the whole skeleton).
inline uint32_t animationMaskIndex(const char* preset) {
    if (!preset || !*preset) return 0;
    for (uint32_t i = 0; i < kAnimationMaskPresetCount; ++i) {
        const char* a = kAnimationMaskPresets[i];
        const char* b = preset;
        while (*a && *a == *b) ++a, ++b;
        if (*a == 0 && *b == 0) return i + 1;
    }
    return 0;
}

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
    uint32_t startTick = 0;   // the server tick the state was entered at (clients start it on that tick)
};
// The layers 1..3 of an Animator's controller (layer 0 is the Animator's own state): what the server's
// machines entered, like Animator.state / sequence / startTick, and the weights the game set
// (Animation.SetLayerWeight; < 0: the controller's). The server adds it to animators whose controller
// has layers.
struct AnimatorLayers {
    static constexpr int kLayers = 3;
    uint32_t state1 = 0, state2 = 0, state3 = 0;
    uint32_t sequence1 = 0, sequence2 = 0, sequence3 = 0;
    uint32_t startTick1 = 0, startTick2 = 0, startTick3 = 0;
    float weight1 = -1.0f, weight2 = -1.0f, weight3 = -1.0f;
    // layer 1..3
    uint32_t& state(int layer) { return (&state1)[layer - 1]; }
    uint32_t& sequence(int layer) { return (&sequence1)[layer - 1]; }
    uint32_t& startTick(int layer) { return (&startTick1)[layer - 1]; }
    float& weight(int layer) { return (&weight1)[layer - 1]; }
    uint32_t state(int layer) const { return (&state1)[layer - 1]; }
    uint32_t sequence(int layer) const { return (&sequence1)[layer - 1]; }
    uint32_t startTick(int layer) const { return (&startTick1)[layer - 1]; }
    float weight(int layer) const { return (&weight1)[layer - 1]; }
};

// Marks a part of an entity tree (Attachment) that clips address: a door's leaf, a lamp's bulb. The
// id is random, given once by the editor, kept in scenes and prefabs; a duplicated entity gets a new
// one (kFieldUniqueOnCopy), the parts of every instance of a prefab keep theirs, so one clip plays
// on all of them. Only targets of clip tracks have it. C#: MultiEngine.AnimationTarget.
struct AnimationTarget {
    uint64_t id = 0;
};

// An event of an animator state ("Hit" at 40% of "Attack") or of a clip ("Opened" at 1.4 s), emitted
// into the world's EventBus: gameplay events on the server, cosmetic ones on every client.
// C#: MultiEngine.AnimationEvent.
struct AnimationEvent {
    uint32_t entity = 0;
    uint32_t nameHash = 0;
    char name[64] = {};
    char state[64] = {};  // the animator state (empty for a clip played by AnimationPlayer)
    float value = 0.0f;   // the clip event's number
    char text[64] = {};   // the clip event's text
    char clip[64] = {};   // the clip it belongs to (empty for events of animator states)
};

inline constexpr const char* kAnimatorName = "MultiEngine.Animator";
inline constexpr const char* kAnimationEventName = "MultiEngine.AnimationEvent";
inline constexpr const char* kAnimationPlayerName = "MultiEngine.AnimationPlayer";
inline constexpr const char* kAnimationParametersName = "MultiEngine.AnimationParameters";
inline constexpr const char* kAnimatorLayersName = "MultiEngine.AnimatorLayers";
inline constexpr const char* kAnimationTargetName = "MultiEngine.AnimationTarget";

void registerAnimationComponents(ComponentRegistry& registry);

}  // namespace me
