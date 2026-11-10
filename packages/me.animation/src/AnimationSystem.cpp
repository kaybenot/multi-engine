#include "me/animation/AnimationSystem.h"

#include <chrono>
#include <cstring>

#include "me/animation/AnimationComponents.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/rendering/RenderComponents.h"

namespace me::anim {

namespace {

double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

constexpr double kRecheckSeconds = 1.0;  // how often a loaded file is checked for a re-import

std::unordered_map<const World*, AnimationSystem*>& registry() {
    static std::unordered_map<const World*, AnimationSystem*> systems;
    return systems;
}

}  // namespace

// ------------------------------------------------------------------ assets

AnimationAssets& AnimationAssets::instance() {
    static AnimationAssets assets;
    return assets;
}

void AnimationAssets::clear() {
    skeletons_.clear();
    clips_.clear();
    metadata_.clear();
    trees_.clear();
    controllers_.clear();
}

namespace {
// Loads (or reloads after a re-import) the file of an asset into an entry.
template <class T, class Entry, class Read>
std::shared_ptr<const T> lookup(std::unordered_map<uint64_t, Entry>& map, uint64_t asset, const char* extension, Read read) {
    if (asset == 0) return nullptr;
    const AssetDatabase* db = activeAssets();
    if (!db) return nullptr;
    Entry& e = map[asset];
    const double t = now();
    if (t - e.checkedAt < kRecheckSeconds) return e.value;
    e.checkedAt = t;
    const std::filesystem::path path = db->importedPath(asset, extension);
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(path, ec);
    if (ec) {
        e.value = nullptr;
        return nullptr;
    }
    if (e.value && stamp == e.stamp) return e.value;
    auto value = std::make_shared<T>();
    std::string error;
    if (!read(path, *value, &error)) {
        logWarn("animation: {}", error);
        e.value = nullptr;
        return nullptr;
    }
    e.value = std::move(value);
    e.stamp = stamp;
    return e.value;
}
}  // namespace

std::shared_ptr<const Skeleton> AnimationAssets::skeleton(uint64_t asset) {
    return lookup<Skeleton>(skeletons_, asset, ".skel", [](const auto& p, Skeleton& s, std::string* e) { return readSkeleton(p, s, e); });
}

std::shared_ptr<const AnimationClipSet> AnimationAssets::clips(uint64_t asset, bool metadataOnly) {
    return lookup<AnimationClipSet>(metadataOnly ? metadata_ : clips_, asset, ".anim",
                                    [metadataOnly](const auto& p, AnimationClipSet& s, std::string* e) { return readClips(p, s, metadataOnly, e); });
}

namespace {
// A JSON asset under Assets/ with the given extension, (re)loaded when the file changes.
template <class T, class Entry, class Read>
std::shared_ptr<const T> lookupAssetFile(std::unordered_map<uint64_t, Entry>& map, uint64_t asset, const char* extension, Read read) {
    if (asset == 0) return nullptr;
    const AssetDatabase* db = activeAssets();
    const AssetInfo* info = db ? db->find(asset) : nullptr;
    if (!info || info->type != AssetType::Animation || info->path.extension() != extension) return nullptr;
    Entry& e = map[asset];
    const double t = now();
    if (t - e.checkedAt < kRecheckSeconds) return e.value;
    e.checkedAt = t;
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(info->path, ec);
    if (ec) return e.value = nullptr;
    if (e.value && stamp == e.stamp) return e.value;
    auto value = std::make_shared<T>();
    std::string error;
    if (!read(info->path, *value, &error)) {
        logWarn("animation: {}", error);
        return e.value = nullptr;
    }
    e.stamp = stamp;
    return e.value = std::move(value);
}
}  // namespace

std::shared_ptr<const BlendTree> AnimationAssets::blendTree(uint64_t asset) {
    return lookupAssetFile<BlendTree>(trees_, asset, ".blendtree", [](const auto& p, BlendTree& t, std::string* e) { return readBlendTree(p, t, e); });
}

std::shared_ptr<const AnimatorController> AnimationAssets::controller(uint64_t asset) {
    return lookupAssetFile<AnimatorController>(controllers_, asset, ".animator",
                                               [](const auto& p, AnimatorController& c, std::string* e) { return readAnimatorController(p, c, e); });
}

// ------------------------------------------------------------------ animator helpers

float animatorStateLength(const AnimatorController& c, int state, const AnimationParameters* params) {
    if (state < 0 || static_cast<size_t>(state) >= c.states.size()) return 1.0f;
    const AnimatorStateDef& s = c.states[static_cast<size_t>(state)];
    AnimationAssets& assets = AnimationAssets::instance();
    if (auto tree = assets.blendTree(s.motion)) {
        std::vector<float> w;
        blendWeights(*tree, params ? params->get(nameHash(tree->parameterX)) : 0.0f, params ? params->get(nameHash(tree->parameterY)) : 0.0f, w);
        float length = 0.0f, used = 0.0f;
        for (size_t i = 0; i < tree->motions.size(); ++i) {
            if (w[i] <= 0.0f) continue;
            auto set = assets.clips(tree->motions[i].model, true);
            const AnimationClip* clip = set ? set->find(tree->motions[i].clip) : nullptr;
            if (!clip) continue;
            length += w[i] * clip->duration / std::max(std::fabs(tree->motions[i].speed), 0.01f);
            used += w[i];
        }
        return used > 0.0f && length > 1e-3f ? length / used : 1.0f;
    }
    auto set = assets.clips(s.motion, true);
    const AnimationClip* clip = set ? (s.clip.empty() ? (set->clips.empty() ? nullptr : &set->clips.front()) : set->find(s.clip)) : nullptr;
    return clip && clip->duration > 1e-3f ? clip->duration : 1.0f;
}

int32_t registerAnimationEvent(World& world) {
    return world.events().registerType<AnimationEvent>(kAnimationEventName, {
                                                                                ME_FIELD(AnimationEvent, entity, UInt, None),
                                                                                ME_FIELD(AnimationEvent, nameHash, UInt, None),
                                                                                ME_FIELD(AnimationEvent, name, String, None),
                                                                                ME_FIELD(AnimationEvent, state, String, None),
                                                                            });
}

void emitAnimationEvent(World& world, int32_t type, EntityId entity, const AnimatorController& c, int state, int event) {
    if (type < 0) return;
    const AnimatorStateDef& s = c.states[static_cast<size_t>(state)];
    const AnimatorEventDef& def = s.events[static_cast<size_t>(event)];
    AnimationEvent ev;
    ev.entity = entity;
    ev.nameHash = nameHash(def.name);
    std::strncpy(ev.name, def.name.c_str(), sizeof(ev.name) - 1);
    std::strncpy(ev.state, s.name.c_str(), sizeof(ev.state) - 1);
    // the bus may have been re-registered by C# with its own description: same size required
    if (world.events().type(static_cast<uint32_t>(type)).layout.size != sizeof(AnimationEvent)) return;
    world.events().emit(static_cast<uint32_t>(type), &ev, "Animator");
}

// ------------------------------------------------------------------ server

AnimatorServerSystem::AnimatorServerSystem(World& world) : eventType_(registerAnimationEvent(world)) {}

void AnimatorServerSystem::update(World& world, float dt) {
    ME_PROFILE_SCOPE("Animator (server)");
    ++frame_;
    const ComponentRegistry& reg = world.registry();
    const ComponentId animatorId = reg.idOf(kAnimatorName);
    const ComponentId paramsId = reg.idOf(kAnimationParametersName);
    if (animatorId == kInvalidComponent) return;
    AnimationAssets& assets = AnimationAssets::instance();
    MachineStep step;
    for (EntityId e : world.entitiesWith(animatorId)) {
        Animator* animator = static_cast<Animator*>(world.get(animatorId, e));
        auto controller = assets.controller(animator->controller);
        if (!controller || controller->states.empty()) continue;
        Entry& entry = entries_[e];
        entry.seen = frame_;
        if (entry.asset != animator->controller) entry = Entry{controller, animator->controller, {}, frame_};
        if (entry.controller != controller) entry.controller = controller;  // edited while playing: keep the state
        const AnimationParameters* params = paramsId != kInvalidComponent ? static_cast<const AnimationParameters*>(world.get(paramsId, e)) : nullptr;
        const AnimatorController& c = *controller;
        stepMachine(c, params, entry.machine, dt * animator->speed, [&](int s) { return animatorStateLength(c, s, params); }, true, step);
        if (step.entered) {
            animator = static_cast<Animator*>(world.get(animatorId, e));
            animator->state = c.states[static_cast<size_t>(step.enteredState)].hash;
            ++animator->sequence;
        }
        for (const MachineStep::Event& ev : step.events)
            if (c.states[static_cast<size_t>(ev.state)].events[static_cast<size_t>(ev.event)].server) emitAnimationEvent(world, eventType_, e, c, ev.state, ev.event);
    }
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (it->second.seen != frame_) it = entries_.erase(it);
        else ++it;
    }
}

