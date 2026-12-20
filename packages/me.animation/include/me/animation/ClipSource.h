#pragma once
// The source of a clip made in the editor: Assets/**/<name>.clip, readable JSON (good diffs in git).
// Curves of keys (time, value, tangents, interpolation) for bone channels and component fields,
// events and markers. The editor compiles it into Library/Imported/<id>.anim (compileClip), which is
// what every process plays; the source is only read by the editor and tools.
// Format: docs/design/animation-editing.md, "Źródło .clip".
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/animation/AnimationClip.h"
#include "me/assets/AssetDatabase.h"
#include "me/world/ComponentRegistry.h"

namespace me::anim {

enum class Interpolation : uint8_t { Constant, Linear, Cubic };
// How a key's tangents are set: Clamped (default: smooth, no overshoot, flat at extremes and at the
// ends), Auto (smooth through the neighbours), Free (one tangent, set by hand), Broken (in and out
// set separately).
enum class TangentMode : uint8_t { Clamped, Auto, Free, Broken };
const char* interpolationName(Interpolation i);
const char* tangentModeName(TangentMode m);

struct CurveKey {
    float time = 0.0f;   // seconds
    float value = 0.0f;  // stepped curves: Bool 0 / 1, Int / UInt whole numbers
    float inTangent = 0.0f, outTangent = 0.0f;  // value units per second
    // How far the handles reach into the segment (share of its length, 0..1). 1/3 each: a plain
    // Hermite curve; other values bend it (weighted tangents).
    float inWeight = 1.0f / 3.0f, outWeight = 1.0f / 3.0f;
    Interpolation interpolation = Interpolation::Cubic;  // of the segment that starts at this key
    TangentMode tangent = TangentMode::Clamped;
    uint64_t asset = 0;  // Asset curves: the asset id (value unused)
};

struct Curve {
    std::vector<CurveKey> keys;  // by time

    bool empty() const { return keys.empty(); }
    // The value at a time (before the first key: its value; after the last: the last value).
    float evaluate(float time) const;
    // Asset / stepped curves: the key in effect at a time (-1: none).
    int keyAt(float time) const;
    // Auto / Clamped keys take their tangents from their neighbours (call after keys change).
    void updateTangents();
    // Adds a key or replaces the one at (almost) the same time; returns its index. Tangents updated.
    int setKey(float time, float value, float snap = 1e-4f);
    void sort();
};

enum class BoneChannel : uint8_t { Position, Rotation, Scale };
// How a track of a correction layer (a clip with a base) changes the base: Additive adds to it (rotations
// turn further, positions move by the value, scales multiply), Override replaces it with `weight`.
enum class LayerMode : uint8_t { Additive, Override };
enum class RotationMode : uint8_t { Euler, Quaternion };
// How a quaternion track goes from key to key: Curves = each of x, y, z, w on its own curve, normalized
// (motion capture: a key every frame); Slerp = as rotations (the key's interpolation: Constant holds, Linear
// slerps, Cubic runs a squad through the neighbours). Keys of a Slerp track are at the same times on all four.
enum class QuatInterp : uint8_t { Curves, Slerp };
const char* boneChannelName(BoneChannel c);  // "position", "rotation", "scale"

struct SourceTrack {
    // a bone channel...
    std::string bone;  // not empty: a bone track
    BoneChannel channel = BoneChannel::Rotation;
    // ...or a field of a component
    uint64_t target = 0;    // AnimationTarget id; 0 = the entity that plays the clip ("self")
    std::string label;      // the target's name (editor, readable diffs)
    std::string component;  // "MultiEngine.Transform"
    std::string field;      // "rotation"
    int8_t axis = -1;       // one axis of a Vec3 (type Axis)
    PropertyType type = PropertyType::Float;
    TrackSide side = TrackSide::Auto;
    // Rotations (bone rotations, Quat fields): Euler = 3 curves in degrees (x pitch, y yaw, z roll, the
    // engine's order: quatFromYawPitchRoll), unwrapped so they never jump by 360; Quaternion = 4 curves
    // x, y, z, w (motion capture).
    RotationMode rotation = RotationMode::Euler;
    QuatInterp interp = QuatInterp::Curves;  // quaternion tracks only ("interp": "slerp")
    std::vector<Curve> curves;  // curveCount() of them; an empty curve is not animated (0, scale 1)
    // A correction layer's track (ClipSource::base): how it changes the base, how much and when (seconds; `to`
    // < 0: the end), ramped in and out over `blend` seconds. Ignored by clips without a base.
    LayerMode mode = LayerMode::Additive;
    float weight = 1.0f;
    float from = 0.0f, to = -1.0f;
    float blend = 0.2f;
    bool muted = false;   // left out when compiled (the editor's mute)
    bool locked = false;  // the editor does not change its keys
    bool hidden = false;  // the editor does not show it

