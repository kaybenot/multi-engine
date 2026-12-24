#pragma once
// The systems that play animations: AnimationSystem in every client world (poses skinned models,
// drives the fields of clips with property tracks, emits cosmetic events) and AnimationServerSystem
// in every server world (animator state machines, when clips start, the fields the server computes,
// gameplay events). Both play the AnimationPlayer and Animator components.
//
// A clip's time comes from the tick it started on (AnimationPlayer::startTick, written by the server):
// clients count it on their interpolation time (ClientHost::renderTick), so what a clip moves matches
// the interpolated world and a late player sees the right phase. Entities no server knows (a
// client's local entities, worlds without a host) count it from dt.
//
// Every frame, for each entity with a Model whose mesh has a skeleton: the local pose of what plays
// (cross-fading from the previous motion), model-space bone matrices, the GPU skinning palette (bone x
// inverse bind) and the posed bounds (from per-bone boxes). The renderer reads the palette through
// me::skinPoseSource(); game code reads bones through boneMatrix() (C#: Animation.TryGetBone).
//
// Poses are data the system owns (not components): they are rebuilt every frame, never replicated
// and do not survive a hot reload of the world - like GPU buffers.
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "me/animation/AnimationClip.h"
#include "me/animation/AnimationComponents.h"
#include "me/animation/AnimationSettings.h"
#include "me/animation/BlendTree.h"
#include "me/animation/FootPlacement.h"
#include "me/animation/HitCapsules.h"
#include "me/animation/Inertialization.h"
#include "me/animation/PlayHistory.h"
#include "me/animation/PoseLod.h"
#include "me/animation/PropertyAnimation.h"
#include "me/animation/Ragdoll.h"
#include "me/animation/RuntimeIk.h"
#include "me/animation/StateMachine.h"
#include "me/animation/Skeleton.h"
#include "me/animation/WheelBones.h"
#include "me/netcode/NetTime.h"
#include "me/rendering/SkinnedPose.h"
#include "me/replication/HostSystem.h"
#include "me/world/Builtins.h"

namespace me {
class ClientHost;
class MapInstance;
}  // namespace me

