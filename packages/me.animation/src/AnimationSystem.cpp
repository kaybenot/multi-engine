#include "me/animation/AnimationSystem.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include <nlohmann/json.hpp>

#include "me/animation/AnimationComponents.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/JobSystem.h"
#include "me/core/Json.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/physics/PhysicsWorld.h"
#include "me/physics/VehicleComponents.h"
#include "me/rendering/RenderComponents.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

namespace me::anim {

namespace {

constexpr uint32_t kNoSlot = UINT32_MAX;
constexpr int kMaxEventCycles = 4;  // a long hitch emits an event at most this many times, not once per cycle missed

std::unordered_map<const World*, AnimationSystem*>& registry() {
    static std::unordered_map<const World*, AnimationSystem*> systems;
    return systems;
}

float smooth(float w) { return w * w * (3.0f - 2.0f * w); }

}  // namespace

// ------------------------------------------------------------------ settings

void AnimationSettings::read(const nlohmann::json& j) {
    jsonRead(j, "poseLod", poseLod);
    if (auto d = j.find("lodDistances"); d != j.end() && d->is_array())
        for (size_t i = 0; i < 3 && i < d->size(); ++i)
            if ((*d)[i].is_number()) lodDistances[i] = std::clamp((*d)[i].get<float>(), 0.0f, 100000.0f);
    // each step farther than the one before it (0: off)
    for (size_t i = 1; i < 3; ++i)
        if (lodDistances[i] > 0.0f && lodDistances[i] < lodDistances[i - 1]) lodDistances[i] = lodDistances[i - 1];
    jsonRead(j, "offscreenInterval", offscreenInterval);
    offscreenInterval = std::clamp(offscreenInterval, 1, 100000);
    jsonRead(j, "offscreenMargin", offscreenMargin);
    offscreenMargin = std::clamp(offscreenMargin, 0.0f, 100000.0f);
    jsonRead(j, "hitCapsuleMinRadius", hitCapsuleMinRadius);
    hitCapsuleMinRadius = std::clamp(hitCapsuleMinRadius, 0.0f, 1.0f);
}

nlohmann::json AnimationSettings::write() const {
    return {{"poseLod", poseLod},
            {"lodDistances", {lodDistances[0], lodDistances[1], lodDistances[2]}},
            {"offscreenInterval", offscreenInterval},
            {"offscreenMargin", offscreenMargin},
            {"hitCapsuleMinRadius", hitCapsuleMinRadius}};
}

// ------------------------------------------------------------------ assets

AnimationAssets& AnimationAssets::instance() {
    static AnimationAssets assets;
    return assets;
}

namespace {

// The ways a clip file is read are assets of the same file (how much of it is in memory).
struct ClipsAll : AnimationClipSet {};
struct ClipsSampling : AnimationClipSet {};
struct ClipsProperties : AnimationClipSet {};
struct ClipsMetadata : AnimationClipSet {};

size_t clipBytes(const AnimationClipSet& set) {
    size_t bytes = sizeof(AnimationClipSet) + set.clips.capacity() * sizeof(AnimationClip);
    for (const AnimationClip& clip : set.clips) {
        bytes += clip.packed.channels.capacity() * sizeof(PackedKeys::Channel) + clip.packed.blocks.capacity() * sizeof(PackedKeys::Block) +
                 clip.packed.keys.capacity() * sizeof(uint16_t);
        bytes += clip.events.capacity() * sizeof(ClipEvent) + clip.markers.capacity() * sizeof(ClipMarker) +
                 clip.properties.capacity() * sizeof(PropertyTrack) + clip.tracks.capacity() * sizeof(AnimationTrack);
        for (const AnimationTrack& t : clip.tracks)
            bytes += t.translations.capacity() * sizeof(Vec3) + t.rotations.capacity() * sizeof(Quat) + t.scales.capacity() * sizeof(Vec3);
        for (const PropertyTrack& p : clip.properties)
            bytes += p.samples.capacity() * sizeof(float) + p.stepTimes.capacity() * sizeof(float) + p.stepValues.capacity() * sizeof(uint64_t);
    }
    return bytes;
}

template <class T>
void registerClips(AssetManager& manager, ClipLoad what) {
    AssetLoaderOptions options;
    options.importedExtension = ".anim";
    options.optional = true;  // a model without clips has no file
    options.label = "animation";
    if (what == ClipLoad::Sampling) options.kind = AssetType::Model;  // what a map preloads of its models
    manager.registerLoader<T>(
        [what](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<T> {
            auto set = std::make_shared<T>();
            return readClips(file, *set, what, error) ? set : nullptr;
        },
        [](const T& set) { return clipBytes(set); }, options);
}

AssetLoaderSet& animationLoaders() {
    static AssetLoaderSet set(
        [](AssetManager& manager) {
            AssetLoaderOptions skeleton;
            skeleton.importedExtension = ".skel";
            skeleton.kind = AssetType::Model;
            skeleton.optional = true;  // a model without bones has no file
            skeleton.label = "animation";
            manager.registerLoader<Skeleton>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<Skeleton> {
                    auto s = std::make_shared<Skeleton>();
                    return readSkeleton(file, *s, error) ? s : nullptr;
                },
                [](const Skeleton& s) { return sizeof(Skeleton) + s.bones.capacity() * sizeof(Bone); }, skeleton);
            registerClips<ClipsAll>(manager, ClipLoad::All);
            registerClips<ClipsSampling>(manager, ClipLoad::Sampling);
            registerClips<ClipsProperties>(manager, ClipLoad::Properties);
            registerClips<ClipsMetadata>(manager, ClipLoad::Metadata);
            AssetLoaderOptions tree;
            tree.kind = AssetType::Animation;
            tree.extension = ".blendtree";
            tree.optional = true;
            tree.label = "animation";
            manager.registerLoader<BlendTree>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<BlendTree> {
                    auto t = std::make_shared<BlendTree>();
                    return readBlendTree(file, *t, error) ? t : nullptr;
                },
                nullptr, tree);
            AssetLoaderOptions controller = tree;
            controller.extension = ".animator";
            manager.registerLoader<AnimatorController>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<AnimatorController> {
                    auto c = std::make_shared<AnimatorController>();
                    return readAnimatorController(file, *c, error) ? c : nullptr;
                },
                nullptr, controller);
        },
        [](AssetManager& manager) {
            manager.unregisterLoader<Skeleton>();
            manager.unregisterLoader<ClipsAll>();
            manager.unregisterLoader<ClipsSampling>();
            manager.unregisterLoader<ClipsProperties>();
            manager.unregisterLoader<ClipsMetadata>();
            manager.unregisterLoader<BlendTree>();
            manager.unregisterLoader<AnimatorController>();
        });
    return set;
}

template <class T>
std::shared_ptr<const T> loadedAsset(uint64_t id) {
    if (id == 0) return nullptr;
    animationLoaders().ensure();
    return AssetManager::instance().get<T>(id);
}

}  // namespace

void AnimationAssets::registerLoaders() { animationLoaders().ensure(); }
void AnimationAssets::unregisterLoaders() { animationLoaders().remove(); }

void AnimationAssets::clear() {
    AssetManager& manager = AssetManager::instance();
    manager.invalidateAll<Skeleton>(true);
    manager.invalidateAll<ClipsAll>(true);
    manager.invalidateAll<ClipsSampling>(true);
    manager.invalidateAll<ClipsProperties>(true);
    manager.invalidateAll<ClipsMetadata>(true);
    manager.invalidateAll<BlendTree>(true);
    manager.invalidateAll<AnimatorController>(true);
}

uint64_t AnimationAssets::generation() const {
    const AssetManager& manager = AssetManager::instance();
    // (each only grows, so their sum changes whenever one of them does)
    return 1 + manager.generation<Skeleton>() + manager.generation<ClipsAll>() + manager.generation<ClipsSampling>() + manager.generation<ClipsProperties>() +
           manager.generation<ClipsMetadata>() + manager.generation<BlendTree>() + manager.generation<AnimatorController>();
}

std::shared_ptr<const Skeleton> AnimationAssets::skeleton(uint64_t id) { return loadedAsset<Skeleton>(id); }

std::shared_ptr<const AnimationClipSet> AnimationAssets::clips(uint64_t id, ClipLoad what) {
    switch (what) {
        case ClipLoad::Metadata: return loadedAsset<ClipsMetadata>(id);
        case ClipLoad::Properties: return loadedAsset<ClipsProperties>(id);
        case ClipLoad::Sampling: return loadedAsset<ClipsSampling>(id);
        case ClipLoad::All:
        default: return loadedAsset<ClipsAll>(id);
    }
}

std::shared_ptr<const BlendTree> AnimationAssets::blendTree(uint64_t id) { return loadedAsset<BlendTree>(id); }

std::shared_ptr<const AnimatorController> AnimationAssets::controller(uint64_t id) { return loadedAsset<AnimatorController>(id); }

bool AnimationAssets::isClipFile(uint64_t asset) {
    const AssetDatabase* db = asset ? activeAssets() : nullptr;
    const AssetInfo* info = db ? db->find(asset) : nullptr;
    return info && info->type == AssetType::Animation && info->path.extension() == ".clip";
}

void AnimationAssets::poll() { AssetManager::instance().pollChanges(); }

// ------------------------------------------------------------------ explicit poses (editor)

PoseOverrides& PoseOverrides::instance() {
    static PoseOverrides overrides;
    return overrides;
}

void PoseOverrides::set(const World& world, EntityId entity, std::shared_ptr<const Skeleton> skeleton, const std::vector<BoneTransform>& local) {
    if (!skeleton) return remove(world, entity);
    Pose& p = poses_[&world][entity];
    p.skeleton = std::move(skeleton);
    localToModel(*p.skeleton, local, p.model);
    const size_t n = p.skeleton->bones.size();
    p.palette.resize(n * 12);
    for (size_t i = 0; i < n; ++i) {
        const Mat34 skin = p.model[i] * p.skeleton->bones[i].inverseBind;
        std::memcpy(&p.palette[i * 12], skin.m, sizeof(skin.m));
    }
    if (!posedBounds(*p.skeleton, p.model, p.boundsMin, p.boundsMax)) p.boundsMin = Vec3{-1, -1, -1}, p.boundsMax = Vec3{1, 2, 1};
}

void PoseOverrides::remove(const World& world, EntityId entity) {
    auto it = poses_.find(&world);
    if (it == poses_.end()) return;
    it->second.erase(entity);
    if (it->second.empty()) poses_.erase(it);
}

void PoseOverrides::clear(const World& world) { poses_.erase(&world); }

bool PoseOverrides::pose(const World& world, EntityId entity, SkinPose& out) const {
    auto w = poses_.find(&world);
    if (w == poses_.end()) return false;
    auto it = w->second.find(entity);
    if (it == w->second.end()) return false;
    out.matrices = it->second.palette.data();
    out.boneCount = static_cast<uint32_t>(it->second.skeleton->bones.size());
    out.boundsMin = it->second.boundsMin;
    out.boundsMax = it->second.boundsMax;
    return true;
}

bool PoseOverrides::boneMatrix(const World& world, EntityId entity, int bone, Mat34& out) const {
    auto w = poses_.find(&world);
    if (w == poses_.end()) return false;
    auto it = w->second.find(entity);
    if (it == w->second.end() || bone < 0 || static_cast<size_t>(bone) >= it->second.model.size()) return false;
    out = it->second.model[static_cast<size_t>(bone)];
    return true;
}

// ------------------------------------------------------------------ helpers shared by both systems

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
            auto set = assets.clips(tree->motions[i].model, ClipLoad::Metadata);
            const AnimationClip* clip = set ? (tree->motions[i].clip.empty() ? (set->clips.empty() ? nullptr : &set->clips.front())
                                                                            : set->find(tree->motions[i].clip))
                                            : nullptr;
            if (!clip) continue;
            length += w[i] * clip->duration / std::max(std::fabs(tree->motions[i].speed), 0.01f);
            used += w[i];
        }
        return used > 0.0f && length > 1e-3f ? length / used : 1.0f;
    }
    auto set = assets.clips(s.motion, ClipLoad::Metadata);
    const AnimationClip* clip = set ? (s.clip.empty() ? (set->clips.empty() ? nullptr : &set->clips.front()) : set->find(s.clip)) : nullptr;
    return clip && clip->duration > 1e-3f ? clip->duration : 1.0f;
}

int32_t registerAnimationEvent(World& world) {
    return world.events().registerType<AnimationEvent>(kAnimationEventName, {
                                                                                ME_FIELD(AnimationEvent, entity, UInt, None),
                                                                                ME_FIELD(AnimationEvent, nameHash, UInt, None),
                                                                                ME_FIELD(AnimationEvent, name, String, None),
                                                                                ME_FIELD(AnimationEvent, state, String, None),
                                                                                ME_FIELD(AnimationEvent, value, Float, None),
                                                                                ME_FIELD(AnimationEvent, text, String, None),
                                                                                ME_FIELD(AnimationEvent, clip, String, None),
                                                                            });
}

namespace {
void emitEvent(World& world, int32_t type, const AnimationEvent& ev) {
    if (type < 0) return;
    // the bus may have been re-registered by C# with its own description: same size required
    if (world.events().type(static_cast<uint32_t>(type)).layout.size != sizeof(AnimationEvent)) return;
    world.events().emit(static_cast<uint32_t>(type), &ev, "Animation");
}
}  // namespace

void emitAnimationEvent(World& world, int32_t type, EntityId entity, const AnimatorController& c, int state, int event) {
    const AnimatorStateDef& s = c.states[static_cast<size_t>(state)];
    const AnimatorEventDef& def = s.events[static_cast<size_t>(event)];
    AnimationEvent ev;
    ev.entity = entity;
    ev.nameHash = nameHash(def.name);
    std::strncpy(ev.name, def.name.c_str(), sizeof(ev.name) - 1);
    std::strncpy(ev.state, s.name.c_str(), sizeof(ev.state) - 1);
    emitEvent(world, type, ev);
}

void emitClipEvent(World& world, int32_t type, EntityId entity, const AnimationClip& clip, const ClipEvent& e, const char* state) {
    AnimationEvent ev;
    ev.entity = entity;
    ev.nameHash = e.nameHash;
    std::strncpy(ev.name, e.name.c_str(), sizeof(ev.name) - 1);
    if (state) std::strncpy(ev.state, state, sizeof(ev.state) - 1);
    ev.value = e.value;
    std::strncpy(ev.text, e.text.c_str(), sizeof(ev.text) - 1);
    std::strncpy(ev.clip, clip.name.c_str(), sizeof(ev.clip) - 1);
    emitEvent(world, type, ev);
}

