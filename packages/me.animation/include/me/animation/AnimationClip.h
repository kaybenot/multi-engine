#pragma once
// Animation clips: Library/Imported/<id>.anim holds every clip of a model file (an FBX / glTF
// may contain several takes), or the one clip of a .clip file (ClipSource.h) compiled by the editor.
// Clips are resampled at a fixed rate, so sampling is two key lookups and a blend per channel. A
// bone track belongs to a bone by name: a clip plays on every skeleton that uses the same bone names
// (e.g. animations exported separately from the model). A property track drives a field of a
// component (a door's Transform, a light's intensity) of the entity that plays the clip or of one of
// its parts (Attachment), found by its AnimationTarget id (docs/design/animation-editing.md).
//
// The file starts with the clips' metadata (names, lengths, flags, events, markers, the addresses of
// property tracks); the property keys follow, then the bone keys. A process that only needs timing
// reads the metadata alone; the server reads the property keys too, never the bones.
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "me/animation/AnimMath.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

struct AnimationTrack {
    std::string bone;
    uint32_t boneHash = 0;
    // Each channel: one key (the channel does not change), one per frame, or none (clips made in the
    // editor: the channel is not animated and the bone keeps its rest value for it).
    std::vector<Vec3> translations;
    std::vector<Quat> rotations;
    std::vector<Vec3> scales;
    // Clips read for sampling only (ClipLoad::Sampling): the channel stays compressed (an index into
    // AnimationClip::packed.channels) and the vector above is empty. -1: not packed.
    int32_t packedTranslations = -1, packedRotations = -1, packedScales = -1;
};

// Bone keys as an .anim file stores them (quantized, only the frames linear interpolation needs), laid out so any
// moment is found without searching: 16-bit words of every channel in one array, and a bit per frame that says which
// frames have a key.
struct PackedKeys {
    struct Channel {
        uint32_t blocks = 0;  // its first block
        uint32_t keys = 0;    // its first word: three a key
        Vec3 lo, step;        // translations and scales: value = lo + step * word (rotations: "smallest three")
    };
    struct Block {  // 32 frames
        uint32_t kept = 0;    // bit f: frame f of the block has a key
        uint32_t before = 0;  // the channel's keys in the blocks before this one
    };
    std::vector<Channel> channels;
    std::vector<Block> blocks;
    std::vector<uint16_t> keys;
};

enum ClipFlags : uint32_t {
    kClipLoop = 1u << 0,          // the take is meant to repeat (default for imported clips)
    kClipAdditive = 1u << 1,      // adds to what plays under it (layers; etap 7)
    kClipRestoreAfter = 1u << 2,  // fields it drives go back to their value from before the clip when it stops
};

// What a property track writes into its field.
enum class PropertyType : uint8_t {
    Float,  // a Float field (4 or 8 bytes)
    Axis,   // one axis of a Vec3 field (PropertyTrack::axis)
    Vec3,
    Quat,
    Bool,   // stepped from here on
    Int,
    UInt,
    Asset,
};
inline bool steppedType(PropertyType t) { return t >= PropertyType::Bool; }
inline uint32_t floatsOf(PropertyType t) { return t == PropertyType::Vec3 ? 3 : t == PropertyType::Quat ? 4 : 1; }
const char* propertyTypeName(PropertyType t);  // "float", "axis", "vec3", "quat", "bool", "int", "uint", "asset"
bool propertyTypeFrom(std::string_view name, PropertyType& out);

// Who computes a field (docs/design/animation-editing.md, "Kto liczy pole").
enum class TrackSide : uint8_t {
    Auto,    // by the field's SyncMode: replicated fields both sides (not sent while driven), others clients
    Client,  // clients only (cosmetic)
    Server,  // the server only (it replicates the result like any change)
    Both,    // both sides
};
const char* trackSideName(TrackSide s);  // "auto", "client", "server", "both"
TrackSide trackSideFrom(std::string_view name);

