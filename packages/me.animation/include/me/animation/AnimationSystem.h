#pragma once
// Poses skinned models in a client world (one system per ClientHost, added by the package).
//
// Every frame, for each entity with a Model whose mesh has a skeleton: plays its AnimationPlayer
// clip (cross-fading from the previous one), turns the local pose into model-space bone matrices,
// the GPU skinning palette (bone x inverse bind) and the posed bounds (from per-bone boxes). The
// renderer reads the palette through me::skinPoseSource(); game code reads bones through
// boneMatrix() (C#: Animation.TryGetBone).
//
// Poses are data the system owns (not components): they are rebuilt every frame, never replicated
// and do not survive a hot reload of the world - like GPU buffers.
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "me/animation/AnimationClip.h"
#include "me/animation/AnimationComponents.h"
#include "me/animation/BlendTree.h"
#include "me/animation/StateMachine.h"
#include "me/animation/Skeleton.h"
#include "me/rendering/SkinnedPose.h"
#include "me/replication/HostSystem.h"

namespace me::anim {

// Skeletons and clips of imported models (Library/Imported/<id>.skel / .anim of the active
// project), loaded on first use and shared by every world. Re-imported files are picked up.
class AnimationAssets {
public:
    static AnimationAssets& instance();
    std::shared_ptr<const Skeleton> skeleton(uint64_t asset);
    std::shared_ptr<const AnimationClipSet> clips(uint64_t asset, bool metadataOnly = false);
    // A .blendtree under Assets/ (null when missing or broken). Edited files are reloaded.
    std::shared_ptr<const BlendTree> blendTree(uint64_t asset);
    // An .animator under Assets/ (null when missing or broken). Edited files are reloaded.
    std::shared_ptr<const AnimatorController> controller(uint64_t asset);
    void clear();

private:
    template <class T>
    struct Entry {
        std::shared_ptr<const T> value;  // null: the asset has none
        std::filesystem::file_time_type stamp{};
        double checkedAt = -1e9;
    };
    std::unordered_map<uint64_t, Entry<Skeleton>> skeletons_;
    std::unordered_map<uint64_t, Entry<AnimationClipSet>> clips_, metadata_;
    std::unordered_map<uint64_t, Entry<BlendTree>> trees_;
    std::unordered_map<uint64_t, Entry<AnimatorController>> controllers_;
};

// Seconds of one cycle of an animator state at speed 1: its clip's length, or its blend tree's
// clips weighted by the parameters (clip metadata only: works on the server).
float animatorStateLength(const AnimatorController& controller, int state, const me::AnimationParameters* params);

// Runs the animator state machines of a server world: writes Animator.state / sequence when an
// entity enters a state (they replicate) and emits the states' gameplay events (AnimationEvent).
class AnimatorServerSystem final : public HostSystem {
public:
    explicit AnimatorServerSystem(World& world);
    void update(World& world, float dt) override;
    // The machine of an entity (null when it has no Animator or it has not run yet).
    const MachineState* machine(EntityId entity) const;
    const AnimatorController* controller(EntityId entity) const;

private:
    struct Entry {
        std::shared_ptr<const AnimatorController> controller;
        uint64_t asset = 0;
        MachineState machine;
        uint64_t seen = 0;
    };
    std::unordered_map<EntityId, Entry> entries_;
    int32_t eventType_ = -1;
    uint64_t frame_ = 0;
};

// Registers AnimationEvent on a world's event bus (the same layout as the C# struct).
int32_t registerAnimationEvent(World& world);
void emitAnimationEvent(World& world, int32_t type, EntityId entity, const AnimatorController& controller, int state, int event);

class AnimationSystem final : public HostSystem {
public:
    explicit AnimationSystem(World& world);
    ~AnimationSystem() override;

    void update(World& world, float dt) override;

    // The system posing a world (nullptr: none, e.g. the editor's edit-mode world).
    static AnimationSystem* forWorld(const World& world);

    bool pose(EntityId entity, SkinPose& out) const;
    const Skeleton* skeleton(EntityId entity) const;
    // A bone in the model's space (before the entity's Transform), false when the entity is not
    // posed or has no such bone.
    bool boneMatrix(EntityId entity, std::string_view bone, Mat34& out) const;
    // The animator machine of an entity as this client runs it (null: no Animator).
    const MachineState* machine(EntityId entity) const;
    size_t posedCount() const;

private:
    // A clip of a model, mapped to the instance's skeleton.
    struct ClipRef {
        std::shared_ptr<const AnimationClipSet> set;
        const AnimationClip* clip = nullptr;
        std::vector<int> map;  // track -> bone
    };
    // What plays: a clip, or a blend tree (its clips in step: `time` is then the normalized phase).
    struct Playing {
        ClipRef single;
        std::shared_ptr<const BlendTree> tree;
        uint64_t treeAsset = 0;
        std::vector<ClipRef> parts;  // per tree motion
        std::vector<float> weights;
        float time = 0.0f;
        bool loop = true;
        bool valid() const { return single.clip || tree; }
    };
    struct Instance {
        uint64_t mesh = 0;
        std::shared_ptr<const Skeleton> skeleton;
        std::string clipName;
        uint64_t clipsAsset = 0;
        uint32_t sequence = 0;
        bool started = false;
        Playing current, previous;
        float fadeElapsed = 0.0f, fadeDuration = 0.0f;
        std::vector<BoneTransform> local, blendFrom, scratch;
        std::vector<Mat34> model;
        std::vector<float> palette;  // 12 floats per bone
        Vec3 boundsMin, boundsMax;
        bool posed = false;
        bool warned = false;
        uint64_t seen = 0;
        // animator controller
        std::shared_ptr<const AnimatorController> controller;
        uint64_t controllerAsset = 0;
        MachineState machine;
        uint32_t seenSequence = 0;
        std::vector<Playing> stateMotions;  // per state: its clip / tree, resolved on first use
    };
    void start(Instance& inst, const char* clip, uint64_t clipsAsset, uint64_t meshAsset, float fade, uint32_t flags);
    // Animator: steps / follows the machine and writes inst.local. False: nothing to pose.
    bool updateAnimator(World& world, EntityId e, Instance& inst, const Animator& animator, const me::AnimationParameters* params, float dt);
    Playing& stateMotion(Instance& inst, int state, uint64_t meshAsset);
    // A motion at a normalized time (no advancing): clip time = t x length, tree phase = t.
    void sampleAt(Playing& p, float normalizedTime, bool loop, const me::AnimationParameters* params, const Skeleton& skeleton,
                  std::vector<BoneTransform>& pose, std::vector<BoneTransform>& scratch);
    void finishPose(Instance& inst, uint64_t meshAsset);
    ClipRef resolve(uint64_t model, const std::string& clip, const Skeleton& skeleton) const;
    void bindTree(Playing& p, std::shared_ptr<const BlendTree> tree, const Skeleton& skeleton) const;
    // Advances by `step` seconds of clip time and writes the local pose.
    void advanceAndSample(Playing& p, float step, const me::AnimationParameters* params, const Skeleton& skeleton, std::vector<BoneTransform>& pose,
                          std::vector<BoneTransform>& scratch);

    World& world_;
    std::unordered_map<EntityId, Instance> instances_;
    uint64_t frame_ = 0;
    int32_t eventType_ = -1;
};

}  // namespace me::anim