namespace {

// A clip of a file: by name, or the first one when the name is empty (a .clip has one clip).
ClipRef resolveClip(uint64_t asset, std::string_view name, const Skeleton* skeleton, ClipLoad load) {
    ClipRef r;
    r.set = AnimationAssets::instance().clips(asset, load);
    if (r.set) r.clip = name.empty() ? (r.set->clips.empty() ? nullptr : &r.set->clips.front()) : r.set->find(name);
    if (r.clip && skeleton) r.map = mapTracks(*r.clip, *skeleton);
    return r;
}

void noteClips(Motion& m) {
    m.properties = m.events = false;
    auto note = [&](const ClipRef& r) {
        if (!r.clip) return;
        m.properties |= !r.clip->properties.empty();
        m.events |= !r.clip->events.empty();
    };
    note(m.single);
    for (const ClipRef& r : m.parts) note(r);
}

void bindTree(Motion& m, std::shared_ptr<const BlendTree> tree, const Skeleton* skeleton, ClipLoad load) {
    m.tree = std::move(tree);
    m.parts.clear();
    if (!m.tree) return;
    for (const BlendMotion& bm : m.tree->motions) {
        m.parts.push_back(resolveClip(bm.model, bm.clip, skeleton, load));
        if (!m.parts.back().clip)
            logWarn("animation: blend tree {}: no clip '{}' in {}", AssetDatabase::idToString(m.asset), bm.clip, AssetDatabase::idToString(bm.model));
    }
    noteClips(m);
}

// What an AnimationPlayer (or an animator state) plays: a blend tree, a clip of a file, or nothing.
Motion makeMotion(uint64_t clipsAsset, const char* clip, uint64_t mesh, const Skeleton* skeleton, ClipLoad load, bool warn = true) {
    Motion m;
    AnimationAssets& assets = AnimationAssets::instance();
    if (auto tree = assets.blendTree(clipsAsset)) {
        m.asset = clipsAsset;
        bindTree(m, std::move(tree), skeleton, load);
        m.loop = true;
        return m;
    }
    const uint64_t source = clipsAsset ? clipsAsset : mesh;
    if (!clip[0] && !assets.isClipFile(source)) return m;  // the bind pose
    m.asset = source;
    m.single = resolveClip(source, clip, skeleton, load);
    if (!m.single.clip && warn) {
        auto set = assets.clips(source, ClipLoad::Metadata);
        logWarn("animation: no clip '{}' in {} ({} clips there)", clip, AssetDatabase::idToString(source), set ? set->clips.size() : 0);
    }
    noteClips(m);
    return m;
}

// The same motion looked up again (a file changed): the time stays.
void refreshMotion(Motion& m, const Skeleton* skeleton, ClipLoad load) {
    if (!m.valid()) return;
    AnimationAssets& assets = AnimationAssets::instance();
    if (m.tree) {
        if (auto tree = assets.blendTree(m.asset)) bindTree(m, std::move(tree), skeleton, load);
        return;
    }
    const std::string name = m.single.clip->name;
    ClipRef r = resolveClip(m.asset, name, skeleton, load);
    if (!r.clip) r = resolveClip(m.asset, {}, skeleton, load);  // a renamed .clip
    if (r.clip) m.single = std::move(r);
    noteClips(m);
}

void remapBones(Motion& m, const Skeleton* skeleton) {
    auto one = [&](ClipRef& r) {
        if (r.clip) r.map = skeleton ? mapTracks(*r.clip, *skeleton) : std::vector<int>{};
    };
    one(m.single);
    for (ClipRef& r : m.parts) one(r);
}

bool loopOf(const Motion& m, uint32_t flags) {
    if (m.tree) return true;
    if (flags & kAnimationLoopFromClip) return m.single.clip && m.single.clip->loops();
    return (flags & kAnimationOnce) == 0;
}

// Blend tree weights at a point and the blended length of one cycle (seconds).
float treeCycle(Motion& m, float x, float y) {
    const BlendTree& tree = *m.tree;
    blendWeights(tree, x, y, m.weights);
    float cycle = 0.0f, used = 0.0f;
    for (size_t i = 0; i < m.parts.size() && i < m.weights.size(); ++i) {
        if (!m.parts[i].clip || m.weights[i] <= 0.0f) continue;
        cycle += m.weights[i] * m.parts[i].clip->duration / std::max(std::fabs(tree.motions[i].speed), 0.01f);
        used += m.weights[i];
    }
    return used > 0.0f && cycle > 1e-4f ? cycle / used : 0.0f;
}
// The same for an entity's parameters now.
float treeCycle(Motion& m, const AnimationParameters* params) {
    return treeCycle(m, params ? params->get(nameHash(m.tree->parameterX)) : 0.0f, params ? params->get(nameHash(m.tree->parameterY)) : 0.0f);
}
void treePoint(const Motion& m, const AnimationParameters* params, PlayedMotion& out) {
    if (!m.tree || !params) return;
    out.x = params->get(nameHash(m.tree->parameterX));
    out.y = params->get(nameHash(m.tree->parameterY));
}

// Moves a motion on by `step` seconds of its time (a tree: by the part of a cycle that is).
void advance(Motion& m, double step, const AnimationParameters* params) {
    if (m.single.clip) {
        m.time += step;
        if (!m.loop) m.time = std::clamp(m.time, 0.0, static_cast<double>(m.single.clip->duration));
        return;
    }
    if (m.tree) {
        const float cycle = treeCycle(m, params);
        if (cycle > 0.0f) m.time += step / cycle;
    }
}

// A tree part's clip time at the tree's phase.
double partTime(const Motion& m, size_t i, double phase) {
    const AnimationClip& clip = *m.parts[i].clip;
    const double p = m.tree->motions[i].speed < 0.0f ? -phase : phase;
    return p * clip.duration;
}

// The local pose of a motion at its time (bones; blend tree weights from the last advance()).
void sampleMotion(const Motion& m, const Skeleton& skeleton, std::vector<BoneTransform>& pose, std::vector<BoneTransform>& scratch) {
    if (m.single.clip) {
        sampleClip(*m.single.clip, m.single.map, skeleton, static_cast<float>(m.time), m.loop, pose);
        return;
    }
    pose.resize(skeleton.bones.size());
    float accumulated = 0.0f;
    const double phase = m.time - std::floor(m.time);
    for (size_t i = 0; m.tree && i < m.parts.size() && i < m.weights.size(); ++i) {
        const float w = m.weights[i];
        if (!m.parts[i].clip || w <= 1e-4f) continue;
        sampleClip(*m.parts[i].clip, m.parts[i].map, skeleton, static_cast<float>(partTime(m, i, phase)), true, accumulated > 0.0f ? scratch : pose);
        if (accumulated > 0.0f) {
            const float t = w / (accumulated + w);
            for (size_t b = 0; b < pose.size(); ++b) pose[b] = blend(pose[b], scratch[b], t);
        }
        accumulated += w;
    }
    if (accumulated <= 0.0f)
        for (size_t b = 0; b < pose.size(); ++b) pose[b] = skeleton.bones[b].rest;
}

// One single-clip motion at full weight: written in one pass when the entity's fields are bound.
bool writeDirect(World& world, Motion& m, EntityProperties& props, uint64_t frame) {
    if (!m.single.clip || !m.properties) return false;
    return props.writeDirect(world, *m.single.clip, props.slotsOf(m.single.set, *m.single.clip), static_cast<float>(m.time), m.loop, frame);
}

// The property tracks of a motion into an entity's mix.
void addProperties(Motion& m, float weight, EntityProperties& props) {
    if (!m.properties || weight <= 0.0f) return;
    if (m.single.clip) {
        props.add(*m.single.clip, props.slotsOf(m.single.set, *m.single.clip), static_cast<float>(m.time), m.loop, weight);
        return;
    }
    const double phase = m.time - std::floor(m.time);
    for (size_t i = 0; m.tree && i < m.parts.size() && i < m.weights.size(); ++i) {
        const ClipRef& r = m.parts[i];
        if (!r.clip || r.clip->properties.empty() || m.weights[i] <= 0.0f) continue;
        props.add(*r.clip, props.slotsOf(r.set, *r.clip), static_cast<float>(partTime(m, i, phase)), true, weight * m.weights[i]);
    }
}

// Events of one clip between two of its times (from excluded, to included; backwards when to < from).
template <class Emit>
void clipEvents(const AnimationClip& clip, bool loop, double from, double to, Emit&& emit) {
    const double d = clip.duration;
    if (clip.events.empty() || d <= 0.0 || from == to) return;
    const bool forward = to > from;
    if (!loop) {
        from = std::clamp(from, -1e-6, d);
        to = std::clamp(to, 0.0, d);
    }
    const double lo = std::min(from, to), hi = std::max(from, to);
    for (const ClipEvent& e : clip.events) {
        double k = loop ? std::ceil((lo - e.time) / d) : 0.0;
        const double last = loop ? std::floor((hi - e.time) / d) : 0.0;
        if (last - k >= kMaxEventCycles) k = last - (kMaxEventCycles - 1);
        for (; k <= last; k += 1.0) {
            const double at = e.time + k * d;
            if (forward ? (at > from && at <= to) : (at >= to && at < from)) emit(clip, e);
        }
    }
}

// Events of a motion between `from` and its time now, of its clips that weigh enough.
template <class Emit>
void motionEvents(Motion& m, float weight, Emit&& emit) {
    if (!m.valid()) return;
    if (!m.eventsStarted) {  // a motion that just started: events at its very start count
        m.eventsStarted = true;
        m.eventsAt = m.time - (m.time >= 0 ? 1e-6 : -1e-6);
    }
    const double from = m.eventsAt, to = m.time;
    if ((to - from) * (m.speed < 0.0f ? -1.0 : 1.0) < 0.0) return;  // time went back a little (interpolation): later
    m.eventsAt = to;
    if (!m.events) return;
    if (m.single.clip) {
        if (weight >= m.single.clip->eventWeight) clipEvents(*m.single.clip, m.loop, from, to, emit);
        return;
    }
    for (size_t i = 0; m.tree && i < m.parts.size() && i < m.weights.size(); ++i) {
        const ClipRef& r = m.parts[i];
        if (!r.clip || r.clip->events.empty() || weight * m.weights[i] < r.clip->eventWeight) continue;
        clipEvents(*r.clip, true, partTime(m, i, from), partTime(m, i, to), emit);
    }
}

// An animator state's motion at the machine's normalized time (cycles of the state).
void setStateTime(Motion& m, double normalized) {
    if (m.single.clip) m.time = normalized * m.single.clip->duration;
    else m.time = normalized;
}

}  // namespace

// ------------------------------------------------------------------ client

AnimationSystem::AnimationSystem(World& world, ClientHost* client) : world_(world), client_(client), eventType_(registerAnimationEvent(world)) {
    registry()[&world] = this;
    const ComponentRegistry& reg = world.registry();
    modelId_ = reg.idOf(kModelName);
    playerId_ = reg.idOf(kAnimationPlayerName);
    animatorId_ = reg.idOf(kAnimatorName);
    paramsId_ = reg.idOf(kAnimationParametersName);
    transformId_ = reg.idOf(kTransformName);
    layersId_ = reg.idOf(kAnimatorLayersName);
    ikId_ = reg.idOf(kAnimationIkName);
    aimId_ = reg.idOf(kAnimationAimName);
    footId_ = reg.idOf(kFootPlacementName);
    cameraId_ = reg.idOf(kCameraName);
    ragdollId_ = reg.idOf(kRagdollName);
    ragdollPartId_ = reg.idOf(kRagdollPartName);
    wheelId_ = reg.idOf(kVehicleWheelName);  // (package me.physics)
    attachmentId_ = reg.idOf(kAttachmentName);
    // parts of Transform a clip drives here are taken from the component, not interpolated
    if (client_)
        driven_ = [client = client_, transform = transformId_](EntityId e, ComponentId c, uint64_t mask) {
            if (c == transform) client->setTransformDriven(e, static_cast<uint8_t>(mask & 7));
        };
}

AnimationSystem::~AnimationSystem() {
    auto it = registry().find(&world_);
    if (it != registry().end() && it->second == this) registry().erase(it);
}

AnimationSystem* AnimationSystem::forWorld(const World& world) {
    auto it = registry().find(&world);
    return it == registry().end() ? nullptr : it->second;
}

template <class T>
const T* AnimationSystem::lookup(World& world, ComponentId c, EntityId e, DenseRef& ref) const {
    if (c == kInvalidComponent) return nullptr;
    const std::vector<EntityId>& dense = world.entitiesWith(c);
    const uint32_t stride = world.registry().get(c).stride;
    if (ref.index >= 0 && static_cast<size_t>(ref.index) < dense.size() && dense[static_cast<size_t>(ref.index)] == e)
        return reinterpret_cast<const T*>(static_cast<const uint8_t*>(world.denseData(c)) + static_cast<size_t>(ref.index) * stride);
    // known to be absent: look again when the pool changed size (and now and then, in case one came as another went)
    if (ref.index < 0 && ref.absentSize == dense.size() && ++ref.absentFrames < 64) return nullptr;
    ref.absentFrames = 0;
    ref.index = world.denseIndex(c, e);
    if (ref.index < 0) {
        ref.absentSize = dense.size();
        return nullptr;
    }
    return reinterpret_cast<const T*>(static_cast<const uint8_t*>(world.denseData(c)) + static_cast<size_t>(ref.index) * stride);
}

AnimationSystem::Instance& AnimationSystem::instanceAt(std::vector<uint32_t>& cache, size_t i, EntityId e) {
    uint32_t index = cache[i];
    if (index < instances_.size() && instances_[index].entity == e) return instances_[index];
    auto it = index_.find(e);
    if (it == index_.end()) {
        it = index_.emplace(e, static_cast<uint32_t>(instances_.size())).first;
        instances_.emplace_back();
        instances_.back().entity = e;
    }
    cache[i] = it->second;
    return instances_[it->second];
}

bool AnimationSystem::refreshModel(World& world, Instance& inst) {
    const Model* model = lookup<Model>(world, modelId_, inst.entity, inst.modelRef);
    const uint64_t mesh = model ? model->mesh : 0;
    if (mesh == inst.mesh && inst.generation == generation_) return inst.skeleton != nullptr;
    inst.mesh = mesh;
    std::shared_ptr<const Skeleton> skeleton = mesh ? AnimationAssets::instance().skeleton(mesh) : nullptr;
    if (skeleton && skeleton->bones.empty()) skeleton = nullptr;
    if (skeleton != inst.skeleton) {  // another model, or re-imported: the same motions on the new bones
        inst.skeleton = std::move(skeleton);
        remapBones(inst.current, inst.skeleton.get());
        remapBones(inst.previous, inst.skeleton.get());
        for (Motion& m : inst.stateMotions) remapBones(m, inst.skeleton.get());
        remapBones(inst.overlay.motion, inst.skeleton.get());
        remapBones(inst.overlay.from, inst.skeleton.get());
        inst.overlay.mask.clear();
        inst.overlay.regionClip = nullptr;
        for (Instance::Layer& l : inst.layers) {
            for (Motion& m : l.stateMotions) remapBones(m, inst.skeleton.get()), m.reference.clear();
            l.mask.clear();
            l.regionClip = nullptr;
        }
        inst.posed = false;
    }
    return inst.skeleton != nullptr;
}

void AnimationSystem::start(Instance& inst, const AnimationPlayer& player, double initialTime) {
    const float fade = inst.started ? player.fade : 0.0f;
    // the clip that played before (for an entry variant of the new one)
    const bool hadClip = inst.started && inst.current.valid() && inst.current.single.clip;
    const uint64_t beforeAsset = hadClip ? inst.current.asset : 0;
    const uint32_t beforeClip = hadClip ? inst.current.single.clip->nameHash : 0;
    if (inst.current.valid() && fade > 0.0f) {  // what was playing fades out (only if something was visible)
        inst.previous = std::move(inst.current);
        inst.fadeElapsed = 0.0f;
        inst.fadeDuration = fade;
        // bones: an inertialized transition from the pose on screen (fields and events still cross-fade)
        inst.inertialFade = !(player.flags & kAnimationCrossFade);
        if (inst.inertialFade) inst.inertialStart = true, inst.inertialDuration = fade;
    } else {
        inst.previous = Motion{};
        inst.fadeDuration = 0.0f;
        inst.inertialFade = false;
    }
    std::memcpy(inst.clipName, player.clip, sizeof(inst.clipName));
    inst.clipName[sizeof(inst.clipName) - 1] = 0;
    inst.clipsAsset = player.clips;
    inst.sequence = player.sequence;
    inst.started = true;
    inst.deferred = false;
    inst.warned = false;
    inst.current = makeMotion(player.clips, inst.clipName, inst.mesh, inst.skeleton.get(), ClipLoad::Sampling);
    inst.current.loop = loopOf(inst.current, player.flags);
    inst.current.speed = player.speed;
    inst.current.time = initialTime;
    if (initialTime > 0.05) inst.current.eventsStarted = true, inst.current.eventsAt = initialTime;  // joined late: no events from before
    inst.entryStart = false;
    if (hadClip && inst.current.single.clip && !(player.flags & kAnimationCrossFade))
        if (const ClipEntry* e = findEntry(*inst.current.single.clip, beforeAsset, beforeClip)) {
            inst.pendingEntry = *e;
            inst.entryStart = true;
            inst.inertialStart = false;
            inst.inertialFade = inst.previous.valid();  // the entry makes the transition: `previous` only fades fields
        }
}