struct PropertyTrack {
    uint64_t target = 0;    // AnimationTarget::id of the part it drives; 0 = the entity that plays the clip
    std::string label;      // the part's name when the clip was made (editor, logs)
    std::string component;  // "MultiEngine.Transform"
    std::string field;      // "rotation"
    int8_t axis = -1;       // PropertyType::Axis: 0 x, 1 y, 2 z
    TrackSide side = TrackSide::Auto;
    PropertyType type = PropertyType::Float;
    // continuous types: floatsOf(type) floats per frame, frameCount frames (or one: the value does not change)
    std::vector<float> samples;
    // stepped types: the value from each key's time on (times ascending; before the first key: the first value)
    std::vector<float> stepTimes;
    std::vector<uint64_t> stepValues;  // Bool 0/1, Int as int64 bits, UInt, Asset id
};

// An event of a clip ("Opened" at 1.4 s): emitted as AnimationEvent when playback passes it.
struct ClipEvent {
    float time = 0.0f;  // seconds
    std::string name;
    uint32_t nameHash = 0;
    bool server = true;  // gameplay (the server's world) or cosmetic (each client's world)
    float value = 0.0f;  // AnimationEvent::value
    std::string text;    // AnimationEvent::text (short)
};

// A named moment of a clip (FootL / FootR contacts): data for tools and phase matching, never emitted.
struct ClipMarker {
    float time = 0.0f;
    std::string name;
    uint32_t nameHash = 0;
};

// An entry variant (Animation Studio, a .clip's "entries"): when the clip starts right after a given clip, a short
// correction that turns that clip's pose into this clip's start and fades out over `duration` (Inertialization.h:
// EntryCorrection). Per bone: rotation * the clip's rotation and translation + the clip's translation at the start.
struct ClipEntry {
    uint64_t from = 0;         // the clip before it: its file (a .clip, or a model)
    std::string fromName;      // its clip in that file (empty: any)
    uint32_t fromClip = 0;     // nameHash(fromName) (0: any)
    float duration = 0.25f;    // seconds
    struct Bone {
        std::string name;
        uint32_t hash = 0;
        Vec3 translation;
        Quat rotation;
    };
    std::vector<Bone> bones;
};

struct AnimationClip {
    std::string name;
    uint32_t nameHash = 0;
    float duration = 0.0f;    // seconds
    float sampleRate = 30.0f; // frames per second
    uint32_t frameCount = 0;  // keys of animated channels: (frameCount - 1) / sampleRate == duration
    uint32_t flags = kClipLoop;
    // Average horizontal movement of the root (motion) bone in model space, m/s, taken out of the
    // clip on import ("in place"). Game code moves the character; speed / |rootVelocity| is the
    // playback speed at which the feet do not slide.
    Vec3 rootVelocity;
    float eventWeight = 0.5f;  // blending: events come from motions with at least this weight
    std::vector<ClipEvent> events;    // by time
    std::vector<ClipMarker> markers;  // by time
    std::vector<PropertyTrack> properties;  // addresses always; samples unless only the metadata was read
    std::vector<AnimationTrack> tracks;     // bones; empty unless their keys were read
    PackedKeys packed;                      // the tracks' keys when they stay compressed (ClipLoad::Sampling)
    // The part of the body the clip is about (a .clip's "region", file version 4): a humanoid preset of
    // kAnimationMaskPresets and / or bones (each with the bones below it), minus excluded ones. Empty: the whole body.
    // An animator layer without a mask of its own, and an action's clip over a machine, take only these bones.
    std::string regionPreset;
    std::vector<std::string> regionBones, regionExclude;
    bool hasRegion() const { return !regionPreset.empty() || !regionBones.empty(); }
    std::vector<ClipEntry> entries;  // file version 5
    bool loops() const { return (flags & kClipLoop) != 0; }
};

struct AnimationClipSet {
    std::vector<AnimationClip> clips;
    const AnimationClip* find(std::string_view name) const;
};

// What readClips() reads of an .anim file.
enum class ClipLoad : uint8_t {
    Metadata,    // names, lengths, flags, events, markers, property addresses (no keys)
    Properties,  // + property keys (the server: fields it computes)
    All,         // + bone keys, one per frame (tools: they read and change keys)
    Sampling,    // + bone keys as the file stores them, compressed (what plays: sampleClip reads them in place)
};

// 2: rootVelocity. 3: events, markers, property tracks, channels a clip leaves alone. 4: the clip's region. 5: entry
// variants. 6: compressed bone keys (older versions are still read; importers redo them).
inline constexpr uint32_t kClipFileVersion = 6;