namespace me::anim {

// Skeletons and clips of imported models and compiled .clip files (Library/Imported/<id>.skel /
// .anim of the active project), blend trees and animator controllers (Assets/), loaded on first use
// and shared by every world of the process (thread-safe: server instances tick side by side).
// They are assets of the AssetManager (me/assets/AssetManager.h): poll() looks for changed files (a
// re-import, a .clip saved in the editor) and reads them again in the background; generation() then
// grows, so systems know to look their assets up again.
class AnimationAssets {
public:
    static AnimationAssets& instance();
    std::shared_ptr<const Skeleton> skeleton(uint64_t asset);
    std::shared_ptr<const AnimationClipSet> clips(uint64_t asset, ClipLoad load = ClipLoad::All);
    std::shared_ptr<const AnimationClipSet> clips(uint64_t asset, bool metadataOnly) {
        return clips(asset, metadataOnly ? ClipLoad::Metadata : ClipLoad::All);
    }
    // A .blendtree under Assets/ (null when missing or broken).
    std::shared_ptr<const BlendTree> blendTree(uint64_t asset);
    // An .animator under Assets/ (null when missing or broken).
    std::shared_ptr<const AnimatorController> controller(uint64_t asset);
    // Whether an asset is a .clip file (its clip plays without a name).
    bool isClipFile(uint64_t asset);
    void poll();
    uint64_t generation() const;
    // Forgets everything (read again at the next use).
    void clear();
    // The loaders of the package's files: the package registers them when it starts, the accessors above
    // when nobody did (tests, tools).
    static void registerLoaders();
    static void unregisterLoaders();
};

// Explicit poses of entities in worlds no system poses (the editor's edit world while the Animation
// window previews a clip, preview worlds): the renderer gets them through the package's pose source.
// Main thread only.
class PoseOverrides {
public:
    static PoseOverrides& instance();
    // Sets the local pose of an entity's skeleton (palette and bounds computed here).
    void set(const World& world, EntityId entity, std::shared_ptr<const Skeleton> skeleton, const std::vector<BoneTransform>& local);
    void remove(const World& world, EntityId entity);
    void clear(const World& world);
    bool pose(const World& world, EntityId entity, SkinPose& out) const;
    // A bone of an overridden pose in model space (false: none).
    bool boneMatrix(const World& world, EntityId entity, int bone, Mat34& out) const;

private:
    struct Pose {
        std::shared_ptr<const Skeleton> skeleton;
        std::vector<Mat34> model;
        std::vector<float> palette;
        Vec3 boundsMin, boundsMax;
    };
    std::unordered_map<const World*, std::unordered_map<EntityId, Pose>> poses_;
};

// Seconds of one cycle of an animator state at speed 1: its clip's length, or its blend tree's
// clips weighted by the parameters (clip metadata only: works on the server).
float animatorStateLength(const AnimatorController& controller, int state, const me::AnimationParameters* params);

// Registers AnimationEvent on a world's event bus (the same layout as the C# struct).
int32_t registerAnimationEvent(World& world);
void emitAnimationEvent(World& world, int32_t type, EntityId entity, const AnimatorController& controller, int state, int event);
void emitClipEvent(World& world, int32_t type, EntityId entity, const AnimationClip& clip, const ClipEvent& event, const char* state = nullptr);

// What plays on an entity: one clip, or a blend tree (its clips in step). Shared by both systems.
struct ClipRef {
    std::shared_ptr<const AnimationClipSet> set;
    const AnimationClip* clip = nullptr;
    std::vector<int> map;  // track -> bone (empty without a skeleton)
};
struct Motion {
    ClipRef single;
    std::shared_ptr<const BlendTree> tree;
    uint64_t asset = 0;          // the .blendtree, or the clip's file
    std::vector<ClipRef> parts;  // per tree motion
    std::vector<float> weights;
    double time = 0.0;  // single clip: seconds, counting up past the end when looping; tree: cycles (phase)
    float speed = 1.0f;  // what it advances with while it fades out
    bool loop = true;
    bool properties = false;  // any of its clips has property tracks
    bool events = false;      // any of its clips has events
    double eventsAt = 0.0;    // `time` events were emitted up to
    bool eventsStarted = false;
    // An additive layer's motion that is no additive clip: its pose at time 0, inverted (rotation conjugated, scale
    // 1 / scale; translation as it is) so the change is two multiplications a bone.
    std::vector<BoneTransform> reference;
    bool valid() const { return single.clip || tree; }
};

// What hit tests need of a skinned model, per model (shared by its entities): its skeleton, the capsules on its bones
// (HitCapsules.h) and its bind pose in model space.
struct BoneShape {
    uint64_t mesh = 0;
    uint64_t generation = 0;
    std::shared_ptr<const Skeleton> skeleton;
    std::vector<BoneCapsule> capsules;
    std::vector<Mat34> rest;
};

// The client's system (one per ClientHost, added by the package).
class AnimationSystem final : public HostSystem {
public:
    explicit AnimationSystem(World& world, ClientHost* client = nullptr);
    ~AnimationSystem() override;

    void update(World& world, float dt) override;

    // The system posing a world (nullptr: none, e.g. the editor's edit-mode world).
    static AnimationSystem* forWorld(const World& world);

    // Project Settings > Animation (pose update LOD); the package passes them when it adds the system.
    void setSettings(const AnimationSettings& settings) { settings_ = settings; }
    const AnimationSettings& settings() const { return settings_; }