void AnimationSystem::updatePlayer(World& world, Instance& inst, const AnimationPlayer& player, float dt) {
    const bool skinned = refreshModel(world, inst);
    if (inst.generation != generation_) {
        inst.generation = generation_;
        refreshMotion(inst.current, inst.skeleton.get(), ClipLoad::Sampling);
        refreshMotion(inst.previous, inst.skeleton.get(), ClipLoad::Sampling);
    }
    const AnimationParameters* params = lookup<AnimationParameters>(world, paramsId_, inst.entity, inst.paramsRef);
    const bool timed = client_ && inst.entity < kFirstLocalEntity && player.startTick != 0;
    const double tickRate = client_ ? std::max<uint32_t>(client_->tickRate(), 1) : 1;
    // A clip started with its own start time (an action's: kAnimationExplicitStart) plays on the time this client shows
    // the entity at (its own predicted entity: now; others: behind; ClientHost::viewTime); others on the interpolation time.
    const double renderTick = !timed ? 0.0
                              : (player.flags & kAnimationExplicitStart) ? static_cast<double>(client_->viewTime(inst.entity)) * tickRate / 1e6
                                                                          : client_->renderTick();
    const bool paused = (player.flags & kAnimationPaused) != 0;
    // the clip's time from its start tick, on this client's interpolation time
    const double elapsed = timed ? (renderTick - static_cast<double>(player.startTick)) / tickRate : 0.0;
    const double tickTime = player.startTime + (paused ? 0.0 : elapsed * player.speed);

    const bool changed = !inst.started || std::strncmp(inst.clipName, player.clip, sizeof(inst.clipName)) != 0 || inst.clipsAsset != player.clips ||
                         inst.sequence != player.sequence;
    if (changed) {
        if (timed && renderTick < static_cast<double>(player.startTick)) {  // starts when this client shows that tick
            if (!inst.started) {  // nothing played before: nothing to show until then
                inst.posed = false;
                return;
            }
            inst.deferred = true;
        } else {
            start(inst, player, timed ? std::max(0.0, tickTime) : 0.0);
            if (inst.current.tree && timed && elapsed > 0.0) {  // a late join: the tree's phase from the time since it started
                const float cycle = treeCycle(inst.current, params);
                if (cycle > 0.0f) inst.current.time = elapsed * player.speed / cycle;
            }
        }
    }
    if (!inst.current.valid() && !inst.previous.valid()) {
        if (!inst.properties.empty()) release(world, inst);
        inst.posed = false;  // the bind pose: the renderer draws the mesh as stored
        return;
    }

    // advance
    const float step = paused ? 0.0f : dt * player.speed;
    if (inst.current.valid()) {
        inst.current.loop = loopOf(inst.current, player.flags);
        if (inst.current.single.clip && timed && !inst.deferred) {
            inst.current.speed = player.speed;
            inst.current.time = inst.current.loop ? tickTime : std::clamp(tickTime, 0.0, static_cast<double>(inst.current.single.clip->duration));
        } else {
            advance(inst.current, inst.deferred ? dt * inst.current.speed * (paused ? 0.0f : 1.0f) : step, params);
        }
    }
    float w = 1.0f;
    if (inst.previous.valid()) {
        inst.fadeElapsed += paused ? 0.0f : dt;
        if (inst.fadeElapsed >= inst.fadeDuration) {
            inst.previous = Motion{};
        } else {
            advance(inst.previous, paused ? 0.0 : dt * inst.previous.speed, params);
            w = smooth(inst.fadeElapsed / inst.fadeDuration);
        }
    }
    if (inst.current.tree && !inst.current.single.clip) treeCycle(inst.current, params);  // weights for this frame

    // events (cosmetic here; a local entity has no server: all of them)
    const bool local = inst.entity >= kFirstLocalEntity || !client_;
    const EntityId e = inst.entity;
    auto emit = [&](const AnimationClip& clip, const ClipEvent& ev) {
        if (local || !ev.server) emitClipEvent(world, eventType_, e, clip, ev);
    };
    motionEvents(inst.current, inst.previous.valid() ? w : 1.0f, emit);
    if (inst.previous.valid()) motionEvents(inst.previous, 1.0f - w, emit);

    // bones: sampled in the pose pass at the end of update(), with every other entity's
    if (skinned && (inst.current.valid() || inst.previous.valid())) {
        inst.pose = Instance::Pose::Player;
        inst.poseDt = paused ? 0.0f : dt;
        inst.poseWeight = w;
    } else {
        inst.posed = false;
    }

    // fields
    if (inst.current.properties || inst.previous.properties || !inst.properties.idle())
        applyProperties(world, inst, inst.current.valid() ? &inst.current : nullptr, inst.previous.valid() ? w : 1.0f,
                        inst.previous.valid() ? &inst.previous : nullptr, 1.0f - w, params);
}

// An action's clip on an entity whose Animator plays (E14): laid over the machine's pose from the clip's start to the
// player's endTick (the action's end), fading in and out by the player's fade. The clip's time counts from the start
// the actions package wrote, on the time this client shows the entity at (its own predicted character: now).
void AnimationSystem::updateOverlay(World& world, Instance& inst, const AnimationPlayer& player, float dt) {
    Instance::Overlay& o = inst.overlay;
    refreshModel(world, inst);
    if (inst.generation != generation_) {  // updateAnimator refreshes the rest (it runs after this)
        refreshMotion(o.motion, inst.skeleton.get(), ClipLoad::Sampling);
        refreshMotion(o.from, inst.skeleton.get(), ClipLoad::Sampling);
    }
    const bool explicitClip = (player.flags & kAnimationExplicitStart) && (player.clip[0] || player.clips);
    const bool timed = client_ && inst.entity < kFirstLocalEntity && player.startTick != 0;
    const double tickRate = client_ ? std::max<uint32_t>(client_->tickRate(), 1) : 1;
    const double viewTick = timed ? static_cast<double>(client_->viewTime(inst.entity)) * tickRate / 1e6 : 0.0;
    const float fade = std::max(player.fade, 0.01f);

    const bool changed = explicitClip && (!o.known || std::strncmp(o.clip, player.clip, sizeof(o.clip)) != 0 || o.clips != player.clips ||
                                          o.sequence != player.sequence);
    if (changed && !(timed && viewTick < static_cast<double>(player.startTick))) {  // (a later start: when it is shown)
        if (o.motion.valid() && o.weight > 0.0f) {  // one action after another (a combo): cross-fade between their clips
            o.from = std::move(o.motion);
            o.fromElapsed = 0.0f;
            o.fromDuration = fade;
        } else {
            o.from = Motion{};
        }
        std::memcpy(o.clip, player.clip, sizeof(o.clip));
        o.clip[sizeof(o.clip) - 1] = 0;
        o.clips = player.clips;
        o.sequence = player.sequence;
        o.known = true;
        const uint32_t maskPreset = (player.flags & kAnimationMaskBits) >> kAnimationMaskShift;
        if (maskPreset != o.maskPreset) o.maskPreset = maskPreset, o.mask.clear();
        o.motion = makeMotion(player.clips, o.clip, inst.mesh, inst.skeleton.get(), ClipLoad::Sampling);
        o.motion.loop = false;
        o.motion.speed = player.speed;
        o.motion.time = 0.0;
    }
    bool playing = false;
    if (o.motion.valid()) {
        const double duration = o.motion.single.clip ? o.motion.single.clip->duration : 0.0;
        if (timed && o.motion.single.clip) {
            const double t = player.startTime + (viewTick - static_cast<double>(player.startTick)) / tickRate * player.speed;
            o.motion.time = std::clamp(t, 0.0, duration);
        } else {
            advance(o.motion, dt * player.speed, nullptr);
        }
        if (explicitClip && o.sequence == player.sequence) {
            if (player.endTick != 0 && timed) playing = viewTick < static_cast<double>(player.endTick);
            else playing = duration <= 0.0 || o.motion.time < duration;
        }
    }
    o.ramp = std::clamp(o.ramp + (playing ? dt : -dt) / fade, 0.0f, 1.0f);
    if (!playing && o.ramp <= 0.0f) o.motion = Motion{}, o.from = Motion{};
    o.weight = o.motion.valid() ? smooth(o.ramp) : 0.0f;
    o.fromWeight = 0.0f;
    if (o.from.valid()) {
        o.fromElapsed += dt;
        if (o.fromElapsed >= o.fromDuration) {
            o.from = Motion{};
        } else {
            advance(o.from, dt * o.from.speed, nullptr);
            o.fromWeight = 1.0f - smooth(o.fromElapsed / o.fromDuration);
        }
    }
    // cosmetic clip events (the action's own events come from package me.actions)
    if (o.weight > 0.0f) {
        const bool local = inst.entity >= kFirstLocalEntity || !client_;
        const EntityId e = inst.entity;
        motionEvents(o.motion, 1.0f, [&](const AnimationClip& clip, const ClipEvent& ev) {
            if (local || !ev.server) emitClipEvent(world, eventType_, e, clip, ev);
        });
    }
}

void AnimationSystem::applyProperties(World& world, Instance& inst, const Motion* a, float wa, const Motion* b, float wb, const AnimationParameters*) {
    EntityProperties& props = inst.properties;
    if (a && !b && wa >= 1.0f && writeDirect(world, const_cast<Motion&>(*a), props, frame_)) return;
    props.begin();
    if (a) addProperties(const_cast<Motion&>(*a), wa, props);
    if (b) addProperties(const_cast<Motion&>(*b), wb, props);
    PropertySide side;
    side.server = false;
    side.local = inst.entity >= kFirstLocalEntity || !client_;
    props.apply(world, inst.entity, side, tree_, frame_, driven_);
}

void AnimationSystem::release(World& world, Instance& inst) { inst.properties.release(world, driven_); }

// The bones of one entity: its motions sampled and blended (a player), then model space, the skinning palette
// and the bounds. Reads shared clips and skeletons and writes only the instance, so update() runs it for all
// entities side by side.
void AnimationSystem::poseInstance(Instance& inst) {
    if (inst.pose == Instance::Pose::Player) {
        const Skeleton& skeleton = *inst.skeleton;
        if (inst.current.valid()) {
            sampleMotion(inst.current, skeleton, inst.local, inst.scratch);
        } else {
            inst.local.resize(skeleton.bones.size());
            for (size_t i = 0; i < skeleton.bones.size(); ++i) inst.local[i] = skeleton.bones[i].rest;
        }
        if (inst.previous.valid() && !(inst.inertialFade && inst.current.valid())) {
            sampleMotion(inst.previous, skeleton, inst.blendFrom, inst.scratch);
            const float w = inst.poseWeight;
            for (size_t i = 0; i < inst.local.size(); ++i) inst.local[i] = blend(inst.blendFrom[i], inst.local[i], w);
        }
    } else if (inst.pose == Instance::Pose::Animator) {
        const Skeleton& skeleton = *inst.skeleton;
        const AnimatorController& c = *inst.controller;
        inst.blendFrom.resize(skeleton.bones.size());  // under the base: the rest pose
        for (size_t b = 0; b < inst.blendFrom.size(); ++b) inst.blendFrom[b] = skeleton.bones[b].rest;
        const Instance::PoseLayer& base = inst.poseLayers[0];
        sampleLayer(inst, LayerFrame{base.cur, base.next, base.w}, false, inst.blendFrom, inst.local);
        for (int l = 1; l < inst.poseLayerCount; ++l) {
            const Instance::PoseLayer& played = inst.poseLayers[l];
            if (played.weight <= 0.0f) continue;
            Instance::Layer& layer = inst.layers[static_cast<size_t>(l) - 1];
            if (layer.mask.size() != skeleton.bones.size()) layer.mask = resolveMask(c.layers[static_cast<size_t>(l) - 1].mask, skeleton);
            // no mask of its own: the region of the clip the layer plays (Animation Studio clip regions)
            const std::vector<float>* mask = &layer.mask;
            if (c.layers[static_cast<size_t>(l) - 1].mask.empty() && played.cur && played.cur->single.clip && played.cur->single.clip->hasRegion()) {
                if (layer.regionClip != played.cur->single.clip || layer.regionMask.size() != skeleton.bones.size()) {
                    layer.regionClip = played.cur->single.clip;
                    layer.regionMask = resolveMask(clipRegionMask(*layer.regionClip), skeleton);
                }
                mask = &layer.regionMask;
            }
            const bool additive = c.layers[static_cast<size_t>(l) - 1].blend == LayerBlend::Additive;
            sampleLayer(inst, LayerFrame{played.cur, played.next, played.w}, additive, inst.local, inst.layerPose);
            for (size_t b = 0; b < inst.local.size(); ++b) {
                const float w = played.weight * (*mask)[b];
                if (w <= 0.0f) continue;
                inst.local[b] = additive ? addPose(inst.local[b], inst.layerPose[b], w) : blend(inst.local[b], inst.layerPose[b], w);
            }
        }
        Instance::Overlay& o = inst.overlay;  // an action's clip over the machine (E14)
        if (o.weight > 0.0f && o.motion.valid()) {
            sampleMotion(o.motion, skeleton, inst.layerPose, inst.scratch);
            if (o.from.valid() && o.fromWeight > 0.0f) {
                sampleMotion(o.from, skeleton, inst.layerNext, inst.scratch);
                for (size_t b = 0; b < inst.layerPose.size(); ++b) inst.layerPose[b] = blend(inst.layerPose[b], inst.layerNext[b], o.fromWeight);
            }
            const bool masked = o.maskPreset >= 1 && o.maskPreset <= kAnimationMaskPresetCount;
            if (masked && o.mask.size() != skeleton.bones.size()) {
                BoneMask m;
                m.preset = kAnimationMaskPresets[o.maskPreset - 1];
                o.mask = resolveMask(m, skeleton);
            }
            const AnimationClip* overlayClip = o.motion.single.clip;
            const bool regional = !masked && overlayClip && overlayClip->hasRegion();
            if (regional && (o.regionClip != overlayClip || o.regionMask.size() != skeleton.bones.size())) {
                o.regionClip = overlayClip;
                o.regionMask = resolveMask(clipRegionMask(*overlayClip), skeleton);
            }
            for (size_t b = 0; b < inst.local.size() && b < inst.layerPose.size(); ++b) {
                const float w = masked ? o.weight * o.mask[b] : regional ? o.weight * o.regionMask[b] : o.weight;
                if (w > 0.0f) inst.local[b] = blend(inst.local[b], inst.layerPose[b], w);
            }
        }
    }
    if (!inst.ragdoll.empty()) {  // physics has the bones: no IK, no foot placement (but for limbs, below)
        const Skeleton& skeleton = *inst.skeleton;
        localToModel(skeleton, inst.local, inst.model);
        applyRagdollPose(skeleton, inst.ragdoll, inst.model);
        for (size_t b = 0; b < inst.local.size(); ++b) {
            const int parent = skeleton.bones[b].parent;
            inst.local[b] = decompose(parent < 0 ? inst.model[b] : inverse(inst.model[static_cast<size_t>(parent)]) * inst.model[b]);
        }
        inertialize(inst);
        applyWheelBones(skeleton, inst.wheels, inst.local, inst.model);
        if (inst.ragdollLimbs) {  // the rest of it stands and reaches as ever; what physics turns, IK does not
            const auto simulated = [&](int bone) {
                for (; bone >= 0; bone = skeleton.bones[static_cast<size_t>(bone)].parent)
                    for (const RagdollBonePose& p : inst.ragdoll)
                        if (p.bone == bone) return true;
                return false;
            };
            if (inst.foot.weight > 0.0f && !simulated(inst.foot.foot[0]) && !simulated(inst.foot.foot[1]))
                applyFootPlacement(skeleton, inst.local, inst.ikScratch, inst.model, inst.foot);
            for (IkGoalSolve& g : inst.ik)
                if (g.weight > 0.0f && simulated(g.bone)) g.weight = 0.0f;  // (gatherIk() sets it again every frame)
            solveIk(inst);
        }
        finishPose(inst);
        return;
    }
    inertialize(inst);
    applyWheelBones(*inst.skeleton, inst.wheels, inst.local, inst.model);
    if (inst.foot.weight > 0.0f) applyFootPlacement(*inst.skeleton, inst.local, inst.ikScratch, inst.model, inst.foot);
    solveIk(inst);
    finishPose(inst);
}

// An inertialized transition over the pose just made (before IK: IK targets are reached exactly), and the pose kept
// for the next one.
void AnimationSystem::inertialize(Instance& inst) {
    if (inst.entryStart) {
        inst.entryStart = false;
        inst.inertialStart = false;
        inst.inertial.stop();
        inst.entry.start(inst.pendingEntry, *inst.skeleton);
        inst.entry.apply(inst.local, 0.0f);
    } else if (inst.inertialStart) {
        inst.entry.stop();
        inst.inertialStart = false;
        const bool shownLast = inst.shownFrame + 1 == frame_;
        if (shownLast) {
            const bool before = inst.shownBefore.size() == inst.shown.size();
            static const std::vector<BoneTransform> none;
            inst.inertial.start(inst.shown, before ? inst.shownBefore : none, inst.shownDt, inst.local, inst.inertialDuration);
        }
        inst.inertial.apply(inst.local, 0.0f);
    } else {
        inst.inertial.apply(inst.local, inst.poseDt);
        inst.entry.apply(inst.local, inst.poseDt);
    }
    inst.shownBefore.swap(inst.shown);
    inst.shown = inst.local;
    inst.shownDt = inst.poseDt;
    inst.shownFrame = frame_;
}

