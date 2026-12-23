#pragma once
// Components of package me.animation. C# mirrors them (MultiEngine.AnimationPlayer) with the same
// name and memory layout.
#include <cstdint>

#include "me/core/Math.h"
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
    // blend to a new clip by cross-fading the two (both evaluated) instead of the default inertialized transition (the
    // difference from the pose on screen decays to zero over `fade` seconds; only the new clip is evaluated)
    kAnimationCrossFade = 1u << 4,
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

// Run-time inverse kinematics of a skinned Model, solved by each client on the pose it shows (the server never poses
// bones: hits and other gameplay do not see it). Four goals, solved in order after the animator's layers, an action's
// clip and an action's aim (AnimationAim). A goal bends the bones above its end bone so that the bone reaches the
// target (TwoBone, Chain, Ccd) or its axis points at it (Aim); its weight blends the solved pose in, reached over
// `fade`. Targets and poles are world positions: set them on the client every frame they move
// (C#: Animation.SetIkGoal, Animation.ClearIkGoal). Not replicated: each world has its own (a prefab may carry it).
enum AnimationIkSolver : uint32_t {
    kAnimationIkOff = 0,
    kAnimationIkTwoBone = 1,  // the end bone, its parent and grandparent (a hand: forearm and upper arm), bending towards the pole
    kAnimationIkChain = 2,    // FABRIK over `chain` bones above the end bone (default 3)
    kAnimationIkCcd = 3,      // CCD over `chain` bones above the end bone (default 3)
    kAnimationIkAim = 4,      // the end bone's `axis` points at the target, the turn spread over `chain` bones ending with it (default 1)
};
enum AnimationIkFlags : uint32_t {
    kAnimationIkPole = 1u << 0,  // TwoBone: `pole` is set (else the middle joint keeps bending the way the clip bends it)
};
struct AnimationIkGoal {
    uint32_t bone = 0;    // nameHash of the end bone (0: off)
    uint32_t solver = 0;  // AnimationIkSolver
    uint32_t chain = 0;   // how many bones turn (0: the solver's default)
    uint32_t flags = 0;   // AnimationIkFlags
    float weight = 0.0f;  // 0..1: how much of the solved pose
    Vec3 target;          // world position
    Vec3 pole;            // world position the middle joint (elbow, knee) bends towards (kAnimationIkPole)
    Vec3 axis;            // Aim: the end bone's own axis that points at the target (zero: +Y, along the bone)
};
struct AnimationIk {
    static constexpr int kGoals = 4;
    AnimationIkGoal goal0, goal1, goal2, goal3;
    float fade = 0.15f;  // seconds a goal's weight takes from 0 to 1 (0: at once)
    AnimationIkGoal& goal(int i) { return (&goal0)[i]; }
    const AnimationIkGoal& goal(int i) const { return (&goal0)[i]; }
};
static_assert(sizeof(AnimationIkGoal) == 56 && sizeof(AnimationIk) == 4 * 56 + 4, "C# MultiEngine.AnimationIk has this layout (14 words a goal)");

// The aim of a running action (package me.actions writes it on every client, for each entity it shows running an
// action with "aim"): the bones of a chain (e.g. the spine) turn, in the model's space and each about its own joint,
// by the part `weight<i>` of the rotation yaw (around +Y) after pitch (around +X; positive: up). The action's swept
// volumes turn the same way on the server (me.actions: ActionDef::sweep with the run's aim), so what a client shows
// hitting is what hits. Applied before AnimationIk. Not replicated.
struct AnimationAim {
    static constexpr int kBones = 4;
    uint32_t bone0 = 0, bone1 = 0, bone2 = 0, bone3 = 0;  // nameHash, parents before children (0: unused)
    float weight0 = 0, weight1 = 0, weight2 = 0, weight3 = 0;
    float pitch = 0.0f, yaw = 0.0f;  // radians, already scaled by the action's blend in / out
    const uint32_t* bones() const { return &bone0; }
    const float* weights() const { return &weight0; }
};
// The rotation bone `i` of an aim turns by (the same on the server's volumes and the client's pose).
inline Quat aimBoneRotation(float pitch, float yaw, float weight) { return slerp(Quat{}, quatFromYawPitchRoll(yaw, pitch), weight); }