    bool pose(EntityId entity, SkinPose& out) const;
    const Skeleton* skeleton(EntityId entity) const;
    // The hit capsules of an entity's bones as this client shows them (world space; HitCapsules.h). False: not posed.
    bool hitCapsules(EntityId entity, std::vector<PlacedCapsule>& out);
    // How many models got new bones in the last update (the rest kept theirs: pose update LOD).
    size_t posedLastFrame() const { return posedLast_; }
    // The renderer draws this world through these views (SkinPoseSource::viewed): their shapes, and the editor's free
    // camera, for pose update LOD in the next frames.
    void viewed(const SkinPoseView* views, size_t count);
    // A bone in the model's space (before the entity's Transform), false when the entity is not
    // posed or has no such bone.
    bool boneMatrix(EntityId entity, std::string_view bone, Mat34& out) const;
    // The animator machine of an entity's layer as this client runs it (null: no Animator / no such layer).
    const MachineState* machine(EntityId entity, int layer = 0) const;
    size_t posedCount() const;
    // What plays on an entity now (the editor's read-only view in play mode): clip / tree, its time, the
    // fade's weight (1 = no fade). False: nothing.
    struct Playing {
        std::string current, previous;  // names ("Run", "Locomotion (tree)")
        float time = 0.0f, length = 0.0f, weight = 1.0f;
        std::vector<std::pair<std::string, float>> parts;  // blend tree clips and their weights
    };
    bool playing(EntityId entity, Playing& out) const;

private:
    struct DenseRef {
        int64_t index = -1;
        size_t absentSize = SIZE_MAX;
        uint32_t absentFrames = 0;
    };
    struct Instance {
        EntityId entity = kInvalidEntity;
        uint64_t seen = 0;
        uint64_t generation = 0;  // AnimationAssets::generation() its assets were looked up with
        DenseRef modelRef, animatorRef, paramsRef;
        // the model
        uint64_t mesh = 0;
        std::shared_ptr<const Skeleton> skeleton;
        // AnimationPlayer: what it was told to play
        char clipName[64] = {};
        uint64_t clipsAsset = 0;
        uint32_t sequence = 0;
        bool started = false;
        Motion current, previous;
        float fadeElapsed = 0.0f, fadeDuration = 0.0f;
        bool deferred = false;  // told to play something new that starts at a later tick: the old one goes on
        // poses
        std::vector<BoneTransform> local, blendFrom, scratch;
        std::vector<Mat34> model;
        std::vector<float> palette;  // 12 floats per bone
        Vec3 boundsMin, boundsMax;
        bool posed = false;
        bool warned = false;
        // What the pose pass of this frame does for it (update(): the poses of all entities are made side by side).
        // Player: samples `current` and `previous` (blended by poseWeight); Animator: samples what its layers play.
        enum class Pose : uint8_t { None, Player, Animator };
        Pose pose = Pose::None;
        float poseWeight = 1.0f;
        // Inertialized transitions (Inertialization.h): the pose shown in the last two frames (before IK), how long
        // ago, and a transition waiting for this frame's pose (inertialDuration seconds). While one runs, a player's
        // `previous` still fades its fields and events but is not sampled for bones.
        Inertializer inertial;
        std::vector<BoneTransform> shown, shownBefore;
        uint64_t shownFrame = 0;   // the frame `shown` is from (older than the last frame: no pose to start from)
        float shownDt = 0.0f;      // between shownBefore and shown
        float poseDt = 0.0f;       // this frame's time step of the pose (0 while paused)
        bool inertialStart = false;
        bool inertialFade = false;  // a player's fade is inertialized: `previous` is not sampled for bones
        float inertialDuration = 0.0f;
        uint32_t seenTransitions[AnimatorController::kMaxLayers] = {};  // MachineState::transitions per layer
        // An entry variant of the clip that just started (AnimationClip::entries) for the clip before it: used
        // instead of the inertialized transition.
        EntryCorrection entry;
        ClipEntry pendingEntry;
        bool entryStart = false;
        struct PoseLayer {  // a layer of the animator this frame (stepLayer's result and the layer's weight)
            Motion* cur = nullptr;
            Motion* next = nullptr;
            float w = 0.0f;       // the fade to `next`
            float weight = 0.0f;  // of the layer (the base: unused)
        };
        PoseLayer poseLayers[AnimatorController::kMaxLayers];
        int poseLayerCount = 0;
        // animator controller
        std::shared_ptr<const AnimatorController> controller;
        uint64_t controllerAsset = 0;
        MachineState machine;
        uint32_t seenSequence = 0;
        std::vector<Motion> stateMotions;  // per state: its clip / tree, resolved on first use
        // the controller's layers 1.. (layers[0] is layer 1)
        struct Layer {
            MachineState machine;
            uint32_t seenSequence = 0;
            std::vector<Motion> stateMotions;
            std::vector<float> mask;  // per bone of the skeleton (empty: not resolved yet)
            // a layer without a mask takes the region of the clip it plays (cached for that clip)
            const AnimationClip* regionClip = nullptr;
            std::vector<float> regionMask;
        };
        std::vector<Layer> layers;
        DenseRef layersRef;
        std::vector<BoneTransform> layerPose, layerNext;
        // An action's clip over the animator (AnimationPlayer with kAnimationExplicitStart on an entity whose Animator
        // plays): `overlay` replaces the machine's pose by `weight`; a new one cross-fades from `from`.
        struct Overlay {
            char clip[64] = {};
            uint64_t clips = 0;
            uint32_t sequence = 0;
            bool known = false;
            Motion motion, from;
            float fromElapsed = 0.0f, fromDuration = 0.0f;
            float ramp = 0.0f;    // 0..1 linear, towards 1 while the clip plays, towards 0 after it ended
            float weight = 0.0f;  // of this frame (smoothed ramp)
            float fromWeight = 0.0f;
            uint32_t maskPreset = 0;   // kAnimationMaskBits of the player: 0 = every bone
            std::vector<float> mask;   // per bone of the skeleton (resolved when the preset or the skeleton changes)
            const AnimationClip* regionClip = nullptr;  // without a preset: the clip's region (cached for that clip)
            std::vector<float> regionMask;
        } overlay;
        // Run-time IK (AnimationIk) and an action's aim (AnimationAim) for this frame's pose, in the model's space
        // (gatherIk() reads the components on the main thread, poseInstance() solves). A goal that was switched off
        // keeps its last target while its weight fades out.
        DenseRef ikRef, aimRef;
        IkGoalSolve ik[AnimationIk::kGoals];
        float ikWeight[AnimationIk::kGoals] = {};
        int aimBones[AnimationAim::kBones] = {-1, -1, -1, -1};
        float aimWeights[AnimationAim::kBones] = {};
        int aimCount = 0;
        float aimPitch = 0.0f, aimYaw = 0.0f;
        std::vector<BoneTransform> ikScratch;
        // Automatic foot placement (FootPlacement): the legs found on the skeleton, the ground under each foot smoothed
        // over frames (gatherFeet() casts the rays on the main thread, poseInstance() bends the legs).
        DenseRef footRef;
        FootSolve foot;
        uint32_t footHashes[2] = {~0u, ~0u};  // the component's bone names the legs were found with
        const Skeleton* footSkeleton = nullptr;
        bool footLegs = false;
        float footWeight = 0.0f;  // reached at the component's speed
        // A ragdoll's bodies as this client shows them, in the model's space: they place the bones instead of IK and
        // foot placement (gatherRagdoll() reads them on the main thread).
        std::vector<RagdollBonePose> ragdoll;
        bool ragdollLimbs = false;  // only limbs of it: the rest is animated, with IK and feet on the ground
        uint32_t ragdollBones = 0;  // which bones, as a sum: changes are blended
        float ragdollFade = 0.3f;  // back to the animation once it is gone
        std::vector<WheelBonePose> wheels;  // a vehicle's wheels that are bones, over the animation
        bool wheelsMoved = false;           // nothing plays: since the last pose
        // Pose update LOD: frames until the next pose, and the time step piled up since the last one.
        uint32_t lodWait = 0;
        bool offscreen = false;  // outside every view when it was last posed
        float lodDt = 0.0f;      // real seconds (IK and foot placement fades)
        float lodPoseDt = 0.0f;  // the pose's time steps (inertialized transitions)
        // property tracks
        EntityProperties properties;
    };
    Instance& instanceAt(std::vector<uint32_t>& cache, size_t i, EntityId e);
    template <class T>
    const T* lookup(World& world, ComponentId c, EntityId e, DenseRef& ref) const;
    void updatePlayer(World& world, Instance& inst, const AnimationPlayer& player, float dt);
    void updateOverlay(World& world, Instance& inst, const AnimationPlayer& player, float dt);
    void poseInstance(Instance& inst);  // (any thread: touches nothing but the instance)
    void inertialize(Instance& inst);
    bool updateAnimator(World& world, Instance& inst, const Animator& animator, float dt);
    // One layer's machine this frame: follows the server's state (or runs here for a local entity), its events
    // (`weight`: the layer's), and what it plays now.
    struct LayerFrame {
        Motion* cur = nullptr;
        Motion* next = nullptr;
        float w = 0.0f;  // the fade to `next`
    };
    bool stepLayer(World& world, Instance& inst, int layer, uint32_t state, uint32_t sequence, uint32_t startTick, float speed, float dt,
                   const me::AnimationParameters* params, bool local, float weight, LayerFrame& out);
    // A layer's pose (its fade mixed); additive: as changes from its motions' references. A state that plays
    // nothing leaves `under` (the pose under the layer) as it is.
    void sampleLayer(Instance& inst, const LayerFrame& frame, bool additive, const std::vector<BoneTransform>& under, std::vector<BoneTransform>& out);
    void start(Instance& inst, const AnimationPlayer& player, double initialTime);
    Motion& stateMotion(Instance& inst, int state) { return stateMotion(inst, 0, state); }
    Motion& stateMotion(Instance& inst, int layer, int state);
    bool refreshModel(World& world, Instance& inst);
    void finishPose(Instance& inst);
    void gatherIk(World& world, Instance& inst, float dt);
    void gatherFeet(World& world, Instance& inst, const ::me::Transform& placement, bool placed, float dt);
    void solveIk(Instance& inst);  // (any thread, like poseInstance)
    // The parts of every ragdoll this client sees, by entity; what they do to an instance this frame.
    void findRagdolls(World& world);
    void gatherRagdoll(World& world, Instance& inst, float dt);
    // The wheels of vehicles that are bones of the vehicle's model, by vehicle.
    void findWheels(World& world);
    bool gatherWheels(World& world, Instance& inst);  // true: they moved
    // Whether an instance gets new bones this frame (pose update LOD); adds dt to what its next pose steps over.
    bool lodDue(World& world, Instance& inst, float dt);
    void findViews(World& world);
    bool inView(const Instance& inst, const ::me::Transform& placement) const;
    bool placement(World& world, EntityId e, ::me::Transform& out) const;
    void applyProperties(World& world, Instance& inst, const Motion* a, float wa, const Motion* b, float wb, const me::AnimationParameters* params);
    void release(World& world, Instance& inst);
    void removeInstance(size_t index);