    bool isBone() const { return !bone.empty(); }
    bool isRotation() const { return isBone() ? channel == BoneChannel::Rotation : type == PropertyType::Quat; }
    uint32_t curveCount() const;
    std::string displayName() const;  // "Hips.rotation", "Door/Transform.rotation", "Lamp/PointLight.intensity"
};

// The clip a correction layer changes: a clip of an imported model file, by name.
struct ClipBase {
    uint64_t model = 0;
    std::string clip;
    bool valid() const { return model != 0; }
};

// Where a clip converted from an import came from ("source"): the model file and its take, a hash of the
// take as imported and a hash of the clip as it was written (CurveTools.h: clipContentHash). A clip whose content
// no longer matches clipHash was edited, so a new import keeps it; pendingTakeHash is the hash of a newer take the
// user has not taken over yet (the studio offers Replace or Keep mine). ClipConversion.h.
struct ClipOrigin {
    uint64_t model = 0;
    std::string take;
    uint64_t takeHash = 0, clipHash = 0;
    uint64_t pendingTakeHash = 0;  // 0: none
    bool valid() const { return model != 0; }
};

// The part of the body a clip is about ("region"): a humanoid preset (MaskPreset names of the animator:
// "upperBody", "leftArm", ...) or a list of bones, minus excluded bones. Empty: the whole body. The studio sets it
// from the bones that have keys unless `locked`.
struct ClipRegion {
    std::string preset;
    std::vector<std::string> bones, exclude;
    bool locked = false;
    bool empty() const { return preset.empty() && bones.empty(); }
};

// A clip this one is made to continue ("follows"): the Studio plays it before this clip (a greyed lead-in) and
// "Match start" sets this clip's first keys to its pose at `at` (seconds; < 0: its first "exitPose" marker, else its
// end: ClipSequence.h handOverTime). Editor data.
struct ClipFollow {
    uint64_t clip = 0;  // its file (a .clip, or a model)
    std::string name;   // its clip in that file (empty: the file's first)
    float at = -1.0f;
};

// A prop in the clip (a sword, a cup): a model that follows a bone of the character from a time on (the parent
// constraint), with keyed switches ("props"; ClipConstraints.h). Each switch keeps the prop where it was (space
// switching): `position` / `rotation` are its offset in the bone's frame, or in the character's model space when
// `bone` is empty. Editor data: the Studio shows the props; in a game, attach the real object in game code.
struct PropParent {
    float time = 0.0f;
    std::string bone;
    Vec3 position;
    Quat rotation;
};
struct ClipProp {
    uint64_t model = 0;
    std::string name;
    std::vector<PropParent> parents;  // by time; before the first: the first
};

// An IK channel ("ik"): a rig chain animated by its end's position (model space) instead of its bones' rotations,
// with an IK/FK blend (0 FK .. 1 IK). The Studio poses and plays it live and bakes it into the chain's rotation
// keys when the clip is saved (ClipConstraints.h: bakeIkChannels), so the compiled clip stays bones only.
struct IkChannel {
    std::string chain;  // a RigChain name
    Curve target[3];
    Curve blend;
};

struct ClipSource {
    std::string name;
    // A correction layer over a clip of an import ("base"): the tracks change that clip, and a new import of
    // the file (a better version of the FBX) keeps the corrections. Its length is the base's. ClipTools.h:
    // compileLayered, sourceFromClip (the base and the layer baked into a clip of its own).
    ClipBase base;
    ClipOrigin source;  // converted from an import (ClipConversion.h)
    ClipRegion region;
    std::vector<ClipFollow> follows;
    // Entry variants (AnimationClip.h: ClipEntry): per clip before it, a correction from that clip's pose that fades
    // out; the run time uses it when this clip starts right after that one ("entries").
    std::vector<ClipEntry> entries;
    std::vector<ClipProp> props;
    std::vector<IkChannel> ik;
    float length = 1.0f;      // seconds
    float sampleRate = 30.0f; // what the compiled clip is sampled at: 30 or 60
    bool loop = true;
    // Additive: the clip's bones are compiled as their change from a reference pose (layers add it to what plays
    // under them: breathing, leaning, a flinch). The reference is the clip's own first frame, or another clip
    // (a model's or a .clip) at a time.
    bool additive = false;
    ClipBase additiveReference;
    float additiveTime = 0.0f;
    bool restoreAfter = false;  // "afterEnd": "restore" (default "keep")
    float eventWeight = 0.5f;
    // How fast the clip moved its character before it was made "in place" (m/s, model space): what blend trees
    // and Animation.ClipVelocity read. Kept from the clip it was made of (a retarget, a bake); "rootVelocity".
    Vec3 rootVelocity;
    std::vector<SourceTrack> tracks;
    std::vector<ClipEvent> events;    // by time
    std::vector<ClipMarker> markers;  // by time