// Automatic foot placement (me/animation/FootPlacement.h): each client casts a ray down under each foot of the skinned
// Model and bends the legs so the feet stand on what it hits (stairs, slopes, rocks), lowering the hips for the lower
// foot and turning the feet to the slope. Solved on the pose a client shows, after the animator, an action's clip and
// aim and before AnimationIk; the server never poses bones, so gameplay does not see it. Needs two-bone legs (the
// humanoid profile's feet, or the bones named here) and package me.physics. C#: MultiEngine.FootPlacement.
enum FootPlacementFlags : uint32_t {
    kFootPlacementAlign = 1u << 0,  // turn the feet to the ground's slope
};
struct FootPlacement {
    float weight = 1.0f;     // 0..1: how much of the placed pose (0: off; changes are reached at `speed`)
    uint32_t leftFoot = 0;   // nameHash of the left ankle bone (0: the humanoid profile's LeftFoot)
    uint32_t rightFoot = 0;  // (0: the profile's RightFoot)
    float stepUp = 0.45f;    // meters above the character's ground a ray starts: the highest a foot goes up
    float stepDown = 0.45f;  // meters below it a ray reaches: the deepest a foot (and the hips) go down
    float speed = 14.0f;     // how quickly feet follow the ground (1 / seconds)
    float maxSlope = 40.0f;  // degrees a foot tilts at most
    uint32_t layers = 0xFFFFFFFFu;  // physics layers that count as ground
    uint32_t flags = kFootPlacementAlign;
};
static_assert(sizeof(FootPlacement) == 36, "C# MultiEngine.FootPlacement has this layout");

// A ragdoll of the entity's skinned Model (me/animation/Ragdoll.h, docs/design/ragdolls.md). Switched on, the server makes
// a body per bone that matters from the skeleton, joined with the limits of the model's rig, in the pose the entity has
// at that moment and moving as it moved; every client puts the model's bones where the bodies are. `strength` > 0: motors
// in the joints hold the pose the animation goes on playing (a hit character that staggers and stands), `balance` > 0: so
// does the root body, which then does not fall. Both may change at any time. Switched off, the bodies go and the model
// blends back to its animation over `fade`. Every value is a default to change; the bodies are ordinary entities
// (RagdollPart), so their Collider, RigidBody and Joint can be changed too. Needs package me.physics.
// C#: MultiEngine.Ragdoll.
enum RagdollFlags : uint32_t {
    kRagdollFollow = 1u << 0,    // the entity's position follows its fallen body (only while balance is 0)
    kRagdollAllBones = 1u << 1,  // a humanoid too: a body for every bone that is large enough, not only for the named ones
    // Thrown off balance (pushed harder than its feet can hold), it takes steps to catch itself instead of being held in
    // place, or falls when that is too late: StepBalance.h. For a humanoid that balances; the entity goes where it steps.
    kRagdollStep = 1u << 2,
};
enum class RagdollState : uint32_t {
    Held = 0,      // as strength and balance say
    Stepping = 1,  // catching itself; the entity's position is the ragdoll's until it stands
    Fallen = 2,    // it could not: balance counts as 0 and strength is weakened (fallStrength) until this is set back to 0
};
struct Ragdoll {
    uint32_t active = 0;       // 1: a ragdoll now
    float strength = 0.0f;     // of the joints' motors: 0 limp, 1 a person's strength; more is stiffer
    float balance = 0.0f;      // of what holds the root body where the animation has it: 0 nothing; below about 0.3 it sinks
    float mass = 75.0f;        // kg, all bodies together (shared out by their volume)
    float torque = 0.0f;       // N·m of a joint's motor at strength 1; 0: from the mass and the model's size
    float force = 0.0f;        // N that hold the root body at balance 1; 0: four times the weight
    float frequency = 8.0f;    // Hz: how stiffly motors go to the pose
    float damping = 1.0f;      // of that: 1 no overshoot, less keeps swinging
    float friction = 1.0f;     // N·m that resist a limp joint's turning
    float swing = 0.7853982f;  // joints of bones without a limit in the rig: how far they swing (rad)
    float twist = 0.5235988f;  // ... and twist, each way (rad)
    float minSize = 0.05f;     // bones smaller than this part of the model get no body (humanoids: with kRagdollAllBones)
    float fade = 0.3f;         // s back to the animation when switched off
    uint32_t layer = 0;        // collision layer of the bodies
    uint32_t flags = kRagdollFollow;
    // What keeps strong motors from shaking: the bodies are at least this many times as hard to turn as across their
    // length (a thin limb spins about its own line with almost no resistance), and the physics solver works on the joints
    // this many times per step (0: as on others).
    float inertia = 2.0f;
    uint32_t iterations = 20;
    // kRagdollStep
    float stepLength = 0.0f;   // m from under the hips a foot reaches; 0: 0.65 of a leg
    float stepTime = 0.3f;     // s of one step: quicker steps catch harder pushes
    float stepHeight = 0.0f;   // m a foot rises; 0: a tenth of a leg
    float fallStrength = 0.25f;  // times strength once it has fallen
    uint32_t state = 0;        // RagdollState, written by the server
};
static_assert(sizeof(Ragdoll) == 88, "C# MultiEngine.Ragdoll has this layout");