void AnimationSystem::gatherIk(World& world, Instance& inst, float dt) {
    inst.aimCount = 0;
    const Skeleton* skeleton = inst.skeleton.get();
    const AnimationAim* aim = skeleton ? lookup<AnimationAim>(world, aimId_, inst.entity, inst.aimRef) : nullptr;
    if (aim && (aim->pitch != 0.0f || aim->yaw != 0.0f)) {
        for (int i = 0; i < AnimationAim::kBones; ++i) {
            if (!aim->bones()[i]) continue;
            const int b = skeleton->findHash(aim->bones()[i]);
            if (b < 0) continue;
            inst.aimBones[inst.aimCount] = b;
            inst.aimWeights[inst.aimCount++] = aim->weights()[i];
        }
        inst.aimPitch = aim->pitch;
        inst.aimYaw = aim->yaw;
    }
    const AnimationIk* ik = skeleton ? lookup<AnimationIk>(world, ikId_, inst.entity, inst.ikRef) : nullptr;
    bool any = ik != nullptr;
    for (float w : inst.ikWeight) any |= w > 0.0f;
    const bool feet = skeleton && (inst.footWeight > 0.0f || lookup<FootPlacement>(world, footId_, inst.entity, inst.footRef));
    if (!any && !feet) return;
    // the world -> the model's space: the entity as this client shows it (interpolated, predicted)
    Transform t;
    const bool placed = placement(world, inst.entity, t);
    if (feet) gatherFeet(world, inst, t, placed, dt);
    if (!any) return;
    const Quat inverse = conjugate(normalize(t.rotation));
    auto toModel = [&](Vec3 p) {
        const Vec3 v = rotate(inverse, p - t.position);
        return Vec3{t.scale.x != 0.0f ? v.x / t.scale.x : v.x, t.scale.y != 0.0f ? v.y / t.scale.y : v.y, t.scale.z != 0.0f ? v.z / t.scale.z : v.z};
    };
    const float fade = ik ? ik->fade : 0.15f;
    const float step = fade > 0.0f ? dt / fade : 1.0f;
    for (int i = 0; i < AnimationIk::kGoals; ++i) {
        IkGoalSolve& g = inst.ik[i];
        float want = 0.0f;
        if (ik && placed) {
            const AnimationIkGoal& c = ik->goal(i);
            const int bone = c.bone && c.solver != kAnimationIkOff ? skeleton->findHash(c.bone) : -1;
            if (bone >= 0) {
                g.solver = c.solver;
                g.bone = bone;
                g.chain = static_cast<int>(c.chain);
                g.hasPole = (c.flags & kAnimationIkPole) != 0;
                g.target = toModel(c.target);
                g.pole = toModel(c.pole);
                g.axis = lengthSq(c.axis) > 1e-12f ? c.axis : Vec3{0, 1, 0};
                want = std::clamp(c.weight, 0.0f, 1.0f);
            }
        }
        float& w = inst.ikWeight[i];
        w = w < want ? std::min(want, w + step) : std::max(want, w - step);
        g.weight = smooth(w);
    }
}

void AnimationSystem::findRagdolls(World& world) {
    ragdolls_.clear();
    if (ragdollPartId_ == kInvalidComponent) return;
    for (EntityId e : world.entitiesWith(ragdollPartId_)) {
        const auto* part = static_cast<const RagdollPart*>(world.get(ragdollPartId_, e));
        ShownPart shown{part->bone, part->axis, part->limb != 0, {}};
        if (part->bone && placement(world, e, shown.at)) ragdolls_[part->owner].push_back(shown);
    }
}

void AnimationSystem::findWheels(World& world) {
    wheels_.clear();
    if (wheelId_ == kInvalidComponent) return;
    for (EntityId e : world.entitiesWith(wheelId_)) {
        const auto* wheel = static_cast<const VehicleWheel*>(world.get(wheelId_, e));
        if (!wheel->bone[0]) continue;
        EntityId vehicle = wheel->vehicle;
        if (vehicle == kInvalidEntity && attachmentId_ != kInvalidComponent)
            if (const auto* attached = static_cast<const Attachment*>(world.get(attachmentId_, e))) vehicle = attached->parent;
        if (vehicle == kInvalidEntity) continue;
        auto it = wheels_.empty() || wheels_.back().vehicle != vehicle
                      ? std::find_if(wheels_.begin(), wheels_.end(), [&](const WheelBones& w) { return w.vehicle == vehicle; })
                      : std::prev(wheels_.end());  // (the wheels of a vehicle are mostly side by side)
        if (it == wheels_.end()) it = wheels_.insert(wheels_.end(), WheelBones{vehicle, {}});
        it->wheels.push_back({nameHash(std::string_view(wheel->bone, strnlen(wheel->bone, sizeof(wheel->bone)))), {-1, wheel->lift, wheel->steerAngle, wheel->spin}});
    }
}

bool AnimationSystem::gatherWheels(World& world, Instance& inst) {
    static thread_local std::vector<WheelBonePose> before;
    before.swap(inst.wheels);
    inst.wheels.clear();
    if (wheels_.empty() || !inst.skeleton) return !before.empty();
    const auto it = std::find_if(wheels_.begin(), wheels_.end(), [&](const WheelBones& w) { return w.vehicle == inst.entity; });
    if (it == wheels_.end()) return !before.empty();
    Transform at;
    const float scale = placement(world, inst.entity, at) && at.scale.y != 0.0f ? at.scale.y : 1.0f;
    for (const auto& [hash, pose] : it->wheels)
        if (const int bone = inst.skeleton->findHash(hash); bone >= 0) inst.wheels.push_back({bone, pose.lift / scale, pose.steer, pose.spin});
    if (!inst.wheels.empty() && inst.pose == Instance::Pose::None) inst.pose = Instance::Pose::Player, inst.poseWeight = 1.0f;  // nothing plays
    return inst.wheels != before;
}

// An instance whose entity is a ragdoll now: posed from the bodies, also when nothing plays. A short blend into it (the
// bodies start where the server had the bones), `Ragdoll::fade` back to the animation.
void AnimationSystem::gatherRagdoll(World& world, Instance& inst, float dt) {
    const size_t had = inst.ragdoll.size();
    const uint32_t bones = inst.ragdollBones;
    const bool limbs = inst.ragdollLimbs;
    inst.ragdoll.clear();
    inst.ragdollBones = 0;
    inst.ragdollLimbs = false;
    const auto it = ragdolls_.empty() ? ragdolls_.end() : ragdolls_.find(inst.entity);
    Transform at;
    if (it != ragdolls_.end() && inst.skeleton && placement(world, inst.entity, at)) {
        for (const ShownPart& part : it->second)
            if (const int bone = inst.skeleton->findHash(part.bone); bone >= 0) {
                inst.ragdoll.push_back(ragdollBonePose(bone, part.axis, part.at, at));
                inst.ragdoll.back().turnOnly = part.limb;
                inst.ragdollLimbs |= part.limb;
                inst.ragdollBones += part.bone;
            }
        if (const auto* settings = ragdollId_ != kInvalidComponent ? static_cast<const Ragdoll*>(world.get(ragdollId_, inst.entity)) : nullptr)
            inst.ragdollFade = std::max(settings->fade, 0.0f);
    }
    const bool now = !inst.ragdoll.empty();
    if (now) {
        if (inst.pose == Instance::Pose::None) inst.pose = Instance::Pose::Player, inst.poseWeight = 1.0f;
        inst.poseDt = dt;  // (a paused clip does not stop the bodies)
    }
    if ((inst.ragdollBones != bones || inst.ragdollLimbs != limbs) && inst.pose != Instance::Pose::None) {
        inst.inertialStart = true;
        inst.inertialDuration = now && inst.ragdoll.size() >= had ? 0.1f : inst.ragdollFade;  // (less of it: a limb goes back to the animation)
        inst.entryStart = false;
    }
}

bool AnimationSystem::placement(World& world, EntityId e, Transform& out) const {
    if (client_ && client_->sampleTransform(e, out)) return true;
    if (transformId_ == kInvalidComponent) return false;
    const auto* stored = static_cast<const Transform*>(world.get(transformId_, e));
    if (!stored) return false;
    out = *stored;
    return true;
}

// Foot placement: a ray down under each foot (where last frame's pose put it), the ground it finds smoothed over
// frames; poseInstance() bends the legs.
void AnimationSystem::gatherFeet(World& world, Instance& inst, const Transform& t, bool placed, float dt) {
    const Skeleton& skeleton = *inst.skeleton;
    const FootPlacement* fp = lookup<FootPlacement>(world, footId_, inst.entity, inst.footRef);
    if (fp && (inst.footSkeleton != &skeleton || inst.footHashes[0] != fp->leftFoot || inst.footHashes[1] != fp->rightFoot)) {
        inst.footSkeleton = &skeleton;
        inst.footHashes[0] = fp->leftFoot;
        inst.footHashes[1] = fp->rightFoot;
        inst.footLegs = findFootBones(skeleton, fp->leftFoot, fp->rightFoot, inst.foot);
        if (!inst.footLegs && !inst.warned)
            logWarn("animation: FootPlacement on entity {}: the model has no two-bone legs (set the humanoid profile or name the feet)", inst.entity);
    }
    if (!inst.footLegs || inst.footSkeleton != &skeleton) {
        inst.footWeight = inst.foot.weight = 0.0f;
        return;
    }
    const float speed = fp ? std::max(fp->speed, 0.1f) : 14.0f;
    const float up = fp ? std::max(fp->stepUp, 0.0f) : 0.0f, down = fp ? std::max(fp->stepDown, 0.0f) : 0.0f;
    FootGround ground[2];
    const PhysicsWorld* physics = client_ ? client_->hostPhysics() : nullptr;
    if (fp && placed && physics && inst.model.size() == skeleton.bones.size()) {
        const Quat q = normalize(t.rotation), inverse = conjugate(q);
        const float sy = t.scale.y != 0.0f ? t.scale.y : 1.0f;
        for (int i = 0; i < 2; ++i) {
            const Vec3 foot = inst.model[static_cast<size_t>(inst.foot.foot[i])].translation();
            const Vec3 from{foot.x, up / sy, foot.z};  // above the character's ground, under the foot
            const WorldPosition origin = t.position + rotate(q, Vec3{from.x * t.scale.x, from.y * t.scale.y, from.z * t.scale.z});
            RaycastHit hit;
            if (!physics->raycast(origin, rotate(q, Vec3{0, -1, 0}), up + down, hit, inst.entity, fp->layers)) continue;
            const Vec3 v = rotate(inverse, hit.point - t.position);
            ground[i].hit = true;
            ground[i].point = {t.scale.x != 0.0f ? v.x / t.scale.x : v.x, v.y / sy, t.scale.z != 0.0f ? v.z / t.scale.z : v.z};
            ground[i].normal = rotate(inverse, hit.normal);
        }
    }
    stepFootPlacement(inst.foot, ground, up / (t.scale.y != 0.0f ? t.scale.y : 1.0f), down / (t.scale.y != 0.0f ? t.scale.y : 1.0f), speed, dt);
    const float want = fp && placed ? std::clamp(fp->weight, 0.0f, 1.0f) : 0.0f;
    inst.footWeight += (want - inst.footWeight) * (1.0f - std::exp(-speed * std::max(dt, 0.0f)));
    if (want == 0.0f && inst.footWeight < 1e-3f) inst.footWeight = 0.0f;
    inst.foot.weight = inst.footWeight;
    inst.foot.align = fp ? (fp->flags & kFootPlacementAlign) != 0 : inst.foot.align;
    if (fp) inst.foot.maxSlope = std::clamp(fp->maxSlope, 0.0f, 89.0f) * 0.01745329f;
}

void AnimationSystem::viewed(const SkinPoseView* views, size_t count) {
    // a picture's free views replace the ones of earlier frames; a camera's replaces its own
    for (size_t i = 0; i < count; ++i) {
        const EntityId camera = views[i].camera;
        std::erase_if(drawn_, [&](const DrawnView& d) { return d.view.camera == camera && (camera != kInvalidEntity || d.frame != frame_); });
        drawn_.push_back({views[i], frame_});
    }
}

// What this frame's cameras see. Every Camera entity counts, where it is now: the renderer may draw through any of them
// next. How wide each one's picture is comes from the last time it was drawn.
void AnimationSystem::findViews(World& world) {
    views_.clear();
    if (!settings_.poseLod) return;
    constexpr uint64_t kKept = 8;  // frames a view that is no longer drawn counts (a renderer may skip some)
    std::erase_if(drawn_, [&](const DrawnView& d) { return d.frame + kKept < frame_; });
    float widest = 0.0f;
    for (const DrawnView& d : drawn_) {
        widest = std::max(widest, d.view.aspect);
        if (d.view.camera != kInvalidEntity) continue;
        views_.push_back(d.view.orthographicSize > 0.0f ? PoseFrustum::ortho(d.view.position, d.view.rotation, d.view.orthographicSize, d.view.aspect)
                                                        : PoseFrustum::perspective(d.view.position, d.view.rotation, d.view.fovY, d.view.aspect));
    }
    if (widest <= 0.0f) widest = 2.4f;  // nothing drawn yet: as wide as screens get
    if (cameraId_ == kInvalidComponent) return;
    for (EntityId e : world.entitiesWith(cameraId_)) {
        Transform t;
        if (!placement(world, e, t)) continue;
        const auto& c = *static_cast<const Camera*>(world.get(cameraId_, e));
        float aspect = widest;
        for (const DrawnView& d : drawn_)
            if (d.view.camera == e) aspect = d.view.aspect;
        views_.push_back(c.projection == static_cast<uint32_t>(CameraProjection::Orthographic)
                             ? PoseFrustum::ortho(t.position, t.rotation, c.orthographicSize, aspect)
                             : PoseFrustum::perspective(t.position, t.rotation, c.fieldOfView * 0.01745329f, aspect));
    }
}

// Whether a posed model may be in a picture (its last bounds, with the margin of the settings).
bool AnimationSystem::inView(const Instance& inst, const Transform& t) const {
    const Vec3 middle = (inst.boundsMin + inst.boundsMax) * 0.5f, half = (inst.boundsMax - inst.boundsMin) * 0.5f;
    const float scale = std::max({std::fabs(t.scale.x), std::fabs(t.scale.y), std::fabs(t.scale.z)});
    const WorldPosition center = t.position + rotate(normalize(t.rotation), Vec3{middle.x * t.scale.x, middle.y * t.scale.y, middle.z * t.scale.z});
    const float radius = std::sqrt(lengthSq(half)) * scale + settings_.offscreenMargin;
    for (const PoseFrustum& v : views_)
        if (v.sees(center, radius)) return true;
    return false;
}

// Pose update LOD: a model far from every camera, or outside all their views, gets new bones only every few frames (the
// time its clips run on is counted every frame). A transition that starts, a model not posed yet and one that comes into
// view pose at once.
bool AnimationSystem::lodDue(World& world, Instance& inst, float dt) {
    Transform t;
    bool placed = false, seen = true;
    if (!settings_.poseLod || views_.empty() || !inst.posed || inst.palette.empty() || inst.inertialStart || inst.entryStart) {
        inst.lodWait = 0;
        inst.offscreen = false;
    } else if (inst.lodWait > 0 && !(inst.offscreen && (placed = placement(world, inst.entity, t)) && inView(inst, t))) {
        --inst.lodWait;
        inst.lodDt += dt;
        inst.lodPoseDt += inst.poseDt;
        inst.shownFrame = frame_;  // the pose on screen is still the last one made
        return false;
    } else {
        float nearest = 0.0f;
        if (placed || (placed = placement(world, inst.entity, t))) {
            nearest = 1e30f;
            for (const PoseFrustum& v : views_) nearest = std::min(nearest, lengthSq(v.position - t.position));
            nearest = std::sqrt(nearest);
            seen = settings_.offscreenInterval <= 1 || inView(inst, t);
        }
        inst.offscreen = !seen;
        const unsigned interval = settings_.poseInterval(nearest) * (seen ? 1u : static_cast<unsigned>(settings_.offscreenInterval));
        // entities spread over the frames of their interval, so a crowd is not posed all in one frame
        inst.lodWait = interval > 1 ? (interval - 1) - static_cast<uint32_t>((inst.entity + frame_) % interval) % interval : 0;
    }
    inst.poseDt += inst.lodPoseDt;
    inst.lodPoseDt = 0.0f;
    inst.lodDt = 0.0f;
    return true;
}

bool AnimationSystem::hitCapsules(EntityId entity, std::vector<PlacedCapsule>& out) {
    out.clear();
    auto it = index_.find(entity);
    if (it == index_.end() || !instances_[it->second].posed || !instances_[it->second].skeleton) return false;
    const Instance& inst = instances_[it->second];
    BoneShape& shape = shapes_[inst.mesh];
    if (shape.skeleton != inst.skeleton) {
        shape.skeleton = inst.skeleton;
        shape.capsules = anim::hitCapsules(*inst.skeleton, settings_.hitCapsuleMinRadius);
    }
    Transform t;
    if (!placement(world_, entity, t)) return false;
    placeCapsules(shape.capsules, inst.model, t.position, t.rotation, t.scale, out);
    return true;
}

