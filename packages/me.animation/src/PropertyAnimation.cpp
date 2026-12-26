#include "me/animation/PropertyAnimation.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_set>

#include "me/animation/AnimationComponents.h"
#include "me/animation/ClipSource.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/rendering/BlendShapes.h"
#include "me/world/Builtins.h"

namespace me::anim {

namespace {

constexpr uint64_t kRecheckFrames = 30;  // targets in the tree are looked up again this often

// One warning per (clip, address) for the whole process: 100 doors with a broken clip log once.
void warnOnce(const std::string& key, const std::string& message) {
    static std::mutex mutex;
    static std::unordered_set<std::string> seen;
    {
        std::lock_guard lock(mutex);
        if (!seen.insert(key).second) return;
    }
    logWarn("animation: {}", message);
}

uint32_t valueSize(PropertyType t, uint32_t fieldSize) {
    switch (t) {
        case PropertyType::Axis: return 4;
        case PropertyType::Vec3: return 12;
        case PropertyType::Quat: return 16;
        default: return std::min<uint32_t>(fieldSize, 8);
    }
}
}  // namespace

bool computesField(const PropertySide& side, TrackSide trackSide, const ComponentDesc& component, const FieldDesc& field) {
    if (side.local) return true;
    switch (trackSide) {
        case TrackSide::Both: return true;
        case TrackSide::Client: return !side.server;
        case TrackSide::Server: return side.server;
        case TrackSide::Auto:
        default:
            if (field.mode != SyncMode::None) return true;  // both sides; the server does not send it while driven
            // not replicated: clients (cosmetic); the server only for components no client is told about
            return side.server ? !component.replicated() : true;
    }
}

// ------------------------------------------------------------------ tree

namespace {
// Resolved once per registry instead of by name at every lookup (me/world/ComponentRegistry.h).
struct TreeComponents {
    TreeComponents() = default;
    explicit TreeComponents(const ComponentRegistry& r) : attachment(r, kAttachmentName), target(r, kAnimationTargetName) {}
    ComponentHandle<Attachment> attachment;
    ComponentHandle<AnimationTarget> target;
};
}  // namespace

void AttachmentIndex::build(const World& world) {
    children_.clear();
    const ComponentId attachmentId = resolvedComponents<TreeComponents>(world.registry()).attachment.id;
    if (attachmentId != kInvalidComponent)
        world.forEachWith(attachmentId, [&](EntityId e, const void* data) {
            const auto* a = static_cast<const Attachment*>(data);
            if (a->parent != kInvalidEntity && a->parent != e) children_[a->parent].push_back(e);
        });
    built_ = true;
}

EntityId AttachmentIndex::find(const World& world, EntityId root, uint64_t target) {
    const ComponentId targetId = resolvedComponents<TreeComponents>(world.registry()).target.id;
    if (targetId == kInvalidComponent || target == 0) return kInvalidEntity;
    if (!built_) build(world);
    queue_.clear();
    queue_.push_back(root);
    for (size_t i = 0; i < queue_.size() && queue_.size() < 4096; ++i) {
        const EntityId e = queue_[i];
        if (const auto* t = static_cast<const AnimationTarget*>(world.get(targetId, e)); t && t->id == target) return e;
        if (auto it = children_.find(e); it != children_.end())
            for (EntityId c : it->second)
                if (std::find(queue_.begin(), queue_.end(), c) == queue_.end()) queue_.push_back(c);
    }
    return kInvalidEntity;
}

// ------------------------------------------------------------------ slots

int16_t EntityProperties::slotFor(const PropertyTrack& track, const AnimationClip& clip) {
    for (size_t i = 0; i < infos_.size(); ++i) {
        const SlotInfo& a = infos_[i];
        if (a.target == track.target && a.axis == track.axis && a.component == track.component && a.field == track.field) {
            if (clip.flags & kClipRestoreAfter) slots_[i].restore = true;
            return static_cast<int16_t>(i);
        }
    }
    if (slots_.size() >= 32000) return -1;
    Slot s;
    s.type = track.type;
    s.restore = (clip.flags & kClipRestoreAfter) != 0;
    s.shape = track.component == kBlendShapesName;
    if (s.shape) s.offset = blendShapeHash(track.field);
    slots_.push_back(s);
    SlotInfo a;
    a.target = track.target;
    a.component = track.component;
    a.field = track.field;
    a.axis = track.axis;
    a.side = track.side;
    a.clip = clip.name;
    infos_.push_back(std::move(a));
    needsResolve_ = true;
    return static_cast<int16_t>(slots_.size() - 1);
}

const std::vector<int16_t>& EntityProperties::slotsOf(const std::shared_ptr<const AnimationClipSet>& set, const AnimationClip& clip) {
    for (ClipMap& m : maps_)
        if (m.clip == &clip) return m.slots;
    if (maps_.size() >= 16) maps_.erase(maps_.begin());  // clips played long ago
    ClipMap m;
    m.set = set;
    m.clip = &clip;
    m.slots.reserve(clip.properties.size());
    for (const PropertyTrack& t : clip.properties) {
        int16_t slot = slotFor(t, clip);
        // a track whose type does not match the slot's (two clips disagree): left out
        if (slot >= 0 && slots_[static_cast<size_t>(slot)].type != t.type) slot = -1;
        m.slots.push_back(slot);
    }
    maps_.push_back(std::move(m));
    return maps_.back().slots;
}

bool EntityProperties::idle() const {
    for (const Slot& s : slots_)
        if (s.active) return false;
    return true;
}

bool EntityProperties::missing() const {
    for (const Slot& s : slots_)
        if (s.resolved && !s.bound) return true;
    return false;
}

bool EntityProperties::writeDirect(World& world, const AnimationClip& clip, const std::vector<int16_t>& slots, float time, bool loop, uint64_t frame) {
    if (!ready_ || frame >= nextCheck_ || needsResolve_ || slots.size() != slots_.size()) return false;
    const ClipFrame f = clipFrame(clip, time, loop);
    const size_t n = std::min(slots.size(), clip.properties.size());
    for (size_t k = 0; k < n; ++k) {
        const int16_t index = slots[k];
        if (index < 0) continue;
        Slot& s = slots_[static_cast<size_t>(index)];
        if (!s.computed) continue;  // the other side computes it
        if (s.shape) {
            if (!world.alive(s.entity)) return false;
            float v[4];
            sampleProperty(clip.properties[k], f, v);
            s.acc[0] = v[0];
            s.weight = 1.0f;
            BlendShapeWeights::instance().setClip(&world, s.entity, s.offset, v[0], 1.0f);
            continue;
        }
        uint8_t* p = memory(world, s);
        if (!p) return false;  // moved away: the slow path finds it again (this frame's values are written there)
        const PropertyTrack& track = clip.properties[k];
        if (steppedType(track.type)) {
            const uint64_t v = sampleStepped(track, f.time);
            std::memcpy(p, &v, s.size);
            continue;
        }
        float v[4];
        sampleProperty(track, f, v);
        writeContinuousValue(s, p, v);
    }
    return true;
}

void EntityProperties::begin() {
    for (Slot& s : slots_) {
        s.acc[0] = s.acc[1] = s.acc[2] = s.acc[3] = 0.0f;
        s.weight = 0.0f;
        s.stepWeight = -1.0f;
    }
}

void EntityProperties::add(const AnimationClip& clip, const std::vector<int16_t>& slots, float time, bool loop, float weight) {
    if (weight <= 0.0f) return;
    const ClipFrame frame = clipFrame(clip, time, loop);
    const size_t n = std::min(slots.size(), clip.properties.size());
    for (size_t k = 0; k < n; ++k) {
        const int16_t index = slots[k];
        if (index < 0) continue;
        Slot& s = slots_[static_cast<size_t>(index)];
        if (s.resolved && !s.computed) continue;  // the other side computes it
        const PropertyTrack& track = clip.properties[k];
        if (steppedType(track.type)) {
            if (track.stepValues.empty()) continue;
            if (weight > s.stepWeight) {
                s.step = sampleStepped(track, frame.time);
                s.stepWeight = weight;
            }
            s.weight += weight;
            continue;
        }
        float v[4];
        sampleProperty(track, frame, v);
        if (track.type == PropertyType::Quat) {
            if (s.weight > 0.0f && s.acc[0] * v[0] + s.acc[1] * v[1] + s.acc[2] * v[2] + s.acc[3] * v[3] < 0.0f)
                v[0] = -v[0], v[1] = -v[1], v[2] = -v[2], v[3] = -v[3];
            for (int c = 0; c < 4; ++c) s.acc[c] += v[c] * weight;
        } else {
            const uint32_t count = floatsOf(track.type);
            for (uint32_t c = 0; c < count; ++c) s.acc[c] += v[c] * weight;
        }
        s.weight += weight;
    }
}

bool EntityProperties::resolve(World& world, EntityId root, const PropertySide& side, AttachmentIndex& tree, size_t index) {
    Slot& s = slots_[index];
    SlotInfo& a = infos_[index];
    s.resolved = true;
    s.bound = false;
    const std::string key = a.clip + "|" + targetToString(a.target) + "|" + a.component + "." + a.field;
    const EntityId entity = a.target == 0 ? root : tree.find(world, root, a.target);
    if (entity == kInvalidEntity) {
        warnOnce(key, "clip '" + a.clip + "': no part with AnimationTarget " + targetToString(a.target) + " under entity " + std::to_string(root) +
                          " (track " + a.component + "." + a.field + " skipped)");
        return false;
    }
    if (s.shape) {  // (the entity needs no component for it, and a mesh without the shape ignores it)
        if (s.active && s.entity != entity) BlendShapeWeights::instance().setClip(&world, s.entity, s.offset, 0.0f, 0.0f);
        s.entity = entity;
        s.size = sizeof(float);
        s.computed = s.type == PropertyType::Float && (side.local || !side.server);
        s.bound = s.computed;
        return true;
    }
    const ComponentRegistry& reg = world.registry();
    const ComponentDesc* desc = reg.find(a.component);
    if (!desc) return false;  // not in this process (a client's component on the server, ...): nothing to do here
    const FieldDesc* field = nullptr;
    for (size_t i = 0; i < desc->fields.size(); ++i)
        if (desc->fields[i].name == a.field) {
            field = &desc->fields[i];
            s.fieldIndex = static_cast<uint8_t>(i);
        }
    PropertyType type = PropertyType::Float;
    if (!field || !animatableField(a.component, *field, type) ||
        !(type == s.type || (s.type == PropertyType::Axis && type == PropertyType::Vec3 && a.axis >= 0 && a.axis < 3))) {
        warnOnce(key, "clip '" + a.clip + "': " + a.component + "." + a.field + (field ? " has another type" : " does not exist") + " (track skipped)");
        return false;
    }
    s.computed = computesField(side, a.side, *desc, *field);
    s.driven = s.computed && !side.local && field->mode != SyncMode::None &&
               (!side.server || a.side == TrackSide::Auto || a.side == TrackSide::Both);
    if (!s.computed) return true;  // resolved: the other side computes it
    s.entity = entity;
    s.componentId = desc->id;
    s.offset = field->offset + (s.type == PropertyType::Axis ? static_cast<uint32_t>(a.axis) * 4u : 0u);
    s.size = static_cast<uint8_t>(valueSize(s.type, field->size));
    s.stride = desc->stride;
    s.dense = static_cast<int32_t>(world.denseIndex(desc->id, entity));
    if (s.dense < 0) {
        warnOnce(key + "|c", "clip '" + a.clip + "': entity " + std::to_string(entity) + " has no " + a.component + " (track skipped)");
        return false;
    }
    s.bound = true;
    if (!s.active) {  // what it was before the clip wrote it
        if (uint8_t* mem = memory(world, s)) std::memcpy(a.original, mem, std::min<uint32_t>(s.size, 16));
    }
    return true;
}

uint8_t* EntityProperties::memory(World& world, Slot& s) {
    const std::vector<EntityId>& dense = world.entitiesWith(s.componentId);
    if (s.dense < 0 || static_cast<size_t>(s.dense) >= dense.size() || dense[static_cast<size_t>(s.dense)] != s.entity) {
        s.dense = static_cast<int32_t>(world.denseIndex(s.componentId, s.entity));  // moved (swap-remove) or gone
        if (s.dense < 0) {
            s.bound = false;
            s.resolved = false;
            needsResolve_ = true;
            return nullptr;
        }
    }
    return static_cast<uint8_t*>(world.denseData(s.componentId)) + static_cast<size_t>(s.dense) * s.stride + s.offset;
}

void EntityProperties::writeContinuousValue(const Slot& s, uint8_t* p, const float* v) {
    if (s.type == PropertyType::Float && s.size == 8) {
        const double d = v[0];
        std::memcpy(p, &d, 8);
        return;
    }
    std::memcpy(p, v, size_t{floatsOf(s.type)} * 4);
}

namespace {
void readValue(const EntityProperties::Slot& s, const uint8_t* p, float* out) {
    if (s.type == PropertyType::Float && s.size == 8) {
        double d;
        std::memcpy(&d, p, 8);
        out[0] = static_cast<float>(d);
        return;
    }
    std::memcpy(out, p, size_t{floatsOf(s.type)} * 4);
}

void writeContinuous(const EntityProperties::Slot& s, uint8_t* p, const float* v) {
    if (s.type == PropertyType::Float && s.size == 8) {
        const double d = v[0];
        std::memcpy(p, &d, 8);
        return;
    }
    std::memcpy(p, v, size_t{floatsOf(s.type)} * 4);
}

uint64_t readStepped(const EntityProperties::Slot& s, const uint8_t* p) {
    uint64_t v = 0;
    std::memcpy(&v, p, s.size);
    return v;
}
}  // namespace

void EntityProperties::apply(World& world, EntityId root, const PropertySide& side, AttachmentIndex& tree, uint64_t frame,
                             const DrivenChanged& driven) {
    const bool recheck = frame >= nextCheck_;
    if (needsResolve_ || recheck) {
        needsResolve_ = false;
        for (size_t i = 0; i < slots_.size(); ++i) {
            const Slot& s = slots_[i];
            if (!s.resolved || (recheck && (infos_[i].target != 0 || !s.bound))) resolve(world, root, side, tree, i);
        }
        if (recheck) nextCheck_ = frame + kRecheckFrames;
    }
    for (size_t i = 0; i < slots_.size(); ++i) {
        Slot& s = slots_[i];
        if (!s.bound || !s.computed) continue;
        if (s.shape) {  // always over what is beneath, as much as the motions weigh
            if (!world.alive(s.entity)) {
                s.bound = s.resolved = s.active = false;
                needsResolve_ = true;
            } else if (s.weight > 0.0f || s.active) {
                s.active = s.weight > 0.0f;
                if (s.active) s.acc[0] /= s.weight;
                BlendShapeWeights::instance().setClip(&world, s.entity, s.offset, s.acc[0], s.weight);
            }
            continue;
        }
        uint8_t* p = memory(world, s);
        if (!p) continue;
        if (s.weight <= 0.0f) {  // no motion has it any more
            if (s.active && (s.restore || restoreAll_)) std::memcpy(p, infos_[i].original, s.size);
            s.active = false;
            continue;
        }
        if (!s.active) std::memcpy(infos_[i].original, p, std::min<uint32_t>(s.size, 16));  // starts being driven now
        s.active = true;
        if (steppedType(s.type)) {
            uint64_t v = s.step;
            if (s.restore && 1.0f - s.weight > s.stepWeight) v = readStepped(s, infos_[i].original);
            std::memcpy(p, &v, s.size);
            continue;
        }
        float v[4] = {s.acc[0], s.acc[1], s.acc[2], s.acc[3]};
        float total = s.weight;
        if (s.restore && s.weight < 1.0f) {  // the rest of the weight goes to the value from before
            float o[4] = {0, 0, 0, 1};
            readValue(s, infos_[i].original, o);
            const float w = 1.0f - s.weight;
            if (s.type == PropertyType::Quat && v[0] * o[0] + v[1] * o[1] + v[2] * o[2] + v[3] * o[3] < 0.0f) o[0] = -o[0], o[1] = -o[1], o[2] = -o[2], o[3] = -o[3];
            for (uint32_t c = 0; c < floatsOf(s.type); ++c) v[c] += o[c] * w;
            total = 1.0f;
        }
        if (s.type == PropertyType::Quat) {
            const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3]);
            if (len < 1e-8f) continue;
            for (float& c : v) c /= len;
        } else if (total != 1.0f) {
            for (uint32_t c = 0; c < floatsOf(s.type); ++c) v[c] /= total;  // keep: the motions that have it share the weight
        }
        writeContinuous(s, p, v);
    }
    // the next frames may take the one-pass path while one motion plays: every slot bound, active, computed
    ready_ = true;
    for (const Slot& s : slots_) ready_ = ready_ && ((s.resolved && !s.computed) || (s.bound && s.computed && s.active));
    reportDriven(driven);
}