    nlohmann::json toJson() const;
    static bool fromJson(const nlohmann::json& j, ClipSource& out, std::string* error = nullptr);
    // Problems that keep it from compiling or playing as meant (empty: none).
    std::vector<std::string> validate() const;
    // A track by its address (-1: none).
    int findBone(std::string_view bone, BoneChannel channel) const;
    int findField(uint64_t target, std::string_view component, std::string_view field, int axis = -1) const;
    // The time of the last key of any track / event (0: none).
    float lastKeyTime() const;
};

bool readClipSource(const std::filesystem::path& path, ClipSource& out, std::string* error = nullptr);
bool writeClipSource(const std::filesystem::path& path, const ClipSource& clip, std::string* error = nullptr);

// The clip every process plays: curves sampled at sampleRate, rotations as quaternions, stepped keys.
// Muted tracks are left out. False (and why) when it cannot be compiled. A correction layer (base) needs
// its base clip: compileLayered (ClipTools.h); compileClipFile does that for the active project.
bool compileClip(const ClipSource& source, AnimationClip& out, std::string* error = nullptr);
// Reads a .clip and writes its compiled .anim (one clip).
bool compileClipFile(const std::filesystem::path& source, const std::filesystem::path& anim, std::string* error = nullptr);
// Compiles every .clip of a project whose .anim is missing, older than the .clip or of an older format
// (force: all of them). Returns the ids that were compiled; problems go to the log.
std::vector<uint64_t> importOutdatedClips(AssetDatabase& assets, bool force = false);

// Euler angles in degrees (x pitch, y yaw, z roll) <-> rotation. quatToEuler returns the angles of q
// closest to `near` (the previous key), so curves never jump by 360 degrees.
Quat eulerToQuat(Vec3 degrees);
Vec3 quatToEuler(Quat q, Vec3 near = {});

// Whether a component may be animated at all (not AnimationPlayer, Animator, network markers, ...)
// and what a field animates as (Raw and String fields do not). One list: ClipSource.cpp.
bool animatableComponent(std::string_view component);
bool animatableField(std::string_view component, const FieldDesc& field, PropertyType& type);

// AnimationTarget ids as written in .clip files: 16 hex digits; "self" is 0.
std::string targetToString(uint64_t target);
uint64_t targetFromString(std::string_view text);

}  // namespace me::anim