void AnimationSystem::solveIk(Instance& inst) {
    const Skeleton& skeleton = *inst.skeleton;
    if (inst.aimCount > 0) applyAimPose(skeleton, inst.local, inst.model, inst.aimBones, inst.aimWeights, inst.aimCount, inst.aimPitch, inst.aimYaw);
    for (const IkGoalSolve& g : inst.ik)
        if (g.weight > 0.0f) applyIkGoal(skeleton, inst.local, inst.ikScratch, inst.model, g);
}

void AnimationSystem::update(World& world, float dt) {
    ME_PROFILE_SCOPE("Animation");
    ++frame_;
    AnimationAssets& assets = AnimationAssets::instance();
    assets.poll();
    generation_ = assets.generation();
    tree_.invalidate();
    findViews(world);

    findRagdolls(world);
    findWheels(world);

    if (playerId_ != kInvalidComponent) {
        const std::vector<EntityId>& players = world.entitiesWith(playerId_);
        playerSlots_.resize(players.size(), kNoSlot);
        const uint32_t stride = world.registry().get(playerId_).stride;
        for (size_t i = 0; i < players.size(); ++i) {
            const EntityId e = players[i];
            Instance& inst = instanceAt(playerSlots_, i, e);
            inst.seen = frame_;
            const Animator* animator = lookup<Animator>(world, animatorId_, e, inst.animatorRef);
            const auto* player = reinterpret_cast<const AnimationPlayer*>(static_cast<const uint8_t*>(world.denseData(playerId_)) + i * stride);
            if (animator && animator->controller) {  // the animator plays (below); an action's clip over it
                if ((player->flags & kAnimationExplicitStart) || inst.overlay.motion.valid()) updateOverlay(world, inst, *player, dt);
                continue;
            }
            inst.pose = Instance::Pose::None;
            updatePlayer(world, inst, *player, dt);
            gatherRagdoll(world, inst, dt);
            gatherWheels(world, inst);
            if (inst.pose != Instance::Pose::None) {
                const float stepped = dt + inst.lodDt;
                if (!lodDue(world, inst, dt)) continue;
                gatherIk(world, inst, stepped);
                poseQueue_.push_back(static_cast<uint32_t>(&inst - instances_.data()));
            }
        }
    }
    if (animatorId_ != kInvalidComponent) {
        const std::vector<EntityId>& animators = world.entitiesWith(animatorId_);
        animatorSlots_.resize(animators.size(), kNoSlot);
        const uint32_t stride = world.registry().get(animatorId_).stride;
        for (size_t i = 0; i < animators.size(); ++i) {
            const auto* animator = reinterpret_cast<const Animator*>(static_cast<const uint8_t*>(world.denseData(animatorId_)) + i * stride);
            if (!animator->controller) continue;  // an AnimationPlayer may play (above)
            Instance& inst = instanceAt(animatorSlots_, i, animators[i]);
            inst.seen = frame_;
            refreshModel(world, inst);
            inst.pose = Instance::Pose::None;
            inst.posed = updateAnimator(world, inst, *animator, dt);
            if (inst.posed && inst.skeleton) {
                inst.pose = Instance::Pose::Animator;
                gatherRagdoll(world, inst, dt);
                gatherWheels(world, inst);
                const float stepped = dt + inst.lodDt;
                if (!lodDue(world, inst, dt)) continue;
                gatherIk(world, inst, stepped);
                poseQueue_.push_back(static_cast<uint32_t>(&inst - instances_.data()));
            } else {
                inst.posed = false;
            }
        }
    }
    // Vehicles that play nothing: the rest pose with their wheels, made again only when these move.
    wheelSlots_.resize(wheels_.size(), kNoSlot);
    for (size_t i = 0; i < wheels_.size(); ++i) {
        const EntityId e = wheels_[i].vehicle;
        if (!world.alive(e)) continue;
        Instance& inst = instanceAt(wheelSlots_, i, e);
        if (inst.seen == frame_) continue;  // it plays something (above)
        inst.seen = frame_;
        const bool fresh = inst.generation != generation_ || inst.pose != Instance::Pose::Player || !inst.posed;
        if (!refreshModel(world, inst)) {
            inst.pose = Instance::Pose::None;
            continue;
        }
        inst.generation = generation_;
        inst.pose = Instance::Pose::Player;
        inst.poseDt = dt;
        inst.wheelsMoved |= gatherWheels(world, inst) || fresh;
        if (inst.wheelsMoved && lodDue(world, inst, dt)) inst.wheelsMoved = false, poseQueue_.push_back(static_cast<uint32_t>(&inst - instances_.data()));
    }
    // The pose pass: an entity's bones depend on nothing but the entity, so all of them are made side by side
    // (fixed chunks: the result does not depend on how many threads there are).
    posedLast_ = poseQueue_.size();
    if (!poseQueue_.empty()) {
        ME_PROFILE_SCOPE("Animation: poses");
        JobSystem::instance().parallelFor(poseQueue_.size(), 16, [this](size_t begin, size_t end, unsigned) {
            for (size_t i = begin; i < end; ++i) poseInstance(instances_[poseQueue_[i]]);
        });
        poseQueue_.clear();
    }
    // entities that lost their player / animator (or were destroyed)
    for (size_t i = instances_.size(); i-- > 0;)
        if (instances_[i].seen != frame_) {
            if (!instances_[i].properties.idle()) release(world, instances_[i]);  // a destroyed entity's fields are not written
            removeInstance(i);
        }
}

void AnimationSystem::removeInstance(size_t index) {
    index_.erase(instances_[index].entity);
    if (index + 1 != instances_.size()) {
        instances_[index] = std::move(instances_.back());
        index_[instances_[index].entity] = static_cast<uint32_t>(index);
    }
    instances_.pop_back();
}

void AnimationSystem::finishPose(Instance& inst) {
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
        if (!inst.warned) logWarn("animation: model {} has no bone bounds: re-import it", AssetDatabase::idToString(inst.mesh));
        inst.warned = true;
    }
}

Motion& AnimationSystem::stateMotion(Instance& inst, int layer, int state) {
    const AnimatorController& c = inst.controller->layerMachine(layer);
    std::vector<Motion>& motions = layer == 0 ? inst.stateMotions : inst.layers[static_cast<size_t>(layer) - 1].stateMotions;
    if (motions.size() != c.states.size()) motions.assign(c.states.size(), Motion{});
    Motion& m = motions[static_cast<size_t>(state)];
    if (m.valid() || m.asset == ~uint64_t{0}) return m;
    const AnimatorStateDef& s = c.states[static_cast<size_t>(state)];
    m = makeMotion(s.motion, s.clip.c_str(), inst.mesh, inst.skeleton.get(), ClipLoad::Sampling, false);
    if (!m.valid() && !s.clip.empty()) m = makeMotion(s.motion ? s.motion : inst.mesh, s.clip.c_str(), inst.mesh, inst.skeleton.get(), ClipLoad::Sampling);
    if (!m.valid() && s.clip.empty()) {  // a model state without a clip name: its first clip
        const uint64_t source = s.motion ? s.motion : inst.mesh;
        if (auto set = AnimationAssets::instance().clips(source, ClipLoad::Metadata); set && !set->clips.empty())
            m = makeMotion(source, set->clips.front().name.c_str(), inst.mesh, inst.skeleton.get(), ClipLoad::Sampling);
    }
    m.loop = s.loop;
    if (!m.valid()) m.asset = ~uint64_t{0};  // nothing to play: do not look it up every frame
    return m;
}

bool AnimationSystem::stepLayer(World& world, Instance& inst, int layer, uint32_t state, uint32_t sequence, uint32_t startTick, float speed,
                                float dt, const AnimationParameters* params, bool local, float weight, LayerFrame& out) {
    const AnimatorController& c = inst.controller->layerMachine(layer);
    if (c.states.empty()) return false;
    MachineState& machine = layer == 0 ? inst.machine : inst.layers[static_cast<size_t>(layer) - 1].machine;
    uint32_t& seenSequence = layer == 0 ? inst.seenSequence : inst.layers[static_cast<size_t>(layer) - 1].seenSequence;
    const bool timed = !local && startTick != 0;
    const double renderTick = timed ? client_->renderTick() : 0.0;
    if (!local && sequence != seenSequence && (!timed || machine.state < 0 || renderTick >= startTick)) {
        seenSequence = sequence;
        const int target = c.findStateHash(state);
        if (target >= 0) {
            if (machine.state < 0) {  // first seen (a late join): at the phase the server is in
                machine.state = target;
                machine.next = -1;
                const double elapsed = timed ? (renderTick - static_cast<double>(startTick)) / std::max<uint32_t>(client_->tickRate(), 1) : 0.0;
                machine.time = static_cast<float>(std::max(0.0, elapsed) * speed * c.states[static_cast<size_t>(target)].speed / animatorStateLength(c, target, params));
            } else {
                enterState(c, machine, target);
            }
            stateMotion(inst, layer, target).eventsStarted = false;
        }
    }
    if (!local && machine.state < 0 && state == 0) return false;  // the server has not started it yet
    MachineStep step;
    const int before = machine.state, beforeNext = machine.next;
    stepMachine(c, params, machine, dt * speed, [&](int s) { return animatorStateLength(c, s, params); }, local, step);
    // gameplay (server) events only where no server runs the machine: a client's own predicted character runs its
    // machine here too, but its gameplay events still happen on the server
    const bool allEvents = inst.entity >= kFirstLocalEntity || !client_;
    if (weight > 0.0f)
        for (const MachineStep::Event& ev : step.events)  // cosmetic events here; a local machine has no server: all of them
            if (allEvents || !c.states[static_cast<size_t>(ev.state)].events[static_cast<size_t>(ev.event)].server)
                emitAnimationEvent(world, eventType_, inst.entity, c, ev.state, ev.event);

    const MachineState& m = machine;
    if (m.state < 0) return false;
    if (m.state != before && m.state != beforeNext) stateMotion(inst, layer, m.state).eventsStarted = false;
    if (m.next >= 0 && m.next != beforeNext) stateMotion(inst, layer, m.next).eventsStarted = false;
    Motion& cur = stateMotion(inst, layer, m.state);
    setStateTime(cur, m.time);
    if (cur.tree) treeCycle(cur, params);
    out = LayerFrame{&cur, nullptr, 0.0f};
    if (m.next >= 0 && m.fadeDuration > 0.0f) {
        out.next = &stateMotion(inst, layer, m.next);
        setStateTime(*out.next, m.nextTime);
        if (out.next->tree) treeCycle(*out.next, params);
        out.w = smooth(std::clamp(m.fade / m.fadeDuration, 0.0f, 1.0f));
    }
    // clip events of the states' clips (a layer's weigh its weight)
    auto emitFor = [&](const AnimatorStateDef& def) {
        return [&, name = def.name.c_str()](const AnimationClip& clip, const ClipEvent& ev) {
            if (allEvents || !ev.server) emitClipEvent(world, eventType_, inst.entity, clip, ev, name);
        };
    };
    motionEvents(cur, weight * (1.0f - out.w), emitFor(c.states[static_cast<size_t>(m.state)]));
    if (out.next) motionEvents(*out.next, weight * out.w, emitFor(c.states[static_cast<size_t>(m.next)]));
    return true;
}

void AnimationSystem::sampleLayer(Instance& inst, const LayerFrame& frame, bool additive, const std::vector<BoneTransform>& under,
                                  std::vector<BoneTransform>& out) {
    const Skeleton& skeleton = *inst.skeleton;
    auto one = [&](Motion* m, std::vector<BoneTransform>& pose) {
        const size_t n = skeleton.bones.size();
        if (!m || !m->valid()) {  // a state that plays nothing ("Empty"): no change to what is under the layer
            if (additive) pose.assign(n, BoneTransform{});
            else pose = under;
            return;
        }
        const bool additiveClip = m->single.clip && (m->single.clip->flags & kClipAdditive);
        if (additive && additiveClip) {
            sampleClip(*m->single.clip, m->single.map, skeleton, static_cast<float>(m->time), m->loop, pose, true);
            return;
        }
        if (!additive && m->single.clip && !additiveClip) {  // bones its clip does not move keep what is under the layer
            pose = under;
            sampleClipOver(*m->single.clip, m->single.map, static_cast<float>(m->time), m->loop, pose);
            return;
        }
        sampleMotion(*m, skeleton, pose, inst.scratch);
        if (!additive) return;
        if (m->reference.size() != n) {  // its pose at its start: what it changes from
            const double t = m->time;
            m->time = 0.0;
            sampleMotion(*m, skeleton, m->reference, inst.scratch);
            m->time = t;
            for (BoneTransform& r : m->reference)
                r.rotation = conjugate(normalize(r.rotation)),
                r.scale = {r.scale.x != 0 ? 1.0f / r.scale.x : 1.0f, r.scale.y != 0 ? 1.0f / r.scale.y : 1.0f, r.scale.z != 0 ? 1.0f / r.scale.z : 1.0f};
        }
        for (size_t b = 0; b < n; ++b) {  // poseDelta with the inverse ready
            const BoneTransform& r = m->reference[b];
            BoneTransform& p = pose[b];
            p.rotation = r.rotation * p.rotation;
            p.translation = p.translation - r.translation;
            p.scale = {p.scale.x * r.scale.x, p.scale.y * r.scale.y, p.scale.z * r.scale.z};
        }
    };
    one(frame.cur, out);
    if (frame.next) {
        one(frame.next, inst.layerNext);
        for (size_t b = 0; b < out.size(); ++b) out[b] = blend(out[b], inst.layerNext[b], frame.w);
    }
}

