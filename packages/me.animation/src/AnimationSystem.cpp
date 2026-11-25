#include "me/animation/AnimationSystem.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include "me/animation/AnimationComponents.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/rendering/RenderComponents.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

namespace me::anim {

namespace {

double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

constexpr double kRecheckSeconds = 1.0;  // how often loaded files are checked for a re-import / a saved .clip
constexpr uint32_t kNoSlot = UINT32_MAX;
constexpr int kMaxEventCycles = 4;  // a long hitch emits an event at most this many times, not once per cycle missed

std::unordered_map<const World*, AnimationSystem*>& registry() {
    static std::unordered_map<const World*, AnimationSystem*> systems;
    return systems;
}

float smooth(float w) { return w * w * (3.0f - 2.0f * w); }

}  // namespace

// ------------------------------------------------------------------ assets

AnimationAssets& AnimationAssets::instance() {
    static AnimationAssets assets;
    return assets;
}

void AnimationAssets::clear() {
    std::lock_guard lock(mutex_);
    skeletons_.clear();
    clips_.clear();
    properties_.clear();
    metadata_.clear();
    trees_.clear();
    controllers_.clear();
    ++generation_;
}

template <class T, class Read>
std::shared_ptr<const T> AnimationAssets::load(std::unordered_map<uint64_t, Entry<T>>& map, uint64_t asset, bool imported, const char* extension,
                                               Read read) {
    if (asset == 0) return nullptr;
    std::lock_guard lock(mutex_);
    auto it = map.find(asset);
    if (it != map.end() && it->second.loaded) return it->second.value;
    const AssetDatabase* db = activeAssets();
    if (!db) return nullptr;
    Entry<T>& e = map[asset];
    e.loaded = true;
    if (imported) {
        e.path = db->importedPath(asset, extension);
    } else {
        const AssetInfo* info = db->find(asset);
        if (!info || info->type != AssetType::Animation || info->path.extension() != extension) return nullptr;
        e.path = info->path;
    }
    std::error_code ec;
    e.stamp = std::filesystem::last_write_time(e.path, ec);
    if (ec) return nullptr;
    auto value = std::make_shared<T>();
    std::string error;
    if (!read(e.path, *value, &error)) {
        logWarn("animation: {}", error);
        return nullptr;
    }
    e.value = std::move(value);
    return e.value;
}

template <class T, class Read>
void AnimationAssets::recheck(std::unordered_map<uint64_t, Entry<T>>& map, Read read) {
    for (auto& [id, e] : map) {
        if (!e.loaded || e.path.empty()) continue;
        std::error_code ec;
        const auto stamp = std::filesystem::last_write_time(e.path, ec);
        if (ec) {
            if (e.value) e.value = nullptr, ++generation_;
            continue;
        }
        if (e.value && stamp == e.stamp) continue;
        auto value = std::make_shared<T>();
        std::string error;
        if (!read(e.path, *value, &error)) {
            if (stamp != e.stamp) logWarn("animation: {}", error);  // once per change of the file
            e.stamp = stamp;
            continue;
        }
        e.stamp = stamp;
        e.value = std::move(value);
        ++generation_;
    }
}

namespace {
auto readSkel = [](const std::filesystem::path& p, Skeleton& s, std::string* e) { return readSkeleton(p, s, e); };
auto readAll = [](const std::filesystem::path& p, AnimationClipSet& s, std::string* e) { return readClips(p, s, ClipLoad::All, e); };
auto readProperties = [](const std::filesystem::path& p, AnimationClipSet& s, std::string* e) { return readClips(p, s, ClipLoad::Properties, e); };
auto readMetadata = [](const std::filesystem::path& p, AnimationClipSet& s, std::string* e) { return readClips(p, s, ClipLoad::Metadata, e); };
auto readTree = [](const std::filesystem::path& p, BlendTree& t, std::string* e) { return readBlendTree(p, t, e); };
auto readController = [](const std::filesystem::path& p, AnimatorController& c, std::string* e) { return readAnimatorController(p, c, e); };
}  // namespace

std::shared_ptr<const Skeleton> AnimationAssets::skeleton(uint64_t asset) { return load(skeletons_, asset, true, ".skel", readSkel); }

std::shared_ptr<const AnimationClipSet> AnimationAssets::clips(uint64_t asset, ClipLoad what) {
    switch (what) {
        case ClipLoad::Metadata: return load(metadata_, asset, true, ".anim", readMetadata);
        case ClipLoad::Properties: return load(properties_, asset, true, ".anim", readProperties);
        case ClipLoad::All:
        default: return load(clips_, asset, true, ".anim", readAll);
    }
}

std::shared_ptr<const BlendTree> AnimationAssets::blendTree(uint64_t asset) { return load(trees_, asset, false, ".blendtree", readTree); }

std::shared_ptr<const AnimatorController> AnimationAssets::controller(uint64_t asset) {
    return load(controllers_, asset, false, ".animator", readController);
}

bool AnimationAssets::isClipFile(uint64_t asset) {
    const AssetDatabase* db = asset ? activeAssets() : nullptr;
    const AssetInfo* info = db ? db->find(asset) : nullptr;
    return info && info->type == AssetType::Animation && info->path.extension() == ".clip";
}

void AnimationAssets::poll() {
    const double t = now();
    std::lock_guard lock(mutex_);
    if (t - polledAt_ < kRecheckSeconds) return;
    polledAt_ = t;
    recheck(skeletons_, readSkel);
    recheck(clips_, readAll);
    recheck(properties_, readProperties);
    recheck(metadata_, readMetadata);
    recheck(trees_, readTree);
    recheck(controllers_, readController);
}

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

// Blend tree weights for the parameters and the blended length of one cycle (seconds).
float treeCycle(Motion& m, const AnimationParameters* params) {
    const BlendTree& tree = *m.tree;
    const float x = params ? params->get(nameHash(tree.parameterX)) : 0.0f;
    const float y = params ? params->get(nameHash(tree.parameterY)) : 0.0f;
    blendWeights(tree, x, y, m.weights);
    float cycle = 0.0f, used = 0.0f;
    for (size_t i = 0; i < m.parts.size() && i < m.weights.size(); ++i) {
        if (!m.parts[i].clip || m.weights[i] <= 0.0f) continue;
        cycle += m.weights[i] * m.parts[i].clip->duration / std::max(std::fabs(tree.motions[i].speed), 0.01f);
        used += m.weights[i];
    }
    return used > 0.0f && cycle > 1e-4f ? cycle / used : 0.0f;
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
        inst.posed = false;
    }
    return inst.skeleton != nullptr;
}