void EntityProperties::release(World& world, const DrivenChanged& driven) {
    for (size_t i = 0; i < slots_.size(); ++i) {
        Slot& s = slots_[i];
        if (!s.active) continue;
        if (s.shape) BlendShapeWeights::instance().setClip(&world, s.entity, s.offset, 0.0f, 0.0f);
        else if (s.restore && s.bound)
            if (uint8_t* p = memory(world, s)) std::memcpy(p, infos_[i].original, s.size);
        s.active = false;
    }
    ready_ = false;
    reportDriven(driven);
}

void EntityProperties::restoreAll(World& world) {
    for (size_t i = 0; i < slots_.size(); ++i) {
        Slot& s = slots_[i];
        if (s.active && s.shape) BlendShapeWeights::instance().setClip(&world, s.entity, s.offset, 0.0f, 0.0f);
        else if (s.active && s.bound)
            if (uint8_t* p = memory(world, s)) std::memcpy(p, infos_[i].original, s.size);
        s.active = false;
    }
    ready_ = false;
}

void EntityProperties::writeOriginals(World& world) {
    for (size_t i = 0; i < slots_.size(); ++i) {
        Slot& s = slots_[i];
        if (s.active && s.shape) BlendShapeWeights::instance().setClip(&world, s.entity, s.offset, 0.0f, 0.0f);
        else if (s.active && s.bound)
            if (uint8_t* p = memory(world, s)) std::memcpy(p, infos_[i].original, s.size);
    }
}