bool AnimationSystem::updateAnimator(World& world, Instance& inst, const Animator& animator, float dt) {
    auto controller = AnimationAssets::instance().controller(animator.controller);
    if (!controller || controller->states.empty()) return false;
    if (inst.controllerAsset != animator.controller || inst.controller != controller || inst.generation != generation_) {
        const bool sameAsset = inst.controllerAsset == animator.controller;
        inst.controller = controller;
        inst.controllerAsset = animator.controller;
        inst.stateMotions.clear();
        inst.generation = generation_;
        if (!sameAsset) {
            inst.machine = MachineState{};
            inst.seenSequence = 0;
            inst.layers.clear();
        }
        inst.layers.resize(controller->layers.size());
        for (Instance::Layer& l : inst.layers) l.stateMotions.clear(), l.mask.clear(), l.regionClip = nullptr;
    }
    const AnimationParameters* params = lookup<AnimationParameters>(world, paramsId_, inst.entity, inst.paramsRef);
    const AnimatorController& c = *controller;
    // no server runs its machine: this client does. The client's own predicted character runs it here as well
    // (on parameters its game code may set at once on this client), so it does not lag a round trip behind the
    // predicted movement; others see the server's machine.
    const bool ownPredicted = client_ && inst.entity == client_->predictedEntity();
    const bool local = inst.entity >= kFirstLocalEntity || !client_ || ownPredicted;
    LayerFrame base;
    if (!stepLayer(world, inst, 0, animator.state, animator.sequence, animator.startTick, animator.speed, dt, params, local, 1.0f, base)) return false;

    // the other layers: their machines, weights and what they play
    const AnimatorLayers* layerState = c.layers.empty() ? nullptr : lookup<AnimatorLayers>(world, layersId_, inst.entity, inst.layersRef);
    LayerFrame frames[AnimatorController::kMaxLayers];
    float weights[AnimatorController::kMaxLayers] = {};
    const int count = std::min(c.layerCount(), AnimatorController::kMaxLayers);
    for (int l = 1; l < count; ++l) {
        const float set = layerState ? layerState->weight(l) : -1.0f;
        weights[l] = layerWeight(c, l, set, params);
        // local entities run every layer; the others follow what the server sent (nothing yet: the layer waits)
        const uint32_t state = layerState ? layerState->state(l) : 0, sequence = layerState ? layerState->sequence(l) : 0;
        const uint32_t startTick = layerState ? layerState->startTick(l) : 0;
        if (!stepLayer(world, inst, l, state, sequence, startTick, animator.speed, dt, params, local, weights[l], frames[l])) weights[l] = 0.0f;
    }

    // bones: what the layers play is sampled in the pose pass at the end of update(), with every other entity's.
    // An inertialized transition shows only the state it goes to; the pose pass decays the difference from the pose
    // on screen (fields and events still cross-fade: the machine and the server's timing are the same either way).
    if (inst.skeleton) {
        frames[0] = base;
        weights[0] = 1.0f;
        for (int l = 0; l < count; ++l) {
            const MachineState& m = l == 0 ? inst.machine : inst.layers[static_cast<size_t>(l) - 1].machine;
            if (m.transitions != inst.seenTransitions[l]) {
                inst.seenTransitions[l] = m.transitions;
                // the base layer: an entry variant of the state's clip for the clip of the state before it
                const LayerFrame& f = frames[l];
                const ClipEntry* entry = nullptr;
                if (l == 0 && m.inertialFade && f.next && f.cur && f.cur->single.clip && f.next->single.clip)
                    entry = findEntry(*f.next->single.clip, f.cur->asset, f.cur->single.clip->nameHash);
                if (entry) {
                    inst.pendingEntry = *entry;
                    inst.entryStart = true;
                    inst.inertialStart = false;
                } else if (m.inertialFade && m.next >= 0 && m.fadeDuration > 0.0f && !inst.entryStart) {
                    // two layers in one frame: the longer of their times
                    inst.inertialDuration = inst.inertialStart ? std::max(inst.inertialDuration, m.fadeDuration) : m.fadeDuration;
                    inst.inertialStart = true;
                }
            }
            const LayerFrame& f = frames[l];
            inst.poseLayers[l] = m.inertialFade && f.next ? Instance::PoseLayer{f.next, nullptr, 0.0f, weights[l]}
                                                          : Instance::PoseLayer{f.cur, f.next, f.w, weights[l]};
        }
        inst.poseLayerCount = count;
        inst.poseDt = dt * animator.speed;
    }
    // property tracks: the base, then each layer over what is under it (its weight of the way)
    Motion* cur = base.cur && base.cur->valid() ? base.cur : nullptr;
    Motion* next = base.next && base.next->valid() ? base.next : nullptr;
    bool anyLayer = false;
    for (int l = 1; l < count; ++l)
        anyLayer |= weights[l] > 0.0f && ((frames[l].cur && frames[l].cur->properties) || (frames[l].next && frames[l].next->properties));
    if (!anyLayer) {
        if ((cur && cur->properties) || (next && next->properties) || !inst.properties.idle())
            applyProperties(world, inst, cur, 1.0f - base.w, next, base.w, params);
    } else {
        mix_.clear();
        if (cur) mix_.emplace_back(cur, 1.0f - base.w);
        if (next) mix_.emplace_back(next, base.w);
        float total = 1.0f;
        for (int l = 1; l < count; ++l) {
            if (weights[l] <= 0.0f) continue;
            // over what is under it: a field both drive ends `w` of the way to the layer's value
            const float w = std::min(weights[l], 0.999f);
            const float share = total * w / (1.0f - w);
            if (frames[l].cur && frames[l].cur->valid()) mix_.emplace_back(frames[l].cur, share * (1.0f - frames[l].w));
            if (frames[l].next && frames[l].next->valid()) mix_.emplace_back(frames[l].next, share * frames[l].w);
            total += share;
        }
        EntityProperties& props = inst.properties;
        props.begin();
        for (auto& [m, w] : mix_) addProperties(*m, w, props);
        PropertySide side;
        side.server = false;
        side.local = inst.entity >= kFirstLocalEntity || !client_;
        props.apply(world, inst.entity, side, tree_, frame_, driven_);
    }
    return inst.skeleton != nullptr;
}

const MachineState* AnimationSystem::machine(EntityId entity, int layer) const {
    auto it = index_.find(entity);
    if (it == index_.end() || !instances_[it->second].controller) return nullptr;
    const Instance& inst = instances_[it->second];
    if (layer == 0) return &inst.machine;
    return layer > 0 && static_cast<size_t>(layer) <= inst.layers.size() ? &inst.layers[static_cast<size_t>(layer) - 1].machine : nullptr;
}

bool AnimationSystem::pose(EntityId entity, SkinPose& out) const {
    auto it = index_.find(entity);
    if (it == index_.end() || !instances_[it->second].posed) return false;
    const Instance& inst = instances_[it->second];
    out.matrices = inst.palette.data();
    out.boneCount = static_cast<uint32_t>(inst.skeleton->bones.size());
    out.boundsMin = inst.boundsMin;
    out.boundsMax = inst.boundsMax;
    return true;
}

const Skeleton* AnimationSystem::skeleton(EntityId entity) const {
    auto it = index_.find(entity);
    return it == index_.end() ? nullptr : instances_[it->second].skeleton.get();
}

bool AnimationSystem::boneMatrix(EntityId entity, std::string_view bone, Mat34& out) const {
    auto it = index_.find(entity);
    if (it == index_.end() || !instances_[it->second].skeleton) return false;
    const Instance& inst = instances_[it->second];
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
    for (const Instance& inst : instances_) n += inst.posed ? 1 : 0;
    return n;
}

bool AnimationSystem::playing(EntityId entity, Playing& out) const {
    auto it = index_.find(entity);
    if (it == index_.end()) return false;
    const Instance& inst = instances_[it->second];
    auto describe = [&](const Motion& m) -> std::string {
        if (m.single.clip) return m.single.clip->name;
        if (m.tree) return (activeAssets() ? activeAssets()->displayName(m.asset) : AssetDatabase::idToString(m.asset));
        return {};
    };
    const Motion* cur = &inst.current;
    const Motion* prev = inst.previous.valid() ? &inst.previous : nullptr;
    if (inst.controller && inst.machine.state >= 0 && static_cast<size_t>(inst.machine.state) < inst.stateMotions.size()) {
        cur = &inst.stateMotions[static_cast<size_t>(inst.machine.state)];
        prev = inst.machine.next >= 0 && static_cast<size_t>(inst.machine.next) < inst.stateMotions.size() ? &inst.stateMotions[static_cast<size_t>(inst.machine.next)] : nullptr;
        out.current = inst.controller->states[static_cast<size_t>(inst.machine.state)].name;
        out.weight = inst.machine.next >= 0 && inst.machine.fadeDuration > 0 ? 1.0f - inst.machine.fade / inst.machine.fadeDuration : 1.0f;
        if (prev) out.previous = inst.controller->states[static_cast<size_t>(inst.machine.next)].name;
    } else {
        if (!cur->valid()) return false;
        out.current = describe(*cur);
        if (prev) out.previous = describe(*prev);
        out.weight = prev && inst.fadeDuration > 0.0f ? smooth(inst.fadeElapsed / inst.fadeDuration) : 1.0f;
    }
    if (cur->single.clip) {
        out.length = cur->single.clip->duration;
        out.time = static_cast<float>(cur->loop && out.length > 0 ? std::fmod(cur->time, out.length) : cur->time);
        if (out.time < 0) out.time += out.length;
    } else if (cur->tree) {
        out.time = static_cast<float>(cur->time - std::floor(cur->time));
        out.length = 1.0f;
        for (size_t i = 0; i < cur->parts.size() && i < cur->weights.size(); ++i)
            out.parts.emplace_back(cur->parts[i].clip ? cur->parts[i].clip->name : std::string("?"), cur->weights[i]);
    }
    return true;
}

// ------------------------------------------------------------------ server

AnimationServerSystem::AnimationServerSystem(World& world, MapInstance* instance)
    : world_(world), instance_(instance), eventType_(registerAnimationEvent(world)) {
    const ComponentRegistry& reg = world.registry();
    playerId_ = reg.idOf(kAnimationPlayerName);
    animatorId_ = reg.idOf(kAnimatorName);
    paramsId_ = reg.idOf(kAnimationParametersName);
    layersId_ = reg.idOf(kAnimatorLayersName);
    modelId_ = reg.idOf(kModelName);
    transformId_ = reg.idOf(kTransformName);
    // fields both sides compute are not sent while a clip drives them
    if (instance_) driven_ = [instance = instance_](EntityId e, ComponentId c, uint64_t mask) { instance->setDrivenFields(e, c, mask); };
    ragdolls_ = std::make_unique<RagdollSimulation>(world, instance, [this](EntityId e, NetTime time, std::vector<Mat34>& model, Transform& at) {
        return animatedPose(e, time, model, at);
    });
}

AnimationServerSystem::~AnimationServerSystem() = default;

AnimationServerSystem::Entry& AnimationServerSystem::entryAt(std::vector<uint32_t>& cache, size_t i, EntityId e) {
    uint32_t index = cache[i];
    if (index < entries_.size() && entries_[index].entity == e) return entries_[index];
    auto it = index_.find(e);
    if (it == index_.end()) {
        it = index_.emplace(e, static_cast<uint32_t>(entries_.size())).first;
        entries_.emplace_back();
        entries_.back().entity = e;
    }
    cache[i] = it->second;
    return entries_[it->second];
}

void AnimationServerSystem::update(World& world, float dt) {
    ME_PROFILE_SCOPE("Animation (server)");
    ++frame_;
    AnimationAssets& assets = AnimationAssets::instance();
    assets.poll();
    generation_ = assets.generation();
    tree_.invalidate();
    if (animatorId_ != kInvalidComponent) {
        const std::vector<EntityId>& animators = world.entitiesWith(animatorId_);
        animatorSlots_.resize(animators.size(), kNoSlot);
        const uint32_t stride = world.registry().get(animatorId_).stride;
        for (size_t i = 0; i < animators.size(); ++i) {
            auto* animator = reinterpret_cast<Animator*>(static_cast<uint8_t*>(world.denseData(animatorId_)) + i * stride);
            if (!animator->controller) continue;
            Entry& entry = entryAt(animatorSlots_, i, animators[i]);
            entry.seen = frame_;
            updateAnimator(world, entry, *animator, dt);
        }
    }
    if (playerId_ != kInvalidComponent) {
        const std::vector<EntityId>& players = world.entitiesWith(playerId_);
        playerSlots_.resize(players.size(), kNoSlot);
        const uint32_t stride = world.registry().get(playerId_).stride;
        for (size_t i = 0; i < players.size(); ++i) {
            const EntityId e = players[i];
            Entry& entry = entryAt(playerSlots_, i, e);
            auto* player = reinterpret_cast<AnimationPlayer*>(static_cast<uint8_t*>(world.denseData(playerId_)) + i * stride);
            if (entry.seen == frame_) {  // its animator played above; an action's clip over it
                trackAction(entry, *player);
                continue;
            }
            entry.seen = frame_;
            updatePlayer(world, entry, *player, dt);
        }
    }
    for (size_t i = entries_.size(); i-- > 0;)
        if (entries_[i].seen != frame_) removeEntry(world, i);
    ragdolls_->update(dt);  // the bodies' motors go to the pose of this tick
}

void AnimationServerSystem::removeEntry(World& world, size_t index) {
    Entry& gone = entries_[index];
    if (!gone.properties.idle()) gone.properties.release(world, driven_);
    index_.erase(gone.entity);
    if (index + 1 != entries_.size()) {
        entries_[index] = std::move(entries_.back());
        index_[entries_[index].entity] = static_cast<uint32_t>(index);
    }
    entries_.pop_back();
}

void AnimationServerSystem::updatePlayer(World& world, Entry& entry, AnimationPlayer& player, float dt) {
    // the tick the state after this tick goes out with: clients count from it on their render time
    const Tick stamp = instance_ ? instance_->currentTick() + 1 : 0;
    const double interval = instance_ ? instance_->tickInterval() : dt;
    const bool paused = (player.flags & kAnimationPaused) != 0;
    entry.stamp = stamp;
    if (entry.controller) {  // it had an animator: the player plays now
        entry.controller.reset();
        entry.asset = 0;
        entry.machine = MachineState{};
        entry.stateMotions.clear();
        entry.layers.clear();
        if (entry.played) entry.played->clear();
    }
    const bool changed = !entry.started || std::strncmp(entry.clipName, player.clip, sizeof(entry.clipName)) != 0 || entry.clipsAsset != player.clips ||
                         entry.sequence != player.sequence;
    if (changed) {
        const float fade = entry.started ? player.fade : 0.0f;
        trackStart(entry, player, fade);
        if (entry.current.valid() && fade > 0.0f) {
            entry.previous = std::move(entry.current);
            entry.fadeElapsed = 0.0f;
            entry.fadeDuration = fade;
        } else {
            entry.previous = Motion{};
            entry.fadeDuration = 0.0f;
        }
        std::memcpy(entry.clipName, player.clip, sizeof(entry.clipName));
        entry.clipName[sizeof(entry.clipName) - 1] = 0;
        entry.clipsAsset = player.clips;
        entry.sequence = player.sequence;
        entry.started = true;
        entry.current = makeMotion(player.clips, entry.clipName, 0, nullptr, ClipLoad::Properties, false);
        entry.speed = player.speed;
        entry.paused = paused;
        if (stamp && !(player.flags & kAnimationExplicitStart)) {
            player.startTick = stamp;
            player.startTime = 0.0f;
        }
    } else if (stamp && (player.speed != entry.speed || paused != entry.paused)) {
        // a new speed (or a pause) from here on: the clip's time so far is the new base
        const double sofar = player.startTime + (entry.paused ? 0.0 : (static_cast<double>(stamp) - player.startTick) * interval * entry.speed);
        player.startTime = static_cast<float>(sofar);
        player.startTick = stamp;
        entry.speed = player.speed;
        entry.paused = paused;
    } else if (stamp && player.startTick == 0) {  // set before this system ran (a loaded world)
        player.startTick = stamp;
    }
    if (entry.generation != generation_) {
        entry.generation = generation_;
        refreshMotion(entry.current, nullptr, ClipLoad::Properties);
        refreshMotion(entry.previous, nullptr, ClipLoad::Properties);
    }
    const AnimationParameters* params = paramsId_ != kInvalidComponent ? static_cast<const AnimationParameters*>(world.get(paramsId_, entry.entity)) : nullptr;
    if (!entry.current.valid() && !entry.previous.valid()) {
        trackPlayer(entry, player, params, paused, interval);  // (it may play the model's own clips, which only bones need)
        if (!entry.properties.idle()) entry.properties.release(world, driven_);
        return;
    }
    // the times always run (a few additions): bones posed on demand (hit capsules) need them
    if (entry.current.valid()) {
        entry.current.loop = loopOf(entry.current, player.flags);
        entry.current.speed = player.speed;
        if (entry.current.single.clip && stamp) {
            const double t = player.startTime + (paused ? 0.0 : (static_cast<double>(stamp) - player.startTick) * interval * player.speed);
            entry.current.time = entry.current.loop ? t : std::clamp(t, 0.0, static_cast<double>(entry.current.single.clip->duration));
        } else {
            advance(entry.current, paused ? 0.0 : dt * player.speed, params);
        }
    }
    float w = 1.0f;
    if (entry.previous.valid()) {
        entry.fadeElapsed += paused ? 0.0f : static_cast<float>(interval);
        if (entry.fadeElapsed >= entry.fadeDuration) {
            entry.previous = Motion{};
        } else {
            advance(entry.previous, paused ? 0.0 : interval * entry.previous.speed, params);
            w = smooth(entry.fadeElapsed / entry.fadeDuration);
        }
    }
    entry.fadeWeight = w;
    trackPlayer(entry, player, params, paused, interval);
    if (!entry.current.properties && !entry.previous.properties && !entry.current.events && !entry.previous.events && entry.properties.idle() &&
        !entry.current.tree)
        return;  // nothing more for the server to do: no fields, no events (clients pose the bones)
    if (entry.current.tree) treeCycle(entry.current, params);
    const EntityId e = entry.entity;
    auto emit = [&](const AnimationClip& clip, const ClipEvent& ev) {
        if (ev.server) emitClipEvent(world, eventType_, e, clip, ev);
    };
    motionEvents(entry.current, entry.previous.valid() ? w : 1.0f, emit);
    if (entry.previous.valid()) motionEvents(entry.previous, 1.0f - w, emit);
    if (entry.current.properties || entry.previous.properties || !entry.properties.idle()) {
        EntityProperties& props = entry.properties;
        if (!entry.previous.valid() && entry.current.valid() && writeDirect(world, entry.current, props, frame_)) return;
        props.begin();
        if (entry.current.valid()) addProperties(entry.current, entry.previous.valid() ? w : 1.0f, props);
        if (entry.previous.valid()) addProperties(entry.previous, 1.0f - w, props);
        PropertySide side;
        side.server = true;
        props.apply(world, e, side, tree_, frame_, driven_);
    }
}