void AnimationSystem::start(Instance& inst, const AnimationPlayer& player, double initialTime) {
    const float fade = inst.started ? player.fade : 0.0f;
    if (inst.current.valid() && fade > 0.0f) {  // what was playing fades out (only if something was visible)
        inst.previous = std::move(inst.current);
        inst.fadeElapsed = 0.0f;
        inst.fadeDuration = fade;
    } else {
        inst.previous = Motion{};
        inst.fadeDuration = 0.0f;
    }
    std::memcpy(inst.clipName, player.clip, sizeof(inst.clipName));
    inst.clipName[sizeof(inst.clipName) - 1] = 0;
    inst.clipsAsset = player.clips;
    inst.sequence = player.sequence;
    inst.started = true;
    inst.deferred = false;
    inst.warned = false;
    inst.current = makeMotion(player.clips, inst.clipName, inst.mesh, inst.skeleton.get(), ClipLoad::All);
    inst.current.loop = loopOf(inst.current, player.flags);
    inst.current.speed = player.speed;
    inst.current.time = initialTime;
    if (initialTime > 0.05) inst.current.eventsStarted = true, inst.current.eventsAt = initialTime;  // joined late: no events from before
}

void AnimationSystem::updatePlayer(World& world, Instance& inst, const AnimationPlayer& player, float dt) {
    const bool skinned = refreshModel(world, inst);
    if (inst.generation != generation_) {
        inst.generation = generation_;
        refreshMotion(inst.current, inst.skeleton.get(), ClipLoad::All);
        refreshMotion(inst.previous, inst.skeleton.get(), ClipLoad::All);
    }
    const AnimationParameters* params = lookup<AnimationParameters>(world, paramsId_, inst.entity, inst.paramsRef);
    const bool timed = client_ && inst.entity < kFirstLocalEntity && player.startTick != 0;
    const double renderTick = timed ? client_->renderTick() : 0.0;
    const double tickRate = client_ ? std::max<uint32_t>(client_->tickRate(), 1) : 1;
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

    // bones
    if (skinned) {
        const Skeleton& skeleton = *inst.skeleton;
        if (inst.current.valid()) {
            sampleMotion(inst.current, skeleton, inst.local, inst.scratch);
        } else {
            inst.local.resize(skeleton.bones.size());
            for (size_t i = 0; i < skeleton.bones.size(); ++i) inst.local[i] = skeleton.bones[i].rest;
        }
        if (inst.previous.valid()) {
            sampleMotion(inst.previous, skeleton, inst.blendFrom, inst.scratch);
            for (size_t i = 0; i < inst.local.size(); ++i) inst.local[i] = blend(inst.blendFrom[i], inst.local[i], w);
        }
        if (inst.current.valid() || inst.previous.valid()) finishPose(inst);
        else inst.posed = false;
    } else {
        inst.posed = false;
    }

    // fields
    if (inst.current.properties || inst.previous.properties || !inst.properties.idle())
        applyProperties(world, inst, inst.current.valid() ? &inst.current : nullptr, inst.previous.valid() ? w : 1.0f,
                        inst.previous.valid() ? &inst.previous : nullptr, 1.0f - w, params);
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

void AnimationSystem::update(World& world, float dt) {
    ME_PROFILE_SCOPE("Animation");
    ++frame_;
    AnimationAssets& assets = AnimationAssets::instance();
    assets.poll();
    generation_ = assets.generation();
    tree_.invalidate();

    if (playerId_ != kInvalidComponent) {
        const std::vector<EntityId>& players = world.entitiesWith(playerId_);
        playerSlots_.resize(players.size(), kNoSlot);
        const uint32_t stride = world.registry().get(playerId_).stride;
        for (size_t i = 0; i < players.size(); ++i) {
            const EntityId e = players[i];
            Instance& inst = instanceAt(playerSlots_, i, e);
            inst.seen = frame_;
            const Animator* animator = lookup<Animator>(world, animatorId_, e, inst.animatorRef);
            if (animator && animator->controller) continue;  // the animator plays (below)
            const auto* player = reinterpret_cast<const AnimationPlayer*>(static_cast<const uint8_t*>(world.denseData(playerId_)) + i * stride);
            updatePlayer(world, inst, *player, dt);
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
            inst.posed = updateAnimator(world, inst, *animator, dt);
            if (inst.posed && inst.skeleton) finishPose(inst);
            else inst.posed = false;
        }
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

Motion& AnimationSystem::stateMotion(Instance& inst, int state) {
    if (inst.stateMotions.size() != inst.controller->states.size()) inst.stateMotions.assign(inst.controller->states.size(), Motion{});
    Motion& m = inst.stateMotions[static_cast<size_t>(state)];
    if (m.valid() || m.asset == ~uint64_t{0}) return m;
    const AnimatorStateDef& s = inst.controller->states[static_cast<size_t>(state)];
    m = makeMotion(s.motion, s.clip.c_str(), inst.mesh, inst.skeleton.get(), ClipLoad::All, false);
    if (!m.valid() && !s.clip.empty()) m = makeMotion(s.motion ? s.motion : inst.mesh, s.clip.c_str(), inst.mesh, inst.skeleton.get(), ClipLoad::All);
    if (!m.valid() && s.clip.empty()) {  // a model state without a clip name: its first clip
        const uint64_t source = s.motion ? s.motion : inst.mesh;
        if (auto set = AnimationAssets::instance().clips(source, ClipLoad::Metadata); set && !set->clips.empty())
            m = makeMotion(source, set->clips.front().name.c_str(), inst.mesh, inst.skeleton.get(), ClipLoad::All);
    }
    m.loop = s.loop;
    if (!m.valid()) m.asset = ~uint64_t{0};  // nothing to play: do not look it up every frame
    return m;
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
        }
    }
    const AnimationParameters* params = lookup<AnimationParameters>(world, paramsId_, inst.entity, inst.paramsRef);
    const AnimatorController& c = *controller;
    const bool local = inst.entity >= kFirstLocalEntity || !client_;  // no server runs its machine: this client does
    const bool timed = !local && animator.startTick != 0;
    const double renderTick = timed ? client_->renderTick() : 0.0;
    if (!local && animator.sequence != inst.seenSequence && (!timed || inst.machine.state < 0 || renderTick >= animator.startTick)) {
        inst.seenSequence = animator.sequence;
        const int target = c.findStateHash(animator.state);
        if (target >= 0) {
            if (inst.machine.state < 0) {  // first seen (a late join): at the phase the server is in
                inst.machine.state = target;
                inst.machine.next = -1;
                const double elapsed = timed ? (renderTick - static_cast<double>(animator.startTick)) / std::max<uint32_t>(client_->tickRate(), 1) : 0.0;
                inst.machine.time = static_cast<float>(std::max(0.0, elapsed) * animator.speed * c.states[static_cast<size_t>(target)].speed /
                                                       animatorStateLength(c, target, params));
            } else {
                enterState(c, inst.machine, target);
            }
            stateMotion(inst, target).eventsStarted = false;
        }
    }
    if (!local && inst.machine.state < 0 && animator.state == 0) return false;  // the server has not started it yet
    MachineStep step;
    const int before = inst.machine.state, beforeNext = inst.machine.next;
    stepMachine(c, params, inst.machine, dt * animator.speed, [&](int s) { return animatorStateLength(c, s, params); }, local, step);
    for (const MachineStep::Event& ev : step.events)  // cosmetic events here; a local machine has no server: all of them
        if (local || !c.states[static_cast<size_t>(ev.state)].events[static_cast<size_t>(ev.event)].server)
            emitAnimationEvent(world, eventType_, inst.entity, c, ev.state, ev.event);

    const MachineState& m = inst.machine;
    if (m.state < 0) return false;
    if (m.state != before && m.state != beforeNext) stateMotion(inst, m.state).eventsStarted = false;
    if (m.next >= 0 && m.next != beforeNext) stateMotion(inst, m.next).eventsStarted = false;
    Motion& cur = stateMotion(inst, m.state);
    setStateTime(cur, m.time);
    if (cur.tree) treeCycle(cur, params);
    Motion* next = nullptr;
    float w = 0.0f;
    if (m.next >= 0 && m.fadeDuration > 0.0f) {
        next = &stateMotion(inst, m.next);
        setStateTime(*next, m.nextTime);
        if (next->tree) treeCycle(*next, params);
        w = smooth(std::clamp(m.fade / m.fadeDuration, 0.0f, 1.0f));
    }
    // clip events of the states' clips
    const AnimatorStateDef& stateDef = c.states[static_cast<size_t>(m.state)];
    auto emitFor = [&](const AnimatorStateDef& def) {
        return [&, name = def.name.c_str()](const AnimationClip& clip, const ClipEvent& ev) {
            if (local || !ev.server) emitClipEvent(world, eventType_, inst.entity, clip, ev, name);
        };
    };
    motionEvents(cur, 1.0f - w, emitFor(stateDef));
    if (next) motionEvents(*next, w, emitFor(c.states[static_cast<size_t>(m.next)]));

    if (inst.skeleton) {
        const Skeleton& skeleton = *inst.skeleton;
        auto restPose = [&](std::vector<BoneTransform>& pose) {
            pose.resize(skeleton.bones.size());
            for (size_t i = 0; i < pose.size(); ++i) pose[i] = skeleton.bones[i].rest;
        };
        if (cur.valid()) sampleMotion(cur, skeleton, inst.local, inst.scratch);
        else restPose(inst.local);
        if (next) {
            if (next->valid()) sampleMotion(*next, skeleton, inst.blendFrom, inst.scratch);
            else restPose(inst.blendFrom);
            for (size_t i = 0; i < inst.local.size(); ++i) inst.local[i] = blend(inst.local[i], inst.blendFrom[i], w);
        }
    }
    if (cur.properties || (next && next->properties) || !inst.properties.idle())
        applyProperties(world, inst, cur.valid() ? &cur : nullptr, 1.0f - w, next && next->valid() ? next : nullptr, w, params);
    return inst.skeleton != nullptr;
}

const MachineState* AnimationSystem::machine(EntityId entity) const {
    auto it = index_.find(entity);
    return it == index_.end() || !instances_[it->second].controller ? nullptr : &instances_[it->second].machine;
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
    // fields both sides compute are not sent while a clip drives them
    if (instance_) driven_ = [instance = instance_](EntityId e, ComponentId c, uint64_t mask) { instance->setDrivenFields(e, c, mask); };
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
            if (entry.seen == frame_) continue;  // its animator played above
            entry.seen = frame_;
            auto* player = reinterpret_cast<AnimationPlayer*>(static_cast<uint8_t*>(world.denseData(playerId_)) + i * stride);
            updatePlayer(world, entry, *player, dt);
        }
    }
    for (size_t i = entries_.size(); i-- > 0;)
        if (entries_[i].seen != frame_) removeEntry(world, i);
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
    const bool changed = !entry.started || std::strncmp(entry.clipName, player.clip, sizeof(entry.clipName)) != 0 || entry.clipsAsset != player.clips ||
                         entry.sequence != player.sequence;
    if (changed) {
        const float fade = entry.started ? player.fade : 0.0f;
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
        if (stamp) {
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
    if (!entry.current.valid() && !entry.previous.valid()) {
        if (!entry.properties.idle()) entry.properties.release(world, driven_);
        return;
    }
    if (!entry.current.properties && !entry.previous.properties && !entry.current.events && !entry.previous.events && entry.properties.idle() &&
        !entry.current.tree)
        return;  // nothing for the server to do: no fields, no events (clients pose the bones)
    const AnimationParameters* params = paramsId_ != kInvalidComponent ? static_cast<const AnimationParameters*>(world.get(paramsId_, entry.entity)) : nullptr;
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

Motion& AnimationServerSystem::stateMotion(Entry& entry, int state) {
    if (entry.stateMotions.size() != entry.controller->states.size()) entry.stateMotions.assign(entry.controller->states.size(), Motion{});
    Motion& m = entry.stateMotions[static_cast<size_t>(state)];
    if (m.valid() || m.asset == ~uint64_t{0}) return m;
    const AnimatorStateDef& s = entry.controller->states[static_cast<size_t>(state)];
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
            entry.asset = animator.controller;
        }
        entry.controller = std::move(controller);  // edited while playing: the state stays
        entry.stateMotions.clear();
        entry.generation = generation_;
    }
    const EntityId e = entry.entity;
    const AnimationParameters* params = paramsId_ != kInvalidComponent ? static_cast<const AnimationParameters*>(world.get(paramsId_, e)) : nullptr;
    const AnimatorController& c = *entry.controller;
    MachineStep step;
    stepMachine(c, params, entry.machine, dt * animator.speed, [&](int s) { return animatorStateLength(c, s, params); }, true, step);
    if (step.entered) {
        animator.state = c.states[static_cast<size_t>(step.enteredState)].hash;
        ++animator.sequence;
        if (instance_) animator.startTick = instance_->currentTick() + 1;
        stateMotion(entry, step.enteredState).eventsStarted = false;
    }
    for (const MachineStep::Event& ev : step.events)
        if (c.states[static_cast<size_t>(ev.state)].events[static_cast<size_t>(ev.event)].server) emitAnimationEvent(world, eventType_, e, c, ev.state, ev.event);
    const MachineState& m = entry.machine;
    if (m.state < 0) return;
    Motion& cur = stateMotion(entry, m.state);
    Motion* next = m.next >= 0 && m.fadeDuration > 0.0f ? &stateMotion(entry, m.next) : nullptr;
    if (!cur.properties && !cur.events && !(next && (next->properties || next->events)) && entry.properties.idle()) return;
    setStateTime(cur, m.time);
    if (cur.tree) treeCycle(cur, params);
    float w = 0.0f;
    if (next) {
        setStateTime(*next, m.nextTime);
        if (next->tree) treeCycle(*next, params);
        w = smooth(std::clamp(m.fade / m.fadeDuration, 0.0f, 1.0f));
    }
    auto emitFor = [&](const AnimatorStateDef& def) {
        return [&, name = def.name.c_str()](const AnimationClip& clip, const ClipEvent& ev) {
            if (ev.server) emitClipEvent(world, eventType_, e, clip, ev, name);
        };
    };
    motionEvents(cur, 1.0f - w, emitFor(c.states[static_cast<size_t>(m.state)]));
    if (next) motionEvents(*next, w, emitFor(c.states[static_cast<size_t>(m.next)]));
    if (cur.properties || (next && next->properties) || !entry.properties.idle()) {
        EntityProperties& props = entry.properties;
        props.begin();
        if (cur.valid()) addProperties(cur, 1.0f - w, props);
        if (next && next->valid()) addProperties(*next, w, props);
        PropertySide side;
        side.server = true;
        props.apply(world, e, side, tree_, frame_, driven_);
    }
}

const MachineState* AnimationServerSystem::machine(EntityId entity) const {
    auto it = index_.find(entity);
    return it == index_.end() || !entries_[it->second].controller ? nullptr : &entries_[it->second].machine;
}

const AnimatorController* AnimationServerSystem::controller(EntityId entity) const {
    auto it = index_.find(entity);
    return it == index_.end() ? nullptr : entries_[it->second].controller.get();
}

double AnimationServerSystem::clipTime(EntityId entity) const {
    auto it = index_.find(entity);
    if (it == index_.end() || !entries_[it->second].current.single.clip) return -1.0;
    return entries_[it->second].current.time;
}

}  // namespace me::anim
