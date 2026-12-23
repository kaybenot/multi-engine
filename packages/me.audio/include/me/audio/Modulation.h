#pragma once
// Modulation of an event's properties (docs/design/audio-workstation.md, section 5): a property - a track's or the
// event's volume or pitch, any parameter of an effect of the event - has its own value and any number of
// modulations, summed in the property's natural unit and clamped to its range:
//
//   volume and decibel parameters   dB
//   pitch                           semitones
//   frequencies (log-scaled params) octaves (the value is multiplied by 2^sum)
//   other parameters                parts of the parameter's range (0.5 = half of it)
//
// Sources: a curve against a parameter (local, global or built-in: Distance, Direction, Elevation, Speed,
// Occlusion), a curve in time (the event's timeline), an LFO, an AHDSR envelope, a random value drawn at start, and
// the level of a track of the event or of a bus (a follower).
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/audio/Plugin.h"

namespace me::audio {

enum class ModSource : uint8_t { Parameter, Time, Lfo, Envelope, Random, Follower };
// How a curve goes from one point to the next: a straight line, an S (smooth at both points), or it holds the first
// point's value until the next point (steps).
enum class CurveShape : uint8_t { Linear, Smooth, Step };
enum class LfoShape : uint8_t { Sine, Triangle, Square, SawUp, SawDown, SampleAndHold };

struct ModPoint {
    float x = 0.0f;  // the parameter's value, or seconds on the timeline
    float y = 0.0f;  // the offset, in the target's unit
};

struct Modulation {
    std::string id;      // stable within the event ("m1"); assignIds() gives one
    // What it moves: "event.volume", "event.pitch", "<track id>.volume", "<track id>.pitch", "<track id>.<element
    // id>.<parameter id>" (an effect of a track), "<element id>.<parameter id>" (an effect of the event's chain).
    std::string target;
    ModSource source = ModSource::Parameter;
    bool enabled = true;
    // Lfo, Envelope, Random, Follower: how far it moves the target at most (the target's unit; negative: the other
    // way). An LFO swings by +-depth (0..depth when not bipolar), a random value is drawn in -depth..depth, a
    // follower moves by depth x the level (0 at `floorDb` and below, 1 at 0 dB), an envelope is `depth` lower than
    // the target's own value where the envelope is 0 and at the value where it is 1.
    float depth = 1.0f;
    // Parameter, Time: the curve (points sorted by x; flat beyond the ends) and how it goes between points
    std::string parameter;
    std::vector<ModPoint> points;
    CurveShape shape = CurveShape::Linear;
    // Lfo
    LfoShape lfoShape = LfoShape::Sine;
    float rate = 1.0f;     // Hz
    int sync = 0;          // a division of the tempo instead of `rate` (index into lfoSyncBeats(); 0 = off)
    float phase = 0.0f;    // 0..1, where the LFO starts
    bool bipolar = true;
    bool randomPhase = false;  // each instance starts somewhere else
    // Envelope (seconds; sustain 0..1): from the event's start, released when the event is released or stopped
    float attack = 0.01f, hold = 0.0f, decay = 0.2f, sustain = 1.0f, release = 0.3f;
    // Follower: what it listens to ("<track id>" of this event, or "bus:<name>"), how fast it follows (seconds)
    std::string follow;
    float floorDb = -60.0f;
    // (attack and release above are the follower's times too)
    float x = 0.0f, y = 0.0f;  // its place on the canvas of an effect graph (0, 0: none yet)

    nlohmann::json toJson() const;
    static Modulation fromJson(const nlohmann::json& j);
    // The curve's value at x (Parameter, Time).
    float evaluate(float x) const;
};

// Beats of each LFO sync division: "Off", "4 bars", "2 bars", "1 bar", "1/2", "1/4", "1/8", "1/16", "1/4 dotted",
// "1/8 dotted", "1/4 triplet", "1/8 triplet".
const double* lfoSyncBeats();
const char* const* lfoSyncNames();
int lfoSyncCount();
// One LFO sample at `phase` (0..1, wraps) for a shape, -1..1. Sample and hold takes `held` (the value drawn for this
// cycle).
float lfoValue(LfoShape shape, double phase, float held);
// The AHDSR envelope at `t` seconds since the start, `released` seconds since the release (< 0: not released) and
// `releaseFrom` (its value when released).
float envelopeValue(const Modulation& m, double t, double released, float releaseFrom);

const char* modSourceName(ModSource s);  // "parameter", "time", "lfo", "envelope", "random", "follower"
ModSource modSourceFrom(std::string_view name);

// What a target address names, once resolved against an event.
enum class ModTargetKind : uint8_t { None, EventVolume, EventPitch, TrackVolume, TrackPitch, Param };
enum class ModUnit : uint8_t { Decibels, Semitones, Octaves, Range };
struct ModTarget {
    ModTargetKind kind = ModTargetKind::None;
    int track = -1;          // TrackVolume / TrackPitch / Param of a track's chain; -1: the event's chain
    std::string element;     // Param
    std::string param;       // Param
    ModUnit unit = ModUnit::Range;
    float min = 0.0f, max = 1.0f;  // Param: the parameter's range
};
// What `address` names in `event` (kind None: nothing, the modulation is orphaned: its track or effect was removed).
struct AudioEventDesc;
ModTarget resolveModTarget(const AudioEventDesc& event, std::string_view address);
// The unit a parameter is modulated in (from its scale).
ModUnit modUnitOf(const ParamInfo& p);
// A value with an offset in the unit applied, clamped to [min, max].
float applyMod(float value, float offset, ModUnit unit, float min, float max);
// The unit's name in the editor ("dB", "st", "oct", "%").
const char* modUnitName(ModUnit unit);

}  // namespace me::audio
