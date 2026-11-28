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
//     "rootMotion": { "source": "baked" | "manual" | "none", "keys": [[t, x, y, z, yaw], ...] },
//     "volumes": [ { "name": "blade", "bone": "hand_r", "radius": 0.08, "from": [0,0,0], "to": [0,0.9,0],
//                    "samples": [[t, ax, ay, az, bx, by, bz], ...] } ]       baked: segments in the entity's space
//   }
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

inline constexpr uint32_t kActionFileVersion = 2;  // 2: clipMask  // the compiled file (Library/Imported/<id>.action)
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
    std::vector<ActionVolume> volumes;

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
    // interpolated), in the entity's space at the start. Appends to `out`; false: no such volume.
    bool sweep(uint32_t volumeHash, NetTime p0, NetTime p1, std::vector<Capsule>& out) const;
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

// --- files
// Reads the source (.action JSON) into a definition (times in seconds -> microseconds, ranges sorted and merged).
// Baked data in the source (samples, keys) is taken as it is.
bool parseActionJson(const nlohmann::json& j, ActionDef& out, std::string* error = nullptr);
nlohmann::json actionToJson(const ActionDef& def);
// The compiled file.
bool writeActionFile(const std::filesystem::path& file, const ActionDef& def, std::string* error = nullptr);
bool readActionFile(const std::filesystem::path& file, ActionDef& out, std::string* error = nullptr);

}  // namespace me::actions