    World& world_;
    ClientHost* client_ = nullptr;
    std::vector<Instance> instances_;
    std::unordered_map<EntityId, uint32_t> index_;
    std::vector<uint32_t> playerSlots_, animatorSlots_;  // per position in the pools: the instance
    std::vector<uint32_t> poseQueue_;                    // update(): the instances to pose this frame
    uint64_t frame_ = 0;
    uint64_t generation_ = 0;
    int32_t eventType_ = -1;
    ComponentId modelId_ = kInvalidComponent, playerId_ = kInvalidComponent, animatorId_ = kInvalidComponent, paramsId_ = kInvalidComponent,
                transformId_ = kInvalidComponent, layersId_ = kInvalidComponent, ikId_ = kInvalidComponent, aimId_ = kInvalidComponent,
                footId_ = kInvalidComponent, cameraId_ = kInvalidComponent, ragdollId_ = kInvalidComponent, ragdollPartId_ = kInvalidComponent,
                wheelId_ = kInvalidComponent, attachmentId_ = kInvalidComponent;
    AttachmentIndex tree_;
    EntityProperties::DrivenChanged driven_;
    std::vector<std::pair<Motion*, float>> mix_;  // property tracks of the layers this frame
    AnimationSettings settings_;
    struct ShownPart {
        uint32_t bone = 0, axis = 0;
        bool limb = false;
        Transform at;
    };
    std::unordered_map<EntityId, std::vector<ShownPart>> ragdolls_;  // this frame's
    struct WheelBones {
        EntityId vehicle = kInvalidEntity;
        std::vector<std::pair<uint32_t, WheelBonePose>> wheels;  // bone name's hash, pose (its bone not looked up yet)
    };
    std::vector<WheelBones> wheels_;  // this frame's, vehicles in the order of their first wheel
    std::vector<uint32_t> wheelSlots_;
    std::vector<PoseFrustum> views_;  // this frame's cameras (pose update LOD)
    struct DrawnView {
        SkinPoseView view;
        uint64_t frame = 0;  // when the renderer last drew it
    };
    std::vector<DrawnView> drawn_;
    size_t posedLast_ = 0;
    std::unordered_map<uint64_t, BoneShape> shapes_;  // per model (hit capsules)
};

// The server's system (one per map instance, added by the package): animator state machines (the
// replicated state, gameplay events of states), AnimationPlayer start ticks, gameplay events of clips,
// the fields of property tracks the server computes (and which of them it does not send).
class AnimationServerSystem final : public HostSystem {
public:
    explicit AnimationServerSystem(World& world, MapInstance* instance = nullptr);
    ~AnimationServerSystem() override;
    void update(World& world, float dt) override;
    // The machine of an entity's layer (null when it has no Animator, no such layer or it has not run yet).
    const MachineState* machine(EntityId entity, int layer = 0) const;
    const AnimatorController* controller(EntityId entity) const;
    // The time of the clip an entity's AnimationPlayer plays, as the server counts it (-1: none).
    double clipTime(EntityId entity) const;