// A single limb of a skinned character as a ragdoll while the rest of it stays animated (a hit arm that hangs, a tail): the
// bodies of the bone and of everything below it, hanging on the animated body. One per limb: on the character itself, or on
// an entity of its own that names the character (Animation.StartRagdollLimb makes those). While the whole character is a
// ragdoll it gives the limb a strength of its own (a broken arm). The settings are those of the character's Ragdoll, if it has one.
// C#: MultiEngine.RagdollLimb.
struct RagdollLimb {
    EntityId owner = kInvalidEntity;  // the character; kInvalidEntity: this entity
    uint32_t bone = 0;                // nameHash of the bone the limb begins with
    float strength = 0.0f;            // like Ragdoll::strength
};
static_assert(sizeof(RagdollLimb) == 12, "C# MultiEngine.RagdollLimb has this layout");

// A body of an entity's ragdoll, made and removed by the server with it. `bone` 0: a helper (a joint without a body).
struct RagdollPart {
    EntityId owner = kInvalidEntity;  // the entity with the Ragdoll
    uint32_t bone = 0;                // nameHash of the bone it moves
    uint32_t axis = 0;                // the bone's axis the body's +Y runs along: 0 x, 1 y, 2 z
    uint32_t limb = 0;                // 1: of a limb on an animated body: it turns the bone, the skeleton says where it is
};

inline constexpr const char* kAnimatorName = "MultiEngine.Animator";
inline constexpr const char* kAnimationEventName = "MultiEngine.AnimationEvent";
inline constexpr const char* kAnimationPlayerName = "MultiEngine.AnimationPlayer";
inline constexpr const char* kAnimationParametersName = "MultiEngine.AnimationParameters";
inline constexpr const char* kAnimatorLayersName = "MultiEngine.AnimatorLayers";
inline constexpr const char* kAnimationTargetName = "MultiEngine.AnimationTarget";
inline constexpr const char* kAnimationIkName = "MultiEngine.AnimationIk";
inline constexpr const char* kAnimationAimName = "MultiEngine.AnimationAim";
inline constexpr const char* kFootPlacementName = "MultiEngine.FootPlacement";
inline constexpr const char* kRagdollName = "MultiEngine.Ragdoll";
inline constexpr const char* kRagdollLimbName = "MultiEngine.RagdollLimb";
inline constexpr const char* kRagdollPartName = "MultiEngine.RagdollPart";

void registerAnimationComponents(ComponentRegistry& registry);

}  // namespace me