Motion& AnimationServerSystem::stateMotion(Entry& entry, int layer, int state) {
    const AnimatorController& c = entry.controller->layerMachine(layer);
    std::vector<Motion>& motions = layer == 0 ? entry.stateMotions : entry.layers[static_cast<size_t>(layer) - 1].stateMotions;
    if (motions.size() != c.states.size()) motions.assign(c.states.size(), Motion{});
    Motion& m = motions[static_cast<size_t>(state)];
    if (m.valid() || m.asset == ~uint64_t{0}) return m;
    const AnimatorStateDef& s = c.states[static_cast<size_t>(state)];
    if (s.motion) {
        m = makeMotion(s.motion, s.clip.c_str(), 0, nullptr, ClipLoad::Properties, false);
        if (!m.valid() && s.clip.empty())
            if (auto set = AnimationAssets::instance().clips(s.motion, ClipLoad::Metadata); set && !set->clips.empty())
                m = makeMotion(s.motion, set->clips.front().name.c_str(), 0, nullptr, ClipLoad::Properties, false);
    }
    m.loop = s.loop;
    if (!m.valid()) m.asset = ~uint64_t{0};
    return m;
}

void AnimationServerSystem::updateAnimator(World& world, Entry& entry, Animator& animator, float dt) {
    AnimationAssets& assets = AnimationAssets::instance();
    if (entry.asset != animator.controller || entry.generation != generation_ || !entry.controller) {
        auto controller = assets.controller(animator.controller);
        if (!controller || controller->states.empty()) return;
        if (entry.asset != animator.controller) {
            entry.machine = MachineState{};
            entry.layers.clear();
            entry.asset = animator.controller;
        }
        entry.controller = std::move(controller);  // edited while playing: the state stays
        entry.stateMotions.clear();
        if (entry.played) entry.played->clear();  // (its states may have other numbers)
        entry.layers.resize(entry.controller->layers.size());
        for (Entry::Layer& l : entry.layers) l.stateMotions.clear();
        entry.generation = generation_;
    }
    entry.stamp = instance_ ? instance_->currentTick() + 1 : 0;
    const EntityId e = entry.entity;
    const AnimationParameters* params = paramsId_ != kInvalidComponent ? static_cast<const AnimationParameters*>(world.get(paramsId_, e)) : nullptr;
    const AnimatorController& controller = *entry.controller;
    // the layers' states go to clients through AnimatorLayers (added when the controller has layers)
    AnimatorLayers* layerState = nullptr;
    if (!controller.layers.empty() && layersId_ != kInvalidComponent) {
        layerState = static_cast<AnimatorLayers*>(world.get(layersId_, e));
        if (!layerState) layerState = static_cast<AnimatorLayers*>(world.add(layersId_, e));
    }
    const int count = std::min(controller.layerCount(), AnimatorController::kMaxLayers);
    struct Frame {
        Motion* cur = nullptr;
        Motion* next = nullptr;
        float w = 0.0f, weight = 0.0f;
        const AnimatorController* machine = nullptr;
    };
    Frame frames[AnimatorController::kMaxLayers];
    bool anyProperties = !entry.properties.idle();
    for (int l = 0; l < count; ++l) {
        const AnimatorController& c = controller.layerMachine(l);
        if (c.states.empty()) continue;
        MachineState& machine = l == 0 ? entry.machine : entry.layers[static_cast<size_t>(l) - 1].machine;
        const float weight = l == 0 ? 1.0f : layerWeight(controller, l, layerState ? layerState->weight(l) : -1.0f, params);
        MachineStep step;
        stepMachine(c, params, machine, dt * animator.speed, [&](int s) { return animatorStateLength(c, s, params); }, true, step);
        if (step.entered) {
            const uint32_t tick = instance_ ? instance_->currentTick() + 1 : 0;
            if (l == 0) {
                animator.state = c.states[static_cast<size_t>(step.enteredState)].hash;
                ++animator.sequence;
                if (instance_) animator.startTick = tick;
            } else if (layerState) {
                layerState->state(l) = c.states[static_cast<size_t>(step.enteredState)].hash;
                ++layerState->sequence(l);
                if (instance_) layerState->startTick(l) = tick;
            }
            stateMotion(entry, l, step.enteredState).eventsStarted = false;
        }
        // gameplay events of a layer that weighs nothing do not happen (it is not playing)
        if (weight > 0.0f)
            for (const MachineStep::Event& ev : step.events)
                if (c.states[static_cast<size_t>(ev.state)].events[static_cast<size_t>(ev.event)].server) emitAnimationEvent(world, eventType_, e, c, ev.state, ev.event);
        const MachineState& m = machine;
        if (m.state < 0) continue;
        Frame& f = frames[l];
        f.machine = &c;
        f.weight = weight;
        f.cur = &stateMotion(entry, l, m.state);
        f.next = m.next >= 0 && m.fadeDuration > 0.0f ? &stateMotion(entry, l, m.next) : nullptr;
        if (!f.cur->properties && !f.cur->events && !(f.next && (f.next->properties || f.next->events))) {
            f.cur = f.next = nullptr;  // nothing here for the server
            continue;
        }
        setStateTime(*f.cur, m.time);
        if (f.cur->tree) treeCycle(*f.cur, params);
        if (f.next) {
            setStateTime(*f.next, m.nextTime);
            if (f.next->tree) treeCycle(*f.next, params);
            f.w = smooth(std::clamp(m.fade / m.fadeDuration, 0.0f, 1.0f));
        }
        auto emitFor = [&](const AnimatorStateDef& def) {
            return [&, name = def.name.c_str()](const AnimationClip& clip, const ClipEvent& ev) {
                if (ev.server) emitClipEvent(world, eventType_, e, clip, ev, name);
            };
        };
        motionEvents(*f.cur, weight * (1.0f - f.w), emitFor(c.states[static_cast<size_t>(m.state)]));
        if (f.next) motionEvents(*f.next, weight * f.w, emitFor(c.states[static_cast<size_t>(m.next)]));
        anyProperties |= f.cur->properties || (f.next && f.next->properties);
    }
    if (instance_ && instance_->history().recording(e)) {
        machineLayers(entry, params, playedLayers_);
        recordPlayed(entry, playedLayers_);
    } else {
        entry.played.reset();
    }
    if (!anyProperties) return;
    // property tracks: the base, then each layer over what is under it (as on clients)
    mix_.clear();
    float total = 1.0f;
    for (int l = 0; l < count; ++l) {
        const Frame& f = frames[l];
        if (!f.cur || (l > 0 && f.weight <= 0.0f)) continue;
        float share = 1.0f;
        if (l > 0) {
            const float w = std::min(f.weight, 0.999f);
            share = total * w / (1.0f - w);
            total += share;
        }
        if (f.cur->valid()) mix_.emplace_back(f.cur, share * (1.0f - f.w));
        if (f.next && f.next->valid()) mix_.emplace_back(f.next, share * f.w);
    }
    EntityProperties& props = entry.properties;
    props.begin();
    for (auto& [m, w] : mix_) addProperties(*m, w, props);
    PropertySide side;
    side.server = true;
    props.apply(world, e, side, tree_, frame_, driven_);
}

const MachineState* AnimationServerSystem::machine(EntityId entity, int layer) const {
    auto it = index_.find(entity);
    if (it == index_.end() || !entries_[it->second].controller) return nullptr;
    const Entry& entry = entries_[it->second];
    if (layer == 0) return &entry.machine;
    return layer > 0 && static_cast<size_t>(layer) <= entry.layers.size() ? &entry.layers[static_cast<size_t>(layer) - 1].machine : nullptr;
}

const AnimatorController* AnimationServerSystem::controller(EntityId entity) const {
    auto it = index_.find(entity);
    return it == index_.end() ? nullptr : entries_[it->second].controller.get();
}

// ---- bones on demand (hit capsules)

const BoneShape* AnimationServerSystem::shapeOf(EntityId entity) {
    const auto* model = modelId_ != kInvalidComponent ? static_cast<const Model*>(world_.get(modelId_, entity)) : nullptr;
    if (!model || !model->mesh) return nullptr;
    BoneShape& shape = shapes_[model->mesh];
    if (shape.generation != generation_ || !shape.skeleton) {
        shape.mesh = model->mesh;
        shape.generation = generation_;
        auto skeleton = AnimationAssets::instance().skeleton(model->mesh);
        if (skeleton && skeleton->bones.empty()) skeleton = nullptr;
        if (skeleton != shape.skeleton) {
            shape.skeleton = std::move(skeleton);
            shape.capsules.clear();
            shape.rest.clear();
            if (shape.skeleton) {
                shape.capsules = anim::hitCapsules(*shape.skeleton, settings_.hitCapsuleMinRadius);
                std::vector<BoneTransform> local(shape.skeleton->bones.size());
                for (size_t b = 0; b < local.size(); ++b) local[b] = shape.skeleton->bones[b].rest;
                localToModel(*shape.skeleton, local, shape.rest);
            }
        }
    }
    return shape.skeleton ? &shape : nullptr;
}

// The clip `clip` (as the server loaded it: no bone keys) with its keys, mapped to the entity's skeleton.
const ClipRef* AnimationServerSystem::boneClip(Entry& entry, const AnimationClip* clip, uint64_t asset) {
    if (!clip) return nullptr;
    for (auto& [key, ref] : entry.boneClips)
        if (key == clip) return ref.clip ? &ref : nullptr;
    entry.boneClips.emplace_back(clip, resolveClip(asset, clip->name, entry.boneSkeleton, ClipLoad::Sampling));
    const ClipRef& ref = entry.boneClips.back().second;
    return ref.clip ? &ref : nullptr;
}

// A motion's local pose at `time` (its time axis: seconds of a clip, cycles of a tree), with the keys of its clips.
void AnimationServerSystem::sampleAt(Entry& entry, const Motion& m, double time, std::vector<BoneTransform>& pose,
                                     const std::vector<BoneTransform>* under) {
    const Skeleton& skeleton = *entry.boneSkeleton;
    pose.resize(skeleton.bones.size());
    if (m.single.clip) {
        if (const ClipRef* r = boneClip(entry, m.single.clip, m.asset)) {
            if (under && !(r->clip->flags & kClipAdditive)) {
                pose = *under;
                sampleClipOver(*r->clip, r->map, static_cast<float>(time), m.loop, pose);
                return;
            }
            sampleClip(*r->clip, r->map, skeleton, static_cast<float>(time), m.loop, pose);
            return;
        }
    } else if (m.tree) {
        float accumulated = 0.0f;
        const double phase = time - std::floor(time);
        for (size_t i = 0; i < m.parts.size() && i < m.weights.size() && i < m.tree->motions.size(); ++i) {
            const float w = m.weights[i];
            const ClipRef* r = w > 1e-4f && m.parts[i].clip ? boneClip(entry, m.parts[i].clip, m.tree->motions[i].model) : nullptr;
            if (!r) continue;
            sampleClip(*r->clip, r->map, skeleton, static_cast<float>(partTime(m, i, phase)), true, accumulated > 0.0f ? poseScratch_ : pose);
            if (accumulated > 0.0f) {
                const float t = w / (accumulated + w);
                for (size_t b = 0; b < pose.size(); ++b) pose[b] = blend(pose[b], poseScratch_[b], t);
            }
            accumulated += w;
        }
        if (accumulated > 0.0f) return;
    }
    if (under) {  // a state that plays nothing: no change to what is under the layer
        pose = *under;
        return;
    }
    for (size_t b = 0; b < pose.size(); ++b) pose[b] = skeleton.bones[b].rest;
}

bool AnimationServerSystem::bonePose(EntityId entity, NetTime time, std::vector<Mat34>& model, Transform& placement) {
    if (!animatedPose(entity, time, model, placement)) return false;
    ragdolls_->pose(entity, time, placement, model);
    return true;
}

bool AnimationServerSystem::animatedPose(EntityId entity, NetTime time, std::vector<Mat34>& model, Transform& placement) {
    const BoneShape* shape = shapeOf(entity);
    if (!shape) return false;
    const Skeleton& skeleton = *shape->skeleton;
    // where the entity was: its history at that time, else its Transform now
    const auto* stored = transformId_ != kInvalidComponent ? static_cast<const Transform*>(world_.get(transformId_, entity)) : nullptr;
    placement = stored ? *stored : Transform{};
    if (instance_ && time > 0 && time < instance_->netNow()) {
        HistoryState h;
        if (instance_->history().tryGet(entity, time, HistoryAxis::Server, h)) placement.position = h.position, placement.rotation = h.rotation;
    }
    auto it = index_.find(entity);
    if (it == index_.end()) {  // nothing plays: the bind pose
        model = shape->rest;
        return true;
    }
    Entry& entry = entries_[it->second];
    if (entry.boneSkeleton != &skeleton || entry.boneGeneration != generation_) {
        entry.boneSkeleton = &skeleton;
        entry.boneGeneration = generation_;
        entry.boneClips.clear();
        entry.layerMasks.clear();
        entry.boneStates.clear();
        for (Entry::PlayedClip& c : entry.clips) c.motion.reset();
    }
    if (!entry.controller && entry.player.current.motion < 0 && entry.player.next.motion < 0) {
        model = shape->rest;
        return true;
    }
    const AnimationParameters* params = paramsId_ != kInvalidComponent ? static_cast<const AnimationParameters*>(world_.get(paramsId_, entity)) : nullptr;
    std::vector<PlayedLayer>& layers = playedLayers_;
    playedAt(entry, time, params, layers);
    std::vector<BoneTransform>& local = poseLocal_;
    local.resize(skeleton.bones.size());
    for (size_t b = 0; b < local.size(); ++b) local[b] = skeleton.bones[b].rest;
    for (size_t l = 0; l < layers.size(); ++l) {
        const PlayedLayer& played = layers[l];
        if (played.weight <= 0.0f || (played.current.motion < 0 && played.next.motion < 0)) continue;
        if (l > 0 && entry.controller->layers[l - 1].blend == LayerBlend::Additive) continue;  // small changes: left out
        auto motion = [&](const PlayedMotion& m) -> Motion& {
            return entry.controller ? boneState(entry, static_cast<int>(l), m.motion, shape->mesh) : clipMotion(entry, m.motion, shape->mesh);
        };
        std::vector<BoneTransform>& layerPose = l == 0 ? local : poseLayer_;
        const std::vector<BoneTransform>* under = l == 0 ? nullptr : &local;
        const Motion& current = motion(played.current);
        poseMotion(entry, motion(played.current), played.current, entry.controller != nullptr, layerPose, under);
        if (played.next.motion >= 0 && played.fade > 0.0f) {
            poseMotion(entry, motion(played.next), played.next, entry.controller != nullptr, poseNext_, under);
            for (size_t b = 0; b < layerPose.size(); ++b) layerPose[b] = blend(layerPose[b], poseNext_[b], played.fade);
        }
        if (l == 0) continue;
        if (entry.layerMasks.size() < l) entry.layerMasks.resize(l);
        std::vector<float>& mask = entry.layerMasks[l - 1];
        const BoneMask& set = entry.controller->layers[l - 1].mask;
        if (mask.size() != skeleton.bones.size()) mask = resolveMask(set, skeleton);
        // no mask of its own: the region of the clip the layer plays (as clients show it)
        std::vector<float> region;
        if (set.empty() && current.single.clip && current.single.clip->hasRegion()) region = resolveMask(clipRegionMask(*current.single.clip), skeleton);
        const std::vector<float>& weights = region.empty() ? mask : region;
        for (size_t b = 0; b < local.size(); ++b)
            if (const float w = played.weight * weights[b]; w > 0.0f) local[b] = blend(local[b], poseLayer_[b], w);
    }
    poseActions(entry, time, entry.controller != nullptr, shape->mesh, local);
    localToModel(skeleton, local, model);
    return true;
}

// ---- what played (PlayHistory.h)

// The number of what an AnimationPlayer plays: the same clip keeps its number, one not played for as long as the history
// reaches gives its number to another.
int16_t AnimationServerSystem::playedClip(Entry& entry, const AnimationPlayer& player) {
    const Tick kept = instance_ ? instance_->history().capacity() + 1 : 0;
    size_t free = entry.clips.size();
    for (size_t i = 0; i < entry.clips.size(); ++i) {
        Entry::PlayedClip& c = entry.clips[i];
        if (c.clips == player.clips && std::strncmp(c.clip, player.clip, sizeof(c.clip) - 1) == 0) {
            c.used = entry.stamp;
            return static_cast<int16_t>(i);
        }
        if (instance_ && c.used + kept < entry.stamp) free = i;
    }
    if (free == entry.clips.size()) {
        if (free >= INT16_MAX) return -1;
        entry.clips.emplace_back();
    }
    Entry::PlayedClip& c = entry.clips[free];
    c = Entry::PlayedClip{};
    std::memcpy(c.clip, player.clip, sizeof(c.clip));
    c.clip[sizeof(c.clip) - 1] = 0;
    c.clips = player.clips;
    c.used = entry.stamp;
    return static_cast<int16_t>(free);
}