const MachineState* AnimatorServerSystem::machine(EntityId entity) const {
    auto it = entries_.find(entity);
    return it == entries_.end() ? nullptr : &it->second.machine;
}

const AnimatorController* AnimatorServerSystem::controller(EntityId entity) const {
    auto it = entries_.find(entity);
    return it == entries_.end() ? nullptr : it->second.controller.get();
}

// ------------------------------------------------------------------ system

AnimationSystem::AnimationSystem(World& world) : world_(world), eventType_(registerAnimationEvent(world)) { registry()[&world] = this; }

AnimationSystem::~AnimationSystem() {
    auto it = registry().find(&world_);
    if (it != registry().end() && it->second == this) registry().erase(it);
}

AnimationSystem* AnimationSystem::forWorld(const World& world) {
    auto it = registry().find(&world);
    return it == registry().end() ? nullptr : it->second;
}

AnimationSystem::ClipRef AnimationSystem::resolve(uint64_t model, const std::string& clip, const Skeleton& skeleton) const {
    ClipRef r;
    r.set = AnimationAssets::instance().clips(model);
    r.clip = r.set ? r.set->find(clip) : nullptr;
    if (r.clip) r.map = mapTracks(*r.clip, skeleton);
    return r;
}

void AnimationSystem::bindTree(Playing& p, std::shared_ptr<const BlendTree> tree, const Skeleton& skeleton) const {
    p.tree = std::move(tree);
    p.parts.clear();
    if (!p.tree) return;
    for (const BlendMotion& m : p.tree->motions) {
        p.parts.push_back(resolve(m.model, m.clip, skeleton));
        if (!p.parts.back().clip)
            logWarn("animation: blend tree {}: no clip '{}' in model {}", AssetDatabase::idToString(p.treeAsset), m.clip, AssetDatabase::idToString(m.model));
    }
}