    void setSettings(const AnimationSettings& settings) { settings_ = settings; }

    // Bones on demand (the server poses nothing by itself): an entity's skinned Model posed with what its AnimationPlayer
    // or animator plays at network time `time` (0, or later than the last tick: now). Earlier times (lag compensation,
    // MapInstance::raycastPast's PastHit::time): what played then, with the fades and blend tree parameters of that
    // moment, for entities whose history is recorded (a HistoryShape, a high-fidelity group; PlayHistory.h). For others
    // the clips and states playing now are wound back; one that started after `time` is taken at its start. The base layer, override layers with their masks and an action's
    // clip over the machine count; additive layers, run-time IK and foot placement (cosmetic, clients only) do not.
    // `model` gets the bones in the model's space, `placement` the entity's Transform at that time (its history when
    // it has one). False: no skinned model.
    // An entity that is a ragdoll has its bones where the bodies are.
    bool bonePose(EntityId entity, NetTime time, std::vector<Mat34>& model, ::me::Transform& placement);
    // The same pose without the ragdoll: what the animation plays (and a ragdoll's motors hold).
    bool animatedPose(EntityId entity, NetTime time, std::vector<Mat34>& model, ::me::Transform& placement);
    // The ragdolls of this world (Ragdoll.h).
    RagdollSimulation& ragdolls() { return *ragdolls_; }
    // The hit capsules of the entity's bones at `time`, in world space (HitCapsules.h).
    bool hitCapsules(EntityId entity, NetTime time, std::vector<PlacedCapsule>& out);
    // The nearest bone a ray (radius > 0: a sphere) hits at `time`. False: none within maxDistance.
    bool raycastBones(EntityId entity, NetTime time, Vec3 origin, Vec3 direction, float maxDistance, float radius, CapsuleHit& out);

private:
    struct Entry {
        EntityId entity = kInvalidEntity;
        uint64_t seen = 0;
        uint64_t generation = 0;
        // Animator
        std::shared_ptr<const AnimatorController> controller;
        uint64_t asset = 0;
        MachineState machine;
        std::vector<Motion> stateMotions;
        struct Layer {  // the controller's layers 1.. (layers[0] is layer 1)
            MachineState machine;
            std::vector<Motion> stateMotions;
        };
        std::vector<Layer> layers;
        // AnimationPlayer
        char clipName[64] = {};
        uint64_t clipsAsset = 0;
        uint32_t sequence = 0;
        float speed = 1.0f;
        bool paused = false;
        bool started = false;
        Motion current, previous;
        float fadeElapsed = 0.0f, fadeDuration = 0.0f;
        float fadeWeight = 1.0f;  // of `current` against `previous` after the last tick
        EntityProperties properties;
        // bones on demand (bonePose): the clips of what plays with their keys, mapped to the model's skeleton
        uint64_t boneGeneration = 0;
        const Skeleton* boneSkeleton = nullptr;
        std::vector<std::pair<const AnimationClip*, ClipRef>> boneClips;
        std::vector<std::vector<float>> layerMasks;  // per layer 1.. (resolved for boneSkeleton)
        std::vector<std::vector<Motion>> boneStates;  // per layer and state: motions the server's own do not cover
        // what plays, for posing bones at a past moment
        Tick stamp = 0;                        // the tick of the state the last update made
        std::unique_ptr<PlayHistory> played;   // the last ticks (recorded entities only)
        // the clips the AnimationPlayer played lately, by the numbers PlayedMotion::motion has
        struct PlayedClip {
            char clip[64] = {};
            uint64_t clips = 0;
            Tick used = 0;
            std::unique_ptr<Motion> motion;  // looked up when bones are posed
        };
        std::vector<PlayedClip> clips;
        PlayedLayer player;  // the AnimationPlayer now (its fade in seconds is below)
        float playerSpeed = 1.0f, previousSpeed = 1.0f;
        float playerFade = 0.0f, playerFadeDuration = 0.0f;
        // Clips with their own start time (actions: kAnimationExplicitStart), oldest first. They may start a few ticks
        // before the server heard of them, so they are kept by their own times.
        struct PlayedAction {
            int16_t clip = -1;
            uint32_t sequence = 0, flags = 0;
            Tick start = 0, end = 0;  // (end 0: until its clip ends)
            float startTime = 0.0f, speed = 1.0f, fade = 0.0f;
        };
        std::vector<PlayedAction> actions;
    };
    Entry& entryAt(std::vector<uint32_t>& cache, size_t i, EntityId e);
    void updatePlayer(World& world, Entry& entry, AnimationPlayer& player, float dt);
    void updateAnimator(World& world, Entry& entry, Animator& animator, float dt);
    Motion& stateMotion(Entry& entry, int state) { return stateMotion(entry, 0, state); }
    Motion& stateMotion(Entry& entry, int layer, int state);
    void removeEntry(World& world, size_t index);
    const BoneShape* shapeOf(EntityId entity);
    const ClipRef* boneClip(Entry& entry, const AnimationClip* clip, uint64_t asset);
    // What plays: kept for the past while the world runs, posed when somebody asks.
    int16_t playedClip(Entry& entry, const AnimationPlayer& player);
    void trackStart(Entry& entry, const AnimationPlayer& player, float fade);
    void trackPlayer(Entry& entry, const AnimationPlayer& player, const me::AnimationParameters* params, bool paused, double step);
    void trackAction(Entry& entry, const AnimationPlayer& player);
    void machineLayers(Entry& entry, const me::AnimationParameters* params, std::vector<PlayedLayer>& out);
    void recordPlayed(Entry& entry, const std::vector<PlayedLayer>& layers);
    void playedAt(Entry& entry, NetTime time, const me::AnimationParameters* params, std::vector<PlayedLayer>& out);
    Motion& clipMotion(Entry& entry, int16_t clip, uint64_t mesh);
    void poseMotion(Entry& entry, Motion& motion, const PlayedMotion& played, bool state, std::vector<BoneTransform>& pose,
                    const std::vector<BoneTransform>* under = nullptr);
    void poseActions(Entry& entry, NetTime time, bool machine, uint64_t mesh, std::vector<BoneTransform>& local);
    Motion& boneState(Entry& entry, int layer, int state, uint64_t mesh);
    // `under` (an override layer): bones the motion does not move keep that pose instead of the rest pose.
    void sampleAt(Entry& entry, const Motion& m, double time, std::vector<BoneTransform>& pose, const std::vector<BoneTransform>* under = nullptr);

