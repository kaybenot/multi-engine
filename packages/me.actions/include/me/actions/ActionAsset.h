#pragma once
// Timed actions (package me.actions; docs/design/realtime-interactions.md): data with a length, tracks of tagged
// ranges, events, root motion and swept volumes, evaluated as pure functions of the phase (time - start), with
// integers for time. The same on the server and on every client. The engine does not know what a tag means: the
// project names its tags (Project Settings > Actions: ActionTags.*), game code asks "is the action in a range of
// tag X at time T".
//
// .action files (JSON, readable, in Assets) are compiled by the editor into Library/Imported/<id>.action (binary,
// with root motion and volumes baked from the clip); the runtime reads the compiled file.
//
//   {
//     "version": 1,
//     "length": 0.8,                                  seconds
//     "clip": { "asset": "<id>", "name": "Attack", "speed": 1, "mask": "upperBody" },   mask: optional, over an Animator
//     "priority": 10,
//     "tracks": [ { "tag": "window_a", "ranges": [[0.10, 0.25]] } ],
//     "events": [ { "time": 0.3, "name": "hit", "server": true, "params": { "power": 2 } } ],
//     "rootMotion": { "source": "baked" | "manual" | "none", "keys": [[t, x, y, z, yaw], ...],
//                     "drive": { "mode": "controller", "range": [0, 0.28], "horizontal": "curve" | "none",
//                                "vertical": "none" | "curve", "gravity": 1, "control": 0, "jump": false,
//                                "direction": "param" | "start" | "facing" | "world",
//                                "impulses": [ { "time": 0, "velocity": [0, 7, -2.5], "set": true } ] } },
//     "volumes": [ { "name": "blade", "bone": "hand_r", "radius": 0.08, "from": [0,0,0], "to": [0,0.9,0],
//                    "samples": [[t, ax, ay, az, bx, by, bz], ...] } ],      baked: segments in the entity's space
//     "aim": { "chain": ["Spine", "Spine1", "Spine2"], "weights": [0.3, 0.3, 0.4], "pitch": [-0.6, 0.2], "yaw": [0, 0],
//              "range": [0.1, 0.5], "blend": 0.08 }       the start's aim turns these bones and the volumes they carry
//   }
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/core/Math.h"
#include "me/netcode/NetTime.h"

namespace me::actions {

inline constexpr uint32_t kActionFileVersion = 4;  // 2: clipMask; 3: rootMotion.drive; 4: aim  // the compiled file (Library/Imported/<id>.action)
inline constexpr int kMaxTags = 64;                 // tags are bits of a mask

// A span of the action's own time, [begin, end) in microseconds since its start.
struct PhaseRange {
    NetTime begin = 0;
    NetTime end = 0;
};

struct ActionTrack {
    std::string tag;          // the project's tag name
    int tagIndex = -1;        // in Project Settings > Actions (-1: the project has no such tag)
    std::vector<PhaseRange> ranges;  // sorted, not overlapping
};

struct ActionEventDef {
    NetTime time = 0;         // phase
    std::string name;
    uint32_t nameHash = 0;    // fnv1a32(name)
    bool server = false;      // a gameplay event the server emits (else: cosmetic, clients only)
    std::string params;       // JSON object as text (game code parses what it needs)
};

struct RootMotionKey {
    NetTime time = 0;
    Vec3 position;            // offset from where the action started, in the entity's space at the start
    float yaw = 0.0f;         // radians, around +Y
};

// A capsule: the segment a-b with a radius.
struct Capsule {
    Vec3 a, b;
    float radius = 0.0f;
};

struct VolumeSample {
    NetTime time = 0;
    Vec3 a, b;                // in the entity's space at the start of the action (root motion included)
};

struct ActionVolume {
    std::string name;
    uint32_t nameHash = 0;
    std::string bone;         // what it was baked from (editor)
    float radius = 0.05f;
    Vec3 from, to;            // the segment in the bone's space (baking input)
    std::vector<VolumeSample> samples;
};

// An impulse of a drive: at a phase the character's velocity changes (set: becomes it, else: gets it added), in the
// drive's direction (x right, y up, -z forward).
struct ActionImpulse {
    NetTime time = 0;
    Vec3 velocity;
    bool set = false;
};

// The root motion moves the CharacterController (rootMotion.drive, "mode": "controller"): during `range` the curve's
// movement replaces walking (horizontal) and falling (vertical: no gravity), impulses change the velocity, the drive's
// gravity scale and whether jumping is allowed apply. The owner's client predicts it and the server computes the same
// (me/netcode/MoveDrive.h, evaluateDrive). Directions: where the curve's -z (forward) points in the world.
struct ActionDrive {
    enum class Direction : uint8_t {
        Param,   // the yaw in the low 16 bits of the start's param (Actions.DirectionParam): a dodge to where the stick points
        Start,   // the entity's yaw when the action started (ActionState.yaw)
        Facing,  // the character's yaw before the first step it drives
        World,   // the world's axes (no rotation)
    };
    bool enabled = false;
    PhaseRange range;          // phases it drives in (default: the whole action)
    bool horizontal = true;    // the curve's x / z replace walking
    bool vertical = false;     // the curve's y replaces falling
    float gravity = 1.0f;      // gravity scale while it drives (not with vertical)
    float control = 0.0f;      // 0..1: how much of the player's walking adds to the horizontal movement
    bool jump = false;         // the jump button works while it drives
    Direction direction = Direction::Start;
    std::vector<ActionImpulse> impulses;  // sorted by time
};

// The aim of an action ("aim"): a start carries an aim (pitch around the entity's +X, positive up, then yaw around +Y,
// radians: Actions.Start's aim, packAim), clamped to the limits here. While `range` runs (blending in and out over
// `blend`), each bone of `chain` (parents first) turns about its own joint by its share `weights[i]` of that rotation
// (aimBoneRotation in me/animation/AnimationComponents.h: slerp(identity, yaw * pitch, weight)), and the bones below
// it follow. The volumes the chain carries turn the same way in sweep() (the server's hits), every client turns the
// pose it shows (package me.animation: AnimationAim), so what hits is what a player sees.
inline constexpr int kMaxAimBones = 4;
struct AimSample {
    NetTime time = 0;
    Vec3 joints[kMaxAimBones];  // where the chain's bones are, in the entity's space at the start (root motion included)
};
struct ActionAim {
    bool enabled = false;
    std::vector<std::string> chain;      // bone names, parents first (at most kMaxAimBones)
    float weights[kMaxAimBones] = {};    // shares of the rotation (default: equal, adding up to 1)
    float pitchMin = 0.0f, pitchMax = 0.0f, yawMin = 0.0f, yawMax = 0.0f;
    PhaseRange range;                    // phases it turns in (default: the whole action)
    NetTime blend = 0;                   // it turns in from range.begin and back out before range.end over this long
    std::vector<AimSample> samples;      // baked from the clip with the volumes (60 a second)