void AnimationSystem::start(Instance& inst, const char* clip, uint64_t clipsAsset, uint64_t meshAsset, float fade, uint32_t flags) {
    // what was playing fades out (only if something was visible)
    if (inst.current.valid() && fade > 0.0f) {
        inst.previous = std::move(inst.current);
        inst.fadeElapsed = 0.0f;
        inst.fadeDuration = fade;
    } else {
        inst.previous = Playing{};
        inst.fadeDuration = 0.0f;
    }
    inst.current = Playing{};
    inst.warned = false;
    inst.current.loop = (flags & kAnimationOnce) == 0;
    if (auto tree = AnimationAssets::instance().blendTree(clipsAsset)) {  // a blend tree
        inst.current.treeAsset = clipsAsset;
        bindTree(inst.current, std::move(tree), *inst.skeleton);
        inst.current.loop = true;
        return;
    }
    if (!clip[0]) return;
    const uint64_t source = clipsAsset ? clipsAsset : meshAsset;
    inst.current.single = resolve(source, clip, *inst.skeleton);
    if (!inst.current.single.clip) {
        auto set = AnimationAssets::instance().clips(source);
        logWarn("animation: no clip '{}' in model {} ({} clips there)", clip, AssetDatabase::idToString(source), set ? set->clips.size() : 0);
        inst.warned = true;
        inst.current = Playing{};
    }
}