    World& world_;
    MapInstance* instance_ = nullptr;
    std::vector<Entry> entries_;
    std::unordered_map<EntityId, uint32_t> index_;
    std::vector<uint32_t> playerSlots_, animatorSlots_;
    int32_t eventType_ = -1;
    uint64_t frame_ = 0;
    uint64_t generation_ = 0;
    ComponentId playerId_ = kInvalidComponent, animatorId_ = kInvalidComponent, paramsId_ = kInvalidComponent, layersId_ = kInvalidComponent,
                modelId_ = kInvalidComponent, transformId_ = kInvalidComponent;
    AttachmentIndex tree_;
    EntityProperties::DrivenChanged driven_;
    std::vector<std::pair<Motion*, float>> mix_;
    AnimationSettings settings_;
    std::unordered_map<uint64_t, BoneShape> shapes_;  // per model
    std::vector<BoneTransform> poseLocal_, poseScratch_, poseLayer_, poseNext_;  // bonePose's buffers
    std::vector<PlayedLayer> playedLayers_;
    Motion noMotion_;
    std::vector<Mat34> poseModel_;
    std::vector<PlacedCapsule> placed_;
    std::unique_ptr<RagdollSimulation> ragdolls_;
};
using AnimatorServerSystem = AnimationServerSystem;  // the name before property tracks (C++ API of 0.4)

}  // namespace me::anim