void EntityProperties::showShapes(World& world) {
    for (const Slot& s : slots_)
        if (s.active && s.shape) BlendShapeWeights::instance().setClip(&world, s.entity, s.offset, s.acc[0], s.weight);
}

uint8_t* EntityProperties::fieldMemory(World& world, size_t slot) {
    if (slot >= slots_.size() || !slots_[slot].bound || slots_[slot].shape) return nullptr;
    return memory(world, slots_[slot]);
}

void EntityProperties::setOriginal(size_t slot, const uint8_t* bytes) {
    if (slot < slots_.size()) std::memcpy(infos_[slot].original, bytes, std::min<size_t>(slots_[slot].size, 16));
}

void EntityProperties::reportDriven(const DrivenChanged& driven) {
    if (!driven && driven_.empty()) return;  // nobody listens (a world without a host)
    drivenScratch_.clear();
    for (const Slot& s : slots_) {
        if (!s.active || !s.driven || s.fieldIndex >= 64) continue;
        auto it = std::find_if(drivenScratch_.begin(), drivenScratch_.end(),
                               [&](const Driven& d) { return d.entity == s.entity && d.component == s.componentId; });
        if (it == drivenScratch_.end()) drivenScratch_.push_back({s.entity, s.componentId, uint64_t{1} << s.fieldIndex});
        else it->mask |= uint64_t{1} << s.fieldIndex;
    }
    if (drivenScratch_.size() == driven_.size() &&
        std::equal(drivenScratch_.begin(), drivenScratch_.end(), driven_.begin(),
                   [](const Driven& a, const Driven& b) { return a.entity == b.entity && a.component == b.component && a.mask == b.mask; }))
        return;
    if (driven) {
        for (const Driven& old : driven_) {  // no longer driven
            const bool still = std::any_of(drivenScratch_.begin(), drivenScratch_.end(),
                                           [&](const Driven& d) { return d.entity == old.entity && d.component == old.component; });
            if (!still) driven(old.entity, old.component, 0);
        }
        for (const Driven& d : drivenScratch_) {
            const auto it = std::find_if(driven_.begin(), driven_.end(), [&](const Driven& o) { return o.entity == d.entity && o.component == d.component; });
            if (it == driven_.end() || it->mask != d.mask) driven(d.entity, d.component, d.mask);
        }
    }
    driven_.swap(drivenScratch_);
}

}  // namespace me::anim