void AnimationSystem::advanceAndSample(Playing& p, float step, const AnimationParameters* params, const Skeleton& skeleton,
                                       std::vector<BoneTransform>& pose, std::vector<BoneTransform>& scratch) {
    if (p.single.clip) {
        p.time += step;
        const float duration = p.single.clip->duration;
        if (!p.loop) p.time = std::clamp(p.time, 0.0f, duration);
        else if (duration > 0.0f && std::fabs(p.time) > duration) p.time = std::fmod(p.time, duration);
        sampleClip(*p.single.clip, p.single.map, skeleton, p.time, p.loop, pose);
        return;
    }
    // blend tree: weights from the parameters, one shared phase
    const BlendTree& tree = *p.tree;
    const float x = params ? params->get(nameHash(tree.parameterX)) : 0.0f;
    const float y = params ? params->get(nameHash(tree.parameterY)) : 0.0f;
    blendWeights(tree, x, y, p.weights);
    float cycle = 0.0f, used = 0.0f;  // the blended length of one cycle
    for (size_t i = 0; i < p.parts.size() && i < p.weights.size(); ++i) {
        if (!p.parts[i].clip || p.weights[i] <= 0.0f) continue;
        cycle += p.weights[i] * p.parts[i].clip->duration / std::max(std::fabs(tree.motions[i].speed), 0.01f);
        used += p.weights[i];
    }
    if (used > 0.0f && cycle > 1e-4f) {
        p.time += step / (cycle / used);
        p.time -= std::floor(p.time);
    }
    float accumulated = 0.0f;
    pose.resize(skeleton.bones.size());
    for (size_t i = 0; i < p.parts.size() && i < p.weights.size(); ++i) {
        const float w = p.weights[i];
        if (!p.parts[i].clip || w <= 1e-4f) continue;
        const AnimationClip& clip = *p.parts[i].clip;
        const float phase = tree.motions[i].speed < 0.0f ? 1.0f - p.time : p.time;
        sampleClip(clip, p.parts[i].map, skeleton, phase * clip.duration, true, accumulated > 0.0f ? scratch : pose);
        if (accumulated > 0.0f) {
            const float t = w / (accumulated + w);
            for (size_t b = 0; b < pose.size(); ++b) pose[b] = blend(pose[b], scratch[b], t);
        }
        accumulated += w;
    }
    if (accumulated <= 0.0f)
        for (size_t b = 0; b < pose.size(); ++b) pose[b] = skeleton.bones[b].rest;
}

void AnimationSystem::update(World& world, float dt) {
    ME_PROFILE_SCOPE("Animation");
    ++frame_;
    const ComponentRegistry& reg = world.registry();
    const ComponentId modelId = reg.idOf(kModelName);
    const ComponentId playerId = reg.idOf(kAnimationPlayerName);
    const ComponentId paramsId = reg.idOf(kAnimationParametersName);
    const ComponentId animatorId = reg.idOf(kAnimatorName);
    if (modelId == kInvalidComponent) return;
    AnimationAssets& assets = AnimationAssets::instance();

    for (EntityId e : world.entitiesWith(modelId)) {
        const Model* model = static_cast<const Model*>(world.get(modelId, e));
        std::shared_ptr<const Skeleton> skeleton = assets.skeleton(model->mesh);
        if (!skeleton || skeleton->bones.empty()) continue;  // not skinned: nothing to pose
        Instance& inst = instances_[e];
        inst.seen = frame_;
        if (inst.mesh != model->mesh || inst.skeleton != skeleton) {  // new model, or re-imported
            inst = Instance{};
            inst.seen = frame_;
            inst.mesh = model->mesh;
            inst.skeleton = skeleton;
        }
        const AnimationPlayer* player = playerId != kInvalidComponent ? static_cast<const AnimationPlayer*>(world.get(playerId, e)) : nullptr;
        const AnimationParameters* params =
            paramsId != kInvalidComponent ? static_cast<const AnimationParameters*>(world.get(paramsId, e)) : nullptr;
        const Animator* animator = animatorId != kInvalidComponent ? static_cast<const Animator*>(world.get(animatorId, e)) : nullptr;
        if (animator && animator->controller) {  // an animator controller plays (AnimationPlayer is ignored)
            inst.posed = updateAnimator(world, e, inst, *animator, params, dt);
            if (inst.posed) finishPose(inst, model->mesh);
            continue;
        }
        char clip[sizeof(AnimationPlayer::clip)] = {};
        if (player) std::memcpy(clip, player->clip, sizeof(clip) - 1);
        const uint64_t clipsAsset = player ? player->clips : 0;
        const uint32_t sequence = player ? player->sequence : 0;
        if (!inst.started || inst.clipName != clip || inst.clipsAsset != clipsAsset || inst.sequence != sequence) {
            start(inst, clip, clipsAsset, model->mesh, player && inst.started ? player->fade : 0.0f, player ? player->flags : 0);
            inst.clipName = clip;
            inst.clipsAsset = clipsAsset;
            inst.sequence = sequence;
            inst.started = true;
        }
        if (inst.current.tree) {  // the tree's file was edited: rebind, keep the phase
            auto latest = assets.blendTree(inst.current.treeAsset);
            if (latest && latest != inst.current.tree) bindTree(inst.current, std::move(latest), *skeleton);
        }
        if (!inst.current.valid() && !inst.previous.valid()) {
            inst.posed = false;  // the bind pose: the renderer draws the mesh as stored
            continue;
        }

        // advance and sample
        const bool paused = player && (player->flags & kAnimationPaused);
        const float step = paused ? 0.0f : dt * (player ? player->speed : 1.0f);
        if (inst.current.valid()) {
            if (inst.current.single.clip) inst.current.loop = !player || (player->flags & kAnimationOnce) == 0;
            advanceAndSample(inst.current, step, params, *skeleton, inst.local, inst.scratch);
        } else {
            inst.local.resize(skeleton->bones.size());
            for (size_t i = 0; i < skeleton->bones.size(); ++i) inst.local[i] = skeleton->bones[i].rest;
        }
        if (inst.previous.valid()) {
            inst.fadeElapsed += paused ? 0.0f : dt;
            if (inst.fadeElapsed >= inst.fadeDuration) {
                inst.previous = Playing{};
            } else {
                advanceAndSample(inst.previous, step, params, *skeleton, inst.blendFrom, inst.scratch);
                float w = inst.fadeElapsed / inst.fadeDuration;
                w = w * w * (3.0f - 2.0f * w);  // smooth start and end
                for (size_t i = 0; i < inst.local.size(); ++i) inst.local[i] = blend(inst.blendFrom[i], inst.local[i], w);
            }
        }
        if (!inst.current.valid() && !inst.previous.valid()) {  // faded out to nothing
            inst.posed = false;
            continue;
        }

        inst.posed = true;
        finishPose(inst, model->mesh);
    }
    // entities that lost their Model (or were destroyed)
    for (auto it = instances_.begin(); it != instances_.end();) {
        if (it->second.seen != frame_) it = instances_.erase(it);
        else ++it;
    }
}