    // How much of the aim applies at a phase (0..1, smooth): 0 outside `range`.
    float weightAt(NetTime phase) const;
    // The angles at a phase of a start's aim (packed): clamped to the limits, scaled by weightAt.
    void anglesAt(uint32_t aim, NetTime phase, float& pitch, float& yaw) const;
    // The chain's joints at a phase (interpolated); false: none baked.
    bool jointsAt(NetTime phase, Vec3 (&out)[kMaxAimBones]) const;
    int bones() const { return static_cast<int>(std::min<size_t>(chain.size(), kMaxAimBones)); }
};

// A start's aim: pitch and yaw (radians) in one word, two signed 16-bit halves in steps of 1/10000 rad.
uint32_t packAim(float pitch, float yaw);
void unpackAim(uint32_t aim, float& pitch, float& yaw);

struct ActionDef {
    NetTime length = 0;
    uint64_t clip = 0;        // AssetId of the model / .clip whose clip plays with the action (0: none)
    std::string clipName;
    float clipSpeed = 1.0f;
    std::string clipMask;     // over an Animator, the bones the clip takes: "" all, else a preset ("upperBody", "arms", ...)
    int32_t priority = 0;
    std::vector<ActionTrack> tracks;
    uint64_t tagMask = 0;     // the tags it has ranges of
    std::vector<ActionEventDef> events;  // sorted by time
    bool rootMotionBaked = false;
    std::vector<RootMotionKey> rootMotion;  // sorted; empty: none
    ActionDrive drive;                      // the root motion moves the character controller (enabled)
    std::vector<ActionVolume> volumes;
    ActionAim aim;                          // the start's aim turns bones and volumes (enabled)

    // --- evaluation (pure, integers for time; the same on every machine)
    // Is `phase` in a range of the tag (by index)? Outside [0, length): false.
    bool inWindow(int tagIndex, NetTime phase) const;
    // Is `phase` in a range of any tag (a window of the action is open)?
    bool anyWindow(NetTime phase) const;
    // The first range of the tag that ends after `phase` (false: none). For "how long until the window".
    bool nextWindow(int tagIndex, NetTime phase, PhaseRange& out) const;
    // Root motion at a phase (interpolated between keys, clamped to the ends).
    RootMotionKey rootMotionAt(NetTime phase) const;
    // How the entity moves from phase p0 to p1, in its space at the start (position, yaw).
    void rootMotionDelta(NetTime p0, NetTime p1, Vec3& position, float& yaw) const;
    // The capsules a volume sweeps through from phase p0 to p1 (the samples in between, and the two ends
    // interpolated), in the entity's space at the start, turned by the start's aim (packAim; 0: none). Appends to
    // `out` (and the phase of each capsule to `phases`, when given); false: no such volume.
    bool sweep(uint32_t volumeHash, NetTime p0, NetTime p1, std::vector<Capsule>& out, uint32_t aim = 0,
               std::vector<NetTime>* phases = nullptr) const;
    const ActionVolume* volume(uint32_t nameHash) const;
    // Events with a phase in (p0, p1] (the moment an evaluation passes them), in order.
    template <class F>
    void eventsBetween(NetTime p0, NetTime p1, F&& f) const {
        for (const ActionEventDef& e : events)
            if (e.time > p0 && e.time <= p1) f(e);
    }

    // Tag names to indices of the project's list (Project Settings > Actions); unknown names stay -1.
    void resolveTags(std::span<const std::string> projectTags);
};

// The yaw a direction param carries (Actions.DirectionParam: low 16 bits, as movement commands quantize a facing), and
// the param of a yaw with game data in the high 16 bits.
float paramDirection(uint32_t param);
uint32_t directionParam(float yaw, uint16_t extra = 0);
const char* directionName(ActionDrive::Direction d);

// --- files
// Reads the source (.action JSON) into a definition (times in seconds -> microseconds, ranges sorted and merged).
// Baked data in the source (samples, keys) is taken as it is.
bool parseActionJson(const nlohmann::json& j, ActionDef& out, std::string* error = nullptr);
nlohmann::json actionToJson(const ActionDef& def);
// The compiled file.
bool writeActionFile(const std::filesystem::path& file, const ActionDef& def, std::string* error = nullptr);
bool readActionFile(const std::filesystem::path& file, ActionDef& out, std::string* error = nullptr);

}  // namespace me::actions