// How writeClips stores bone keys (docs/design/animation-stage3.md, clip compression). Compressed: rotations as 48-bit
// "smallest three", translations and scales as 16 bits an axis within the channel's range, and only the frames that
// linear interpolation between the kept ones does not reproduce within the tolerances (measured on the bone's own
// transform). readClips rebuilds one key per frame for tools (ClipLoad::All) and keeps the compressed keys for what
// plays (ClipLoad::Sampling); sampleClip reads both, with the same result within the tolerances.
struct ClipCompression {
    bool enabled = true;
    float rotation = 0.0005f;     // radians a key may turn away from the original (0.03 degrees)
    float translation = 0.0002f;  // meters (0.2 mm)
    float scale = 0.0005f;        // of the scale's value
    static ClipCompression off() {
        ClipCompression c;
        c.enabled = false;
        return c;
    }
};
// What compression did to one clip set (writeClips): the bone keys' bytes as raw floats and as written.
struct ClipCompressionStats {
    size_t rawBytes = 0, writtenBytes = 0;
    size_t frames = 0, keptKeys = 0;  // animated channel frames, and the keys kept of them
};
bool writeClips(const std::filesystem::path& path, const AnimationClipSet& set, std::string* error = nullptr,
                const ClipCompression& compression = {}, ClipCompressionStats* stats = nullptr);
// Format version of an .anim file (0 if it is not one): importers redo older files.
uint32_t clipFileVersion(const std::filesystem::path& path);
bool readClips(const std::filesystem::path& path, AnimationClipSet& set, ClipLoad load, std::string* error = nullptr);
// metadataOnly: names, durations and flags without key data (tracks stay empty).
inline bool readClips(const std::filesystem::path& path, AnimationClipSet& set, bool metadataOnly = false, std::string* error = nullptr) {
    return readClips(path, set, metadataOnly ? ClipLoad::Metadata : ClipLoad::All, error);
}

// Which bone each track of a clip drives on a skeleton (-1: no such bone): computed once per
// (clip, skeleton) pair.
std::vector<int> mapTracks(const AnimationClip& clip, const Skeleton& skeleton);

// Where `time` falls between the clip's frames: frames i0, i1 and the blend a between them (time
// wrapped for looping, clamped otherwise).
struct ClipFrame {
    uint32_t i0 = 0, i1 = 0;
    float a = 0.0f;
    float time = 0.0f;  // the wrapped / clamped time
};
ClipFrame clipFrame(const AnimationClip& clip, float time, bool loop);

// The local pose of a clip at `time` (seconds; wrapped for looping, clamped otherwise). Bones the
// clip does not drive get the skeleton's rest transform. `pose` is resized to the bone count.
// An additive clip (kClipAdditive) comes out added to the rest pose, or with `asDelta` as its changes
// (bones it does not drive: no change) for an additive layer to add (addPose).
void sampleClip(const AnimationClip& clip, const std::vector<int>& trackToBone, const Skeleton& skeleton, float time, bool loop,
                std::vector<BoneTransform>& pose, bool asDelta = false);

// Like sampleClip, over a pose already there: only the channels the clip has are written (an override layer:
// bones of its mask its clip does not move keep what the layers under it set). Not for additive clips.
void sampleClipOver(const AnimationClip& clip, const std::vector<int>& trackToBone, float time, bool loop, std::vector<BoneTransform>& pose);

// A change (an additive clip's sample) added to a pose with a weight: rotation base * slerp(1, d, w),
// translation base + d * w, scale base * lerp(1, d, w).
BoneTransform addPose(const BoneTransform& base, const BoneTransform& delta, float weight);
// The change from `reference` to `pose` (what addPose adds back).
BoneTransform poseDelta(const BoneTransform& reference, const BoneTransform& pose);

// A continuous property track at a frame position: floatsOf(type) floats into `out` (Quat: normalized).
void sampleProperty(const PropertyTrack& track, const ClipFrame& frame, float* out);
// A stepped property track at a time (seconds, already wrapped / clamped).
uint64_t sampleStepped(const PropertyTrack& track, float time);

// Local poses -> model-space bone matrices (parents first).
void localToModel(const Skeleton& skeleton, const std::vector<BoneTransform>& local, std::vector<Mat34>& model);

// Model-space bounds of the posed mesh from the bones' boxes (false if no bone has one).
bool posedBounds(const Skeleton& skeleton, const std::vector<Mat34>& model, Vec3& min, Vec3& max);

}  // namespace me::anim