void AnimationSystem::finishPose(Instance& inst, uint64_t meshAsset) {
    // model space, the skinning palette and the bounds
    const Skeleton& skeleton = *inst.skeleton;
    localToModel(skeleton, inst.local, inst.model);
    const size_t n = skeleton.bones.size();
    inst.palette.resize(n * 12);
    for (size_t i = 0; i < n; ++i) {
        const Mat34 skin = inst.model[i] * skeleton.bones[i].inverseBind;
        std::memcpy(&inst.palette[i * 12], skin.m, sizeof(skin.m));
    }
    inst.posed = posedBounds(skeleton, inst.model, inst.boundsMin, inst.boundsMax);
    if (!inst.posed) {  // no bone boxes (an old import): no bounds to trust, keep the bind pose
        if (!inst.warned) logWarn("animation: model {} has no bone bounds: re-import it", AssetDatabase::idToString(meshAsset));
        inst.warned = true;
    }
}

AnimationSystem::Playing& AnimationSystem::stateMotion(Instance& inst, int state, uint64_t meshAsset) {
    if (inst.stateMotions.size() != inst.controller->states.size()) inst.stateMotions.assign(inst.controller->states.size(), Playing{});
    Playing& p = inst.stateMotions[static_cast<size_t>(state)];
    if (p.valid()) return p;
    const AnimatorStateDef& s = inst.controller->states[static_cast<size_t>(state)];
    if (auto tree = AnimationAssets::instance().blendTree(s.motion)) {
        p.treeAsset = s.motion;
        bindTree(p, std::move(tree), *inst.skeleton);
        return p;
    }
    const uint64_t source = s.motion ? s.motion : meshAsset;
    std::string clip = s.clip;
    if (clip.empty())
        if (auto set = AnimationAssets::instance().clips(source); set && !set->clips.empty()) clip = set->clips.front().name;
    p.single = resolve(source, clip, *inst.skeleton);
    return p;
}

void AnimationSystem::sampleAt(Playing& p, float t, bool loop, const AnimationParameters* params, const Skeleton& skeleton,
                               std::vector<BoneTransform>& pose, std::vector<BoneTransform>& scratch) {
    const float phase = loop ? t - std::floor(t) : std::clamp(t, 0.0f, 1.0f);
    if (p.single.clip) {
        sampleClip(*p.single.clip, p.single.map, skeleton, phase * p.single.clip->duration, false, pose);
        return;
    }
    if (!p.tree) {
        pose.resize(skeleton.bones.size());
        for (size_t b = 0; b < pose.size(); ++b) pose[b] = skeleton.bones[b].rest;
        return;
    }
    p.time = phase;
    advanceAndSample(p, 0.0f, params, skeleton, pose, scratch);  // a zero step: weights + the pose at this phase
}