// The AnimationPlayer was told to play something else: `player.current` is what it plays, or what it fades from while
// `player.next` is what it plays.
void AnimationServerSystem::trackStart(Entry& entry, const AnimationPlayer& player, float fade) {
    PlayedLayer& p = entry.player;
    const PlayedMotion before = p.next.motion >= 0 ? p.next : p.current;
    PlayedMotion now;
    now.motion = playedClip(entry, player);
    ++p.starts;
    p.fade = 0.0f;
    entry.playerFade = 0.0f;
    if (before.motion >= 0 && fade > 0.0f) {
        p.current = before;
        p.next = now;
        entry.previousSpeed = entry.playerSpeed;
        entry.playerFadeDuration = fade;
    } else {
        p.current = now;
        p.next = PlayedMotion{};
    }
}

// The AnimationPlayer after this tick (`step` seconds).
void AnimationServerSystem::trackPlayer(Entry& entry, const AnimationPlayer& player, const AnimationParameters* params, bool paused, double step) {
    PlayedLayer& p = entry.player;
    entry.playerSpeed = player.speed;
    if (p.next.motion >= 0) {
        entry.playerFade += paused ? 0.0f : static_cast<float>(step);
        if (entry.playerFade >= entry.playerFadeDuration) {
            p.current = p.next;
            p.next = PlayedMotion{};
            p.fade = 0.0f;
        } else {
            p.fade = smooth(entry.playerFade / entry.playerFadeDuration);
            if (entry.previous.tree) {
                p.current.time = entry.previous.time;
                treePoint(entry.previous, params, p.current);
            } else if (!paused) {
                p.current.time += step * entry.previousSpeed;
            }
        }
    }
    PlayedMotion& now = p.next.motion >= 0 ? p.next : p.current;
    now.loop = (player.flags & kAnimationLoopFromClip) ? PlayedLoop::FromClip : (player.flags & kAnimationOnce) ? PlayedLoop::Once : PlayedLoop::Loop;
    if (entry.current.tree) {
        now.time = entry.current.time;
        treePoint(entry.current, params, now);
    } else if (instance_) {  // counted from its start, as clients do (an action may start at a later tick)
        const double ticks = static_cast<double>(entry.stamp) - static_cast<double>(player.startTick);
        now.time = player.startTime + (paused ? 0.0 : std::max(0.0, ticks) * instance_->tickInterval() * player.speed);
    } else if (!paused) {
        now.time += step * player.speed;
    }
    for (const PlayedMotion* m : {&p.current, &p.next})
        if (m->motion >= 0) entry.clips[static_cast<size_t>(m->motion)].used = entry.stamp;
    trackAction(entry, player);
    if (instance_ && instance_->history().recording(entry.entity)) {
        playedLayers_.assign(1, p);
        recordPlayed(entry, playedLayers_);
    } else {
        entry.played.reset();
    }
}

void AnimationServerSystem::trackAction(Entry& entry, const AnimationPlayer& player) {
    if (!instance_) return;
    std::vector<Entry::PlayedAction>& actions = entry.actions;
    const Tick kept = instance_->history().capacity() + 1;
    auto longGone = [&](Tick end, float fade) {  // before what the history reaches, its fade included
        return end != 0 && end + static_cast<Tick>(std::ceil(std::max(fade, 0.0f) / instance_->tickInterval())) + kept < entry.stamp;
    };
    const bool plays = (player.flags & kAnimationExplicitStart) && player.startTick && (player.clip[0] || player.clips) && !longGone(player.endTick, player.fade);
    if (!plays) {
        if (actions.empty()) return;
        if (Entry::PlayedAction& last = actions.back(); last.end == 0 || last.end > entry.stamp) last.end = std::max(last.start, entry.stamp);
    } else {
        const int16_t clip = playedClip(entry, player);
        if (actions.empty() || actions.back().sequence != player.sequence || actions.back().clip != clip || actions.back().start != player.startTick)
            actions.push_back({clip, player.sequence, 0, player.startTick, 0, 0.0f, 1.0f, 0.0f});
        Entry::PlayedAction& last = actions.back();
        last.end = player.endTick;  // (an interrupted action ends earlier than it said)
        last.flags = player.flags;
        last.startTime = player.startTime;
        last.speed = player.speed;
        last.fade = player.fade;
    }
    size_t gone = 0;  // oldest first: ended, or replaced by the next one
    while (gone < actions.size() && longGone(gone + 1 < actions.size() ? actions[gone + 1].start : actions[gone].end, actions[gone].fade)) ++gone;
    actions.erase(actions.begin(), actions.begin() + static_cast<std::ptrdiff_t>(gone));
    for (const Entry::PlayedAction& a : actions)
        if (a.clip >= 0) entry.clips[static_cast<size_t>(a.clip)].used = entry.stamp;
}

// The animator's layers after the last update.
void AnimationServerSystem::machineLayers(Entry& entry, const AnimationParameters* params, std::vector<PlayedLayer>& out) {
    const AnimatorController& controller = *entry.controller;
    const auto* layerState = layersId_ != kInvalidComponent ? static_cast<const AnimatorLayers*>(world_.get(layersId_, entry.entity)) : nullptr;
    const int count = std::min(controller.layerCount(), AnimatorController::kMaxLayers);
    out.assign(static_cast<size_t>(count), PlayedLayer{});
    for (int l = 0; l < count; ++l) {
        const AnimatorController& c = controller.layerMachine(l);
        const MachineState* m = machine(entry.entity, l);
        if (!m || m->state < 0 || c.states.empty()) continue;
        PlayedLayer& p = out[static_cast<size_t>(l)];
        auto state = [&](int index, float time) {
            PlayedMotion s;
            s.motion = static_cast<int16_t>(index);
            s.time = time;
            s.loop = c.states[static_cast<size_t>(index)].loop ? PlayedLoop::Loop : PlayedLoop::Once;
            treePoint(stateMotion(entry, l, index), params, s);
            return s;
        };
        p.weight = l == 0 ? 1.0f : layerWeight(controller, l, layerState ? layerState->weight(l) : -1.0f, params);
        p.starts = static_cast<uint16_t>(m->transitions);
        p.current = state(m->state, m->time);
        if (m->next >= 0 && m->fadeDuration > 0.0f) {
            p.next = state(m->next, m->nextTime);
            p.fade = smooth(std::clamp(m->fade / m->fadeDuration, 0.0f, 1.0f));
        }
    }
}

void AnimationServerSystem::recordPlayed(Entry& entry, const std::vector<PlayedLayer>& layers) {
    if (!entry.played) entry.played = std::make_unique<PlayHistory>();
    entry.played->record(entry.stamp, layers, instance_->history().capacity());
}

// What played at `time` (0: now): from the history, or what plays now wound back when the entity has none.
void AnimationServerSystem::playedAt(Entry& entry, NetTime time, const AnimationParameters* params, std::vector<PlayedLayer>& out) {
    const uint32_t rate = instance_ ? instance_->tickRate() : 0;
    const NetTime now = instance_ ? tickToTime(entry.stamp, rate) : 0;
    const bool past = instance_ && time > 0 && time < now;
    if (past && entry.played && entry.played->at(time, rate, out)) return;
    if (entry.controller) machineLayers(entry, params, out);
    else out.assign(1, entry.player);
    if (!past) return;
    const double back = netTimeToSeconds(now - time);
    if (entry.controller) {
        const auto* animator = animatorId_ != kInvalidComponent ? static_cast<const Animator*>(world_.get(animatorId_, entry.entity)) : nullptr;
        const double seconds = back * (animator ? animator->speed : 1.0f);
        for (size_t l = 0; l < out.size(); ++l) {
            const AnimatorController& c = entry.controller->layerMachine(static_cast<int>(l));
            for (PlayedMotion* m : {&out[l].current, &out[l].next})
                if (m->motion >= 0) m->time = std::max(0.0, m->time - seconds / std::max(animatorStateLength(c, m->motion, params), 1e-4f));
            const MachineState* m = machine(entry.entity, static_cast<int>(l));
            if (m && out[l].next.motion >= 0) out[l].fade = smooth(std::clamp((m->fade - static_cast<float>(seconds)) / m->fadeDuration, 0.0f, 1.0f));
        }
        return;
    }
    PlayedLayer& p = out[0];
    if (entry.paused) return;
    auto windBack = [&](PlayedMotion& m, Motion& own, float speed) {
        if (m.motion < 0) return;
        const float cycle = own.tree ? treeCycle(own, m.x, m.y) : 1.0f;
        if (cycle > 0.0f) m.time -= back * speed / cycle;
    };
    const bool fading = p.next.motion >= 0;
    PlayedMotion& playing = fading ? p.next : p.current;
    windBack(playing, entry.current, entry.playerSpeed);
    // (not before it started)
    if (!entry.current.tree)
        if (const auto* player = static_cast<const AnimationPlayer*>(world_.get(playerId_, entry.entity)))
            playing.time = entry.playerSpeed >= 0.0f ? std::max(playing.time, static_cast<double>(player->startTime))
                                                     : std::min(playing.time, static_cast<double>(player->startTime));
    if (!fading) return;
    windBack(p.current, entry.previous, entry.previousSpeed);
    p.fade = smooth(std::clamp((entry.playerFade - static_cast<float>(back)) / entry.playerFadeDuration, 0.0f, 1.0f));
}

// A clip the AnimationPlayer played, with the model's own clips when it named no file.
Motion& AnimationServerSystem::clipMotion(Entry& entry, int16_t clip, uint64_t mesh) {
    if (clip < 0 || static_cast<size_t>(clip) >= entry.clips.size()) return noMotion_ = Motion{};
    Entry::PlayedClip& c = entry.clips[static_cast<size_t>(clip)];
    if (!c.motion) c.motion = std::make_unique<Motion>(makeMotion(c.clips, c.clip, mesh, nullptr, ClipLoad::Metadata, false));
    return *c.motion;
}

// The pose of a motion as it was at a moment (`state`: an animator state, its time in cycles).
void AnimationServerSystem::poseMotion(Entry& entry, Motion& motion, const PlayedMotion& played, bool state, std::vector<BoneTransform>& pose,
                                       const std::vector<BoneTransform>* under) {
    if (motion.tree) treeCycle(motion, played.x, played.y);
    motion.loop = motion.tree || played.loop == PlayedLoop::Loop || (played.loop == PlayedLoop::FromClip && motion.single.clip && motion.single.clip->loops());
    sampleAt(entry, motion, state && motion.single.clip ? played.time * motion.single.clip->duration : played.time, pose, under);
}

// The clips of actions over what else plays, as clients show them (AnimationSystem::updateOverlay): each fades in from
// its start and out after its end, one right after another cross-fades. An entity without an animator plays such a clip
// as its own: only one that started before the server heard of it is added.
void AnimationServerSystem::poseActions(Entry& entry, NetTime time, bool machine, uint64_t mesh, std::vector<BoneTransform>& local) {
    if (!instance_ || entry.actions.empty()) return;
    const double interval = instance_->tickInterval();
    const NetTime now = tickToTime(entry.stamp, instance_->tickRate());
    const double at = netTimeToSeconds(time > 0 && time < now ? time : now);
    size_t i = entry.actions.size();
    while (i > 0 && static_cast<double>(entry.actions[i - 1].start) * interval > at) --i;  // the last one that had started
    if (i-- == 0) return;
    const Entry::PlayedAction& a = entry.actions[i];
    if (!machine) {
        const PlayedLayer& p = playedLayers_[0];
        if ((p.next.motion >= 0 ? p.next : p.current).motion == a.clip) return;
    }
    auto endOf = [&](const Entry::PlayedAction& x) {
        if (x.end) return static_cast<double>(x.end) * interval;
        const Motion& m = clipMotion(entry, x.clip, mesh);
        const double length = m.single.clip ? m.single.clip->duration - x.startTime : 1e30;
        return static_cast<double>(x.start) * interval + length / std::max(static_cast<double>(x.speed), 1e-3);
    };
    // how much of it shows, before any cross-fade
    const double start = static_cast<double>(a.start) * interval, end = endOf(a), fade = std::max(a.fade, 0.01f);
    const Entry::PlayedAction* before = i > 0 && endOf(entry.actions[i - 1]) >= start ? &entry.actions[i - 1] : nullptr;
    auto rampAt = [&](double t) { return before ? 1.0 : std::min(1.0, (t - start) / fade); };
    const double ramp = at < end ? rampAt(at) : rampAt(end) - (at - end) / fade;
    if (ramp <= 0.0) return;
    const Skeleton& skeleton = *entry.boneSkeleton;
    auto pose = [&](const Entry::PlayedAction& x, std::vector<BoneTransform>& out) -> const Motion& {
        Motion& m = clipMotion(entry, x.clip, mesh);
        PlayedMotion p;
        p.time = x.startTime + (at - static_cast<double>(x.start) * interval) * x.speed;
        p.loop = PlayedLoop::Once;
        poseMotion(entry, m, p, false, out);
        return m;
    };
    const Motion& motion = pose(a, poseLayer_);
    if (!motion.valid()) return;
    if (before && at - start < fade && clipMotion(entry, before->clip, mesh).valid()) {
        pose(*before, poseNext_);
        const float w = smooth(static_cast<float>((at - start) / fade));
        for (size_t b = 0; b < poseLayer_.size(); ++b) poseLayer_[b] = blend(poseNext_[b], poseLayer_[b], w);
    }
    const uint32_t preset = (a.flags & kAnimationMaskBits) >> kAnimationMaskShift;
    std::vector<float> mask;
    if (preset >= 1 && preset <= kAnimationMaskPresetCount) {
        BoneMask bm;
        bm.preset = kAnimationMaskPresets[preset - 1];
        mask = resolveMask(bm, skeleton);
    } else if (motion.single.clip && motion.single.clip->hasRegion()) {
        mask = resolveMask(clipRegionMask(*motion.single.clip), skeleton);
    }
    const float weight = smooth(static_cast<float>(ramp));
    for (size_t b = 0; b < local.size(); ++b)
        if (const float w = weight * (mask.empty() ? 1.0f : mask[b]); w > 0.0f) local[b] = blend(local[b], poseLayer_[b], w);
}

// An animator state's motion for bones: the server's own, or (a state that plays the model's own clips, which the
// server does not load) one resolved here.
Motion& AnimationServerSystem::boneState(Entry& entry, int layer, int state, uint64_t mesh) {
    Motion& own = stateMotion(entry, layer, state);
    if (own.valid()) return own;
    const AnimatorController& c = entry.controller->layerMachine(layer);
    if (entry.boneStates.size() <= static_cast<size_t>(layer)) entry.boneStates.resize(static_cast<size_t>(layer) + 1);
    std::vector<Motion>& motions = entry.boneStates[static_cast<size_t>(layer)];
    if (motions.size() != c.states.size()) motions.assign(c.states.size(), Motion{});
    Motion& m = motions[static_cast<size_t>(state)];
    if (m.valid() || m.asset == ~uint64_t{0}) return m;
    const AnimatorStateDef& s = c.states[static_cast<size_t>(state)];
    const uint64_t source = s.motion ? s.motion : mesh;
    m = makeMotion(source, s.clip.c_str(), mesh, nullptr, ClipLoad::Metadata, false);
    if (!m.valid() && s.clip.empty())
        if (auto set = AnimationAssets::instance().clips(source, ClipLoad::Metadata); set && !set->clips.empty())
            m = makeMotion(source, set->clips.front().name.c_str(), mesh, nullptr, ClipLoad::Metadata, false);
    m.loop = s.loop;
    if (!m.valid()) m.asset = ~uint64_t{0};
    return m;
}

bool AnimationServerSystem::hitCapsules(EntityId entity, NetTime time, std::vector<PlacedCapsule>& out) {
    out.clear();
    Transform t;
    if (!bonePose(entity, time, poseModel_, t)) return false;
    const BoneShape* shape = shapeOf(entity);
    placeCapsules(shape->capsules, poseModel_, t.position, t.rotation, t.scale, out);
    return true;
}

bool AnimationServerSystem::raycastBones(EntityId entity, NetTime time, Vec3 origin, Vec3 direction, float maxDistance, float radius, CapsuleHit& out) {
    return hitCapsules(entity, time, placed_) && raycastCapsules(placed_, origin, direction, maxDistance, radius, out);
}

double AnimationServerSystem::clipTime(EntityId entity) const {
    auto it = index_.find(entity);
    if (it == index_.end() || !entries_[it->second].current.single.clip) return -1.0;
    return entries_[it->second].current.time;
}

}  // namespace me::anim
