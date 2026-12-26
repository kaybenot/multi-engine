#pragma once
// Property tracks at run time: where a track of a clip writes (binding), mixing the motions that play
// on an entity (cross-fades, blend trees, animator states) and writing the result into the fields.
// Used by the client's AnimationSystem and the server's AnimationServerSystem alike.
//
// A binding turns a track's address (target, component, field, axis) into an entity, a ComponentId
// and an offset once per (clip, entity); every frame only the remembered position in the component's
// dense pool is checked (O(1)). Nothing is looked up by name while playing.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/animation/AnimationClip.h"
#include "me/world/World.h"

namespace me::anim {

// Who computes in this world (docs/design/animation-editing.md, "Kto liczy pole").
struct PropertySide {
    bool server = false;  // a server world
    bool local = false;   // an entity of a client world no server knows: everything is computed here
};
// Whether this side computes a field.
bool computesField(const PropertySide& side, TrackSide trackSide, const ComponentDesc& component, const FieldDesc& field);

// Children of entities by Attachment, built once per frame when an address has to be resolved.
class AttachmentIndex {
public:
    void invalidate() { built_ = false; }
    // The entity with AnimationTarget id `target` in the tree under `root` (Attachment, any depth;
    // the root itself counts), kInvalidEntity when none.
    EntityId find(const World& world, EntityId root, uint64_t target);

private:
    void build(const World& world);
    bool built_ = false;
    std::unordered_map<EntityId, std::vector<EntityId>> children_;
    std::vector<EntityId> queue_;
};

// The fields one entity's clips drive, with what this frame's motions want in them.
class EntityProperties {
public:
    // Called with (entity, component, field bits) whenever the set of fields that are driven and computed
    // by both sides changes for a component (server: MapInstance::setDrivenFields; client: Transform parts).
    using DrivenChanged = std::function<void(EntityId, ComponentId, uint64_t)>;

    // The slot of each property track of a clip on this entity (made once per clip; -1: not computed here).
    // `set` keeps the clip alive while it is remembered.
    const std::vector<int16_t>& slotsOf(const std::shared_ptr<const AnimationClipSet>& set, const AnimationClip& clip);

    // ---- one frame: begin, add every motion that plays, apply
    // The usual case in one pass: a single motion at full weight, every field already bound and
    // computed here (no mixing to do). False: nothing was written, use begin / add / apply.
    bool writeDirect(World& world, const AnimationClip& clip, const std::vector<int16_t>& slots, float time, bool loop, uint64_t frame);
    void begin();
    // A motion's contribution: the clip at `time` (wrapped / clamped by `loop`), with `weight`.
    void add(const AnimationClip& clip, const std::vector<int16_t>& slots, float time, bool loop, float weight);
    // Resolves what is not bound yet (and re-checks targets in the tree every so often), writes the
    // mix into the fields and reports changes of the driven fields.
    void apply(World& world, EntityId root, const PropertySide& side, AttachmentIndex& tree, uint64_t frame, const DrivenChanged& driven);
    // The entity stops playing clips with properties: fields of "restore" clips go back, nothing stays driven.
    void release(World& world, const DrivenChanged& driven);
    bool empty() const { return slots_.empty(); }
    // Nothing is written by it now (no field driven): an entity whose motions have no properties can skip it.
    bool idle() const;
    size_t slotCount() const { return slots_.size(); }
    // Whether any slot could not be resolved (missing target, component or field).
    bool missing() const;

    // ---- the editor (preview): the slots. A slot is what one frame touches (one cache line); where it
    // points and what it held before the clip are in its SlotInfo (same index).
    struct Slot {
        float acc[4] = {};  // this frame's weighted sum
        float weight = 0.0f;
        float stepWeight = -1.0f;
        uint64_t step = 0;
        EntityId entity = kInvalidEntity;  // binding
        int32_t dense = -1;
        uint32_t offset = 0;
        uint32_t stride = 0;
        ComponentId componentId = kInvalidComponent;
        uint8_t size = 0;
        uint8_t fieldIndex = 0;
        PropertyType type = PropertyType::Float;
        bool resolved = false;  // tried
        bool bound = false;     // points at memory
        bool computed = false;  // this side computes it
        bool driven = false;    // computed by both sides (not sent by the server)
        bool active = false;    // written in the last frame
        bool restore = false;   // a contributing clip restores it afterwards
        bool shape = false;     // a blend shape's weight (track on MultiEngine.BlendShapes, field = its name): `offset` is the
                                // name's hash, the value goes to me::BlendShapeWeights, on clients only
    };
    struct SlotInfo {
        uint64_t target = 0;
        std::string component, field;
        int8_t axis = -1;
        TrackSide side = TrackSide::Auto;
        std::string clip;  // the clip it came from first (warnings)
        uint8_t original[16] = {};  // its value before the clip wrote it
    };
    const std::vector<Slot>& slots() const { return slots_; }
    const std::vector<SlotInfo>& slotInfo() const { return infos_; }

    // ---- the editor's preview (ClipPreview): every field goes back to its own value when no track drives it,
    // the own values can be put back (and changed) while the preview stays
    void setRestoreAll(bool on) { restoreAll_ = on; }
    void restoreAll(World& world);      // the fields' own values back, nothing driven any more
    void writeOriginals(World& world);  // the own values into the fields (the slots stay as they are)
    void showShapes(World& world);      // after writeOriginals(): the blend shapes' weights of the last apply() again
    uint8_t* fieldMemory(World& world, size_t slot);  // where a slot writes (null: not bound, or a blend shape)
    void setOriginal(size_t slot, const uint8_t* bytes);

private:
    int16_t slotFor(const PropertyTrack& track, const AnimationClip& clip);
    bool resolve(World& world, EntityId root, const PropertySide& side, AttachmentIndex& tree, size_t index);
    uint8_t* memory(World& world, Slot& s);
    static void writeContinuousValue(const Slot& s, uint8_t* p, const float* v);
    void reportDriven(const DrivenChanged& driven);

    struct ClipMap {
        std::shared_ptr<const AnimationClipSet> set;
        const AnimationClip* clip = nullptr;
        std::vector<int16_t> slots;
    };
    std::vector<ClipMap> maps_;
    std::vector<Slot> slots_;
    std::vector<SlotInfo> infos_;
    struct Driven {
        EntityId entity;
        ComponentId component;
        uint64_t mask;
    };
    std::vector<Driven> driven_, drivenScratch_;
    uint64_t nextCheck_ = 0;  // frame of the next re-check of targets in the tree
    bool needsResolve_ = false;
    bool ready_ = false;  // writeDirect may be used
    bool restoreAll_ = false;
};

}  // namespace me::anim