bool AnimationSystem::updateAnimator(World& world, EntityId e, Instance& inst, const Animator& animator, const AnimationParameters* params, float dt) {
    auto controller = AnimationAssets::instance().controller(animator.controller);
    if (!controller || controller->states.empty()) return false;
    if (inst.controllerAsset != animator.controller || inst.controller != controller) {
        const bool sameAsset = inst.controllerAsset == animator.controller;
        inst.controller = controller;
        inst.controllerAsset = animator.controller;
        inst.stateMotions.clear();
        if (!sameAsset) {
            inst.machine = MachineState{};
            inst.seenSequence = 0;
        }
    }
    const AnimatorController& c = *controller;
    const bool local = e >= kFirstLocalEntity;  // no server runs its machine: this client does
    if (!local && animator.sequence != inst.seenSequence) {
        inst.seenSequence = animator.sequence;
        const int target = c.findStateHash(animator.state);
        if (target >= 0) {
            if (inst.machine.state < 0) inst.machine.state = target, inst.machine.time = 0.0f, inst.machine.next = -1;
            else enterState(c, inst.machine, target);
        }
    }
    if (!local && inst.machine.state < 0 && animator.state == 0) return false;  // the server has not started it yet
    MachineStep step;
    stepMachine(c, params, inst.machine, dt * animator.speed, [&](int s) { return animatorStateLength(c, s, params); }, local, step);
    for (const MachineStep::Event& ev : step.events)  // cosmetic events here; a local machine has no server: all of them
        if (local || !c.states[static_cast<size_t>(ev.state)].events[static_cast<size_t>(ev.event)].server)
            emitAnimationEvent(world, eventType_, e, c, ev.state, ev.event);

    const MachineState& m = inst.machine;
    if (m.state < 0) return false;
    const Skeleton& skeleton = *inst.skeleton;
    sampleAt(stateMotion(inst, m.state, inst.mesh), m.time, c.states[static_cast<size_t>(m.state)].loop, params, skeleton, inst.local, inst.scratch);
    if (m.next >= 0 && m.fadeDuration > 0.0f) {
        sampleAt(stateMotion(inst, m.next, inst.mesh), m.nextTime, c.states[static_cast<size_t>(m.next)].loop, params, skeleton, inst.blendFrom,
                 inst.scratch);
        float w = std::clamp(m.fade / m.fadeDuration, 0.0f, 1.0f);
        w = w * w * (3.0f - 2.0f * w);
        for (size_t i = 0; i < inst.local.size(); ++i) inst.local[i] = blend(inst.local[i], inst.blendFrom[i], w);
    }
    return true;
}

const MachineState* AnimationSystem::machine(EntityId entity) const {
    auto it = instances_.find(entity);
    return it == instances_.end() || !it->second.controller ? nullptr : &it->second.machine;
}

bool AnimationSystem::pose(EntityId entity, SkinPose& out) const {
    auto it = instances_.find(entity);
    if (it == instances_.end() || !it->second.posed) return false;
    const Instance& inst = it->second;
    out.matrices = inst.palette.data();
    out.boneCount = static_cast<uint32_t>(inst.skeleton->bones.size());
    out.boundsMin = inst.boundsMin;
    out.boundsMax = inst.boundsMax;
    return true;
}

const Skeleton* AnimationSystem::skeleton(EntityId entity) const {
    auto it = instances_.find(entity);
    return it == instances_.end() ? nullptr : it->second.skeleton.get();
}

bool AnimationSystem::boneMatrix(EntityId entity, std::string_view bone, Mat34& out) const {
    auto it = instances_.find(entity);
    if (it == instances_.end() || !it->second.skeleton) return false;
    const Instance& inst = it->second;
    const int b = inst.skeleton->find(bone);
    if (b < 0) return false;
    if (inst.posed && static_cast<size_t>(b) < inst.model.size()) {
        out = inst.model[static_cast<size_t>(b)];
    } else {  // bind pose
        out = inverse(inst.skeleton->bones[static_cast<size_t>(b)].inverseBind);
    }
    return true;
}

size_t AnimationSystem::posedCount() const {
    size_t n = 0;
    for (const auto& [e, inst] : instances_) n += inst.posed ? 1 : 0;
    return n;
}

}  // namespace me::anim
