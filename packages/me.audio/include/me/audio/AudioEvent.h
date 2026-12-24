#pragma once
// The files of a project's sound project (the Audio/ folder):
//
//   Audio/
//     audio.project.json   output settings (sample rate, processing block size), global parameters
//                          and the spatializer's settings ("spatializer": {...}, read by that package)
//     Mixer.json           the buses events play into (Master + named buses) and snapshots
//     Sources/             the sound files (wav, ogg, flac, mp3), any subfolders
//     Events/              *.audioevent: what game code plays (AudioEmitter, Audio.PlayOneShot)
//
// An audio event is a small timeline: tracks of clips placed in time (each clip plays one of its sounds:
// random, shuffle or sequential, from an offset into the sound, forwards or reversed, with fades of a chosen
// curve; clips that overlap on a track crossfade), an optional loop region, parameters (game code sets them:
// "Speed", "Health") that drive automation curves (a track's volume or pitch against a parameter) and trigger
// conditions (a clip plays only while a parameter is in a range). Around it the event's macros: volume and pitch
// with randomization, the bus, 3D (distance attenuation, HRTF), voice limits, cooldown, fades.
//
// A simple event (one sound or a few to pick from) is one track with one clip at 0 s; files of stage 1
// ({"sounds": [...]} without tracks) are read that way. Every file is JSON written by the editor (Audio Designer,
// Audio Event inspector) and readable / editable by hand or by AI tools. Missing keys keep defaults.
//
// Versions: 3 (me.audio 0.5) names a track's clips "clips" and gives tracks and clips stable ids; version 2
// ("instruments", no ids) is read as it always sounded: its tracks do not crossfade overlapping clips.
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/audio/Modulation.h"
#include "me/audio/Music.h"

namespace me::audio {

enum class Playlist : uint8_t { Random, Shuffle, Sequential };
// How loudness falls with distance between minDistance and maxDistance (see distanceGain()).
enum class Rolloff : uint8_t { Inverse, Linear, None };
// What happens when an event is already playing maxInstances times: the oldest one stops, or the
// new one does not play.
enum class Stealing : uint8_t { Oldest, None };
// When the event's sound files are decoded: with the engine (Preload: no wait at the first play), in the
// background at the first play (OnDemand), or never as a whole (`stream`: read while playing).
enum class LoadPolicy : uint8_t { OnDemand, Preload };
// What a sound does whose file is still being decoded when it should start: it starts as soon as the file
// is there, from where it would be by then (Offset), or not at all (Skip: short one-shots that make no
// sense late). Looping sounds always start.
enum class LatePolicy : uint8_t { Offset, Skip };
// What a game build does with the event (Bake.h): Auto renders the tracks that sound the same every time into one
// sound and keeps the others live, Always renders every track (at the parameters' default values), Never keeps it
// as it is.
enum class BakeMode : uint8_t { Auto, Always, Never };

struct AudioEventSound {
    AssetId source = 0;   // a sound file under Audio/
    float weight = 1.0f;  // chance among the others (Random playlist)
};

// A value game code sets on a playing event (local) or for every event (global, audio.project.json).
// Continuous: any value in the range; Discrete: whole numbers; Labeled: one of `labels` (the value is its index,
// game code can name it: "State" = "Combat").
enum class ParameterKind : uint8_t { Continuous, Discrete, Labeled };
struct AudioParameterDesc {
    std::string name;
    float min = 0.0f;
    float max = 1.0f;
    float defaultValue = 0.0f;
    float seekSpeed = 0.0f;  // units per second the value moves towards what is set; 0 = at once
    ParameterKind kind = ParameterKind::Continuous;
    std::vector<std::string> labels;  // Labeled (min 0, max labels - 1)

    // A value set by game code as this parameter takes it: clamped, whole for Discrete and Labeled.
    float constrain(float value) const;
    // The index of a label, or -1.
    int labelIndex(std::string_view label) const;

    nlohmann::json toJson() const;
    static AudioParameterDesc fromJson(const nlohmann::json& j);
};

// A link into an effect element of a graph (ChainGraph.h): which element's sound comes in, and how loud.
struct EffectLink {
    std::string from;  // an element of the same chain, or "in": what the chain gets
    float gainDb = 0.0f;
};

// An element of an effect chain (of a clip, of a track, of an event, of a bus): which plugin (me/audio/Plugin.h), its
// parameters by id, its own state, and what keys it. A plugin that is not registered (its package is off) keeps
// everything as it was read and passes the sound through.
struct EffectElement {
    std::string id;      // stable within its chain's owner ("fx1"): addresses of automation and snapshots use it
    std::string plugin;  // "me.compressor", "com.studio.myfx"
    bool bypass = false;
    std::vector<std::pair<std::string, float>> params;  // parameter id -> value; missing: the plugin's default
    nlohmann::json state;  // the plugin's own settings (AudioEffect::saveState), null when none
    // What keys it (a compressor's sidechain): on a bus, another bus; on an event's track, another track's id.
    std::string sidechain;
    // A chain can be a graph (ChainGraph.h): a wired element takes the sum of `inputs` instead of the element before it.
    bool wired = false;
    std::vector<EffectLink> inputs;
    float x = 0.0f, y = 0.0f;  // its place on the editor's canvas

    float param(std::string_view id, float fallback) const;
    void setParam(std::string_view id, float value);
    nlohmann::json toJson() const;
    static EffectElement fromJson(const nlohmann::json& j);
};

// A copy of a signal sent to a bus of the mixer at a level: a track's send to a shared reverb, a bus's send.
struct SendDesc {
    std::string bus;
    float levelDb = 0.0f;
};

// The shape of a fade: Linear (gain rises evenly), EqualPower (sine: two of them crossfading keep the loudness),
// Exponential (slow start: even in decibels), SCurve (smooth at both ends).
enum class FadeCurve : uint8_t { Linear, EqualPower, Exponential, SCurve };

// A curve of a track's property against a parameter: points (parameter value, value), linear in
// between, flat beyond the ends. Volume in dB, pitch in semitones.
enum class AutomationTarget : uint8_t { Volume, Pitch };
struct AutomationCurve {
    AutomationTarget target = AutomationTarget::Volume;
    std::string parameter;
    std::vector<std::pair<float, float>> points;  // sorted by x

    float evaluate(float x) const;
    void sort();
};

// A note of a pattern: its key (MIDI number, 60 = middle C, A4 = 69 = 440 Hz), where it starts and how long it is
// in beats from the pattern's start, its velocity (1..127).
struct PatternNote {
    int key = 60;
    float start = 0.0f;
    float length = 1.0f;
    int velocity = 100;
};
// Notes that clips of instrument tracks play: shared data, so editing a pattern changes every clip that plays it.
struct AudioPattern {
    std::string id;    // stable within the event ("p1")
    std::string name;
    float length = 4.0f;  // beats; the pattern repeats after this
    std::vector<PatternNote> notes;  // sorted by start
};

// Something placed on a track's timeline that plays one of its sounds.
struct AudioClip {
    std::string id;  // stable within the event ("c1"); assignIds() gives one to clips without
    std::string name;
    float start = 0.0f;   // seconds on the event's timeline
    float length = 0.0f;  // seconds it may play; 0 = the rest of the sound (a looping one: until the event stops)
    // Seconds into the sound where the clip begins (trimming its left edge, slipping its content). With `reverse`,
    // seconds into the reversed sound (0 = its last sample). A looping clip wraps around the sound.
    float offset = 0.0f;
    bool reverse = false;  // the sound plays backwards (not for streamed events)
    std::vector<AudioEventSound> sounds;
    Playlist playlist = Playlist::Random;
    bool loop = false;  // repeat the sound while the clip plays
    float volumeDb = 0.0f;  // the clip's gain (also what normalization sets)
    float volumeRandomDb = 0.0f;
    float pitchSemitones = 0.0f;
    float pitchRandomSemitones = 0.0f;
    float fadeIn = 0.0f;   // seconds
    float fadeOut = 0.0f;  // seconds, before the clip's end (length > 0)
    FadeCurve fadeInCurve = FadeCurve::Linear;
    FadeCurve fadeOutCurve = FadeCurve::Linear;  // streamed events fade linearly whatever the curve
    float probability = 1.0f;  // chance to play when the playhead reaches it
    // Time stretching without changing the pitch: the sound plays `stretch` times as long (0.25 .. 4). With
    // `sourceTempo` (the tempo the recording was made at) and an event tempo, it is fitted to the event's tempo
    // instead. Not for streamed events.
    float stretch = 1.0f;
    float sourceTempo = 0.0f;
    // A note clip (on an instrument track): the pattern it plays (AudioEventDesc::patterns), repeated over the
    // clip's length. Empty: an audio clip.
    std::string pattern;
    // A nested event: the clip plays another .audioevent (an AssetId) instead of sounds, as an instance of its own
    // that follows this one: it starts when the playhead reaches the clip (`offset` seconds into the nested
    // event's timeline), ends with the clip's length (0: when the nested event ends; a looping one plays until
    // this event stops), moves with this event, and gets this event's parameters of the same names, its volume
    // (event, track, clip and automation) and pitch. It plays into this event's bus unless it names a bus of its
    // own. `sounds` and `pattern` are ignored. See AudioEngine.h for what it does not share (the track's chain).
    AssetId event = 0;
    // Trigger condition: plays only if this parameter is within
    // [conditionMin, conditionMax] when the playhead reaches the instrument. Empty = always.
    std::string conditionParameter;
    float conditionMin = 0.0f;
    float conditionMax = 1.0f;
    // Effects on this clip's sound alone, before it joins the track (a chain or a graph, ChainGraph.h). Its own fades
    // and gain come before them, the track's volume after them, so an echo of the clip rings on after its end. Not for
    // nested events (their events have chains of their own).
    std::vector<EffectElement> chain;

    float end() const { return start + length; }
};
using AudioInstrument = AudioClip;  // the name before me.audio 0.5

struct AudioTrack {
    std::string id;  // stable within the event ("t1"); assignIds() gives one to tracks without
    std::string name = "Audio 1";
    float volumeDb = 0.0f;
    bool mute = false;
    // Clips that overlap on this track crossfade over the overlap (the earlier one fades out, the later one in,
    // with `crossfadeCurve`, at least as long as their own fades). Tracks of version 2 files: off.
    bool crossfade = true;
    FadeCurve crossfadeCurve = FadeCurve::EqualPower;
    std::vector<AudioClip> clips;
    std::vector<AutomationCurve> automation;
    std::vector<EffectElement> chain;  // effects on the track's sound, after its volume
    // Copies of the track's sound (after its chain) to buses of the mixer, e.g. a shared reverb. They leave before
    // the event's chain: what is sent is not spatialized.
    std::vector<SendDesc> sends;
    LayerCondition layer;  // plays only while this holds (adaptive music)
    // An instrument track: the instrument (a plugin of kind Instrument, me/audio/Plugin.h) that its note clips play.
    // Empty plugin: an audio track.
    EffectElement instrument;
    bool isInstrument() const { return !instrument.plugin.empty(); }
    // The editor plays it from a render of it (Library/AudioFreeze) while nothing that the render depends on
    // changes: a track of heavy instruments and effects costs nothing while the rest is worked on. A game ignores it.
    bool frozen = false;
    // Seconds its sound is late already: a render of tracks whose chains had latency (a frozen or baked track). The
    // engine lines the tracks up as if its chain had this latency.
    float latency = 0.0f;
    // What the track's sound goes through: the instrument (when it has one), then its chain.
    std::vector<EffectElement> elements() const;
};

struct AudioEventDesc {
    std::vector<AudioTrack> tracks;
    std::vector<AudioParameterDesc> parameters;  // local parameters
    // Effects on the sum of the tracks. Two elements the engine places itself when the chain does not have them:
    // the fader ("me.fader": the event's volume and fades) first, and for a 3D event a spatializer (a plugin with
    // kPluginSpatial: the panner, Steam Audio) last, set up from the 3D fields below. Placed explicitly, effects
    // before the spatializer work on the source, after it on the stereo picture.
    std::vector<EffectElement> chain;
    // Modulations of the event's properties (Modulation.h): curves against parameters and in time, LFOs,
    // envelopes, random values, followers. (Curves of a track's volume and pitch against a parameter can also be
    // the track's `automation`, as in version 2 files; both add up.)
    std::vector<Modulation> modulations;
    // music (Music.h): tempo (0 = none: the timeline counts in seconds) and meter, markers, sections, transitions.
    // An event with sections plays them instead of the loop region.
    float tempo = 0.0f;
    int meterBeats = 4, meterNote = 4;
    std::vector<AudioMarker> markers;
    std::vector<AudioSection> sections;
    std::vector<AudioTransition> transitions;
    std::vector<AudioPattern> patterns;  // notes of instrument tracks' clips
    TempoMap tempoMap() const { return TempoMap(tempo, meterBeats, meterNote, markers); }
    // The tempo map notes are placed by: the event's, or 120 bpm in 4/4 when it has no tempo.
    TempoMap noteMap() const { return TempoMap(tempo > 0.0f ? tempo : 120.0f, meterBeats, meterNote, markers); }
    const AudioPattern* findPattern(std::string_view id) const;
    const AudioSection* findSection(std::string_view name) const;
    const AudioMarker* findMarker(std::string_view name) const;
    // How many times as long a clip's sound plays (its stretch, or its tempo fitted to the event's); 1 when it is
    // not stretched.
    float clipStretch(const AudioClip& clip) const;
    // The section the timeline time is in (the last one that starts at or before it and ends after it), or null.
    const AudioSection* sectionAt(float time) const;
    // The playhead jumps from loopEnd back to loopStart until the event is released or stopped.
    bool loopRegion = false;
    float loopStart = 0.0f;
    float loopEnd = 1.0f;

    // macros
    float volumeDb = 0.0f;              // decibels (0 = the files as they are, -6 = half as loud)
    float volumeRandomDb = 0.0f;        // each play: up to this many dB quieter
    float pitchSemitones = 0.0f;        // 12 = an octave up
    float pitchRandomSemitones = 0.0f;  // each play: +/- this much
    bool stream = false;  // read the files while playing (music, long ambiences) instead of decoding them first
    LoadPolicy load = LoadPolicy::OnDemand;
    LatePolicy late = LatePolicy::Offset;
    // A game build keeps the event's sound files as they are instead of compressing them (SoundFile.h): for
    // sounds where a faint hiss would be heard (quiet, pure tones; music that is not streamed).
    bool lossless = false;
    BakeMode bake = BakeMode::Auto;
    // Sounds that are files rather than assets of the project (not saved): the renders of frozen tracks the editor
    // plays. Looked up before the project's assets.
    std::vector<std::pair<AssetId, std::filesystem::path>> files;
    std::string bus;      // a bus of Mixer.json ("" = Master)
    // 3D
    bool spatial = true;  // false: 2D (UI, music): same volume everywhere, no panning
    float spatialBlend = 1.0f;  // 0 = 2D .. 1 = fully 3D
    float minDistance = 1.0f;   // meters: full volume up to here
    float maxDistance = 40.0f;  // meters: Inverse holds its level from here on, Linear is silent
    // Meters beyond which the event is not heard at all (and costs nothing: a one-shot does not start, a loop
    // waits as a virtual voice). 0 = automatic: maxDistance for Linear, 1.5 x maxDistance for Inverse (the held
    // level fades out between maxDistance and there), never for Rolloff::None.
    float cullDistance = 0.0f;
    Rolloff rolloff = Rolloff::Inverse;
    bool hrtf = true;           // spatializer: binaural (HRTF) for headphones; false: speaker panning
    bool airAbsorption = true;  // spatializer: far sounds lose their highs
    bool occlusion = true;      // spatializer: walls between the sound and the listener muffle it
    bool reverb = true;         // spatializer: the room's reverb (AcousticGeometry around the listener)
    // spatializer: the level of the sound's own reflections (0: off). The echoes of the place the sound is in (a shot in
    // a canyon, steps in the hall next door), traced from where it is, in place of the shared reverb of the listener's room.
    // For the few sounds that need it: the project's "reflectionsMaxSounds" loudest have them at once.
    float reflections = 0.0f;
    // voices
    // 0..100: who keeps playing when more sounds want to play than the project's maxVoices. The engine ranks
    // sounds by how loud they are heard (volume x distance attenuation), weighted by priority (50 = neutral,
    // every 25 points count as 20 dB): dialogue and music high, footsteps low.
    int priority = 50;
    int maxInstances = 0;  // 0 = unlimited
    Stealing stealing = Stealing::Oldest;
    float cooldown = 0.0f;  // seconds: plays closer together than this are skipped
    float fadeIn = 0.0f;    // seconds
    float fadeOut = 0.05f;  // seconds, when stopped (Audio.Stop, the entity goes away)

    // ---- simple events: one track, one clip at 0 s, no loop region, no automation / conditions
    bool isSimple() const;
    // The clip a simple event edits (created if there is none).
    AudioClip& simpleInstrument();
    AudioClip& simpleClip() { return simpleInstrument(); }
    // Gives every track, clip, modulation, transition and pattern without an id (or with one already used) a new one:
    // "t<n>", "c<n>", "m<n>", "x<n>", "p<n>".
    void assignIds();
    // Plays until stopped: a loop region or a looping instrument without a length.
    bool loops() const;
    // Seconds of the timeline: the end of the last clip with a length, or of the loop region
    // (clips without a length count as `soundLength`).
    float timelineLength(float soundLength = 0.0f) const;
    const AudioParameterDesc* findParameter(const std::string& name) const;
    // The clips with a chain of their own, (track, clip) in order. The engine runs each as a strip of its own next to the
    // tracks: strip `tracks.size() + n` is lane n.
    std::vector<std::pair<int, int>> lanes() const;
    // The strip a clip plays into: its lane, or its track.
    int stripOf(int track, int clip) const;
    // What a lane's sound goes through: the track's instrument for a note clip, then the clip's chain.
    std::vector<EffectElement> laneElements(int track, int clip) const;
    // The same by strip: a track's (AudioTrack::elements), a lane's, or (-1) the event's chain.
    std::vector<EffectElement> stripElements(int strip) const;
    // Every sound the event can play (its own clips; not the sounds of nested events, see nestedEvents()).
    std::vector<AssetId> allSounds() const;
    // The events its clips nest (AudioClip::event), each once.
    std::vector<AssetId> nestedEvents() const;
    // Meters beyond which the event is not heard (cullDistance, or its automatic value); 0 = never culled.
    float effectiveCullDistance() const;
    // Loudness (0..1) at `distance`: distanceGain() of the event's rolloff, faded to 0 at the cull distance.
    float gainAt(float distance) const;

    nlohmann::json toJson() const;
    static AudioEventDesc fromJson(const nlohmann::json& j);
};

bool readAudioEvent(const std::filesystem::path& file, AudioEventDesc& out, std::string* error = nullptr);
bool writeAudioEvent(const std::filesystem::path& file, const AudioEventDesc& desc, std::string* error = nullptr);

// The gain of a fade at `t` (0..1 of the way: 0 = silent, 1 = full) for each curve.
float fadeGain(FadeCurve curve, float t);
// The name of a fade curve in files ("linear", "equalPower", "exponential", "sCurve") and back.
const char* fadeCurveName(FadeCurve curve);
FadeCurve fadeCurveFrom(std::string_view name);

// Loudness (0..1) of a sound `distance` meters away:
//   Inverse: min / distance (physical: -6 dB per doubling), held at its value beyond maxDistance
//   Linear:  1 at minDistance down to 0 at maxDistance
//   None:    1
float distanceGain(Rolloff rolloff, float distance, float minDistance, float maxDistance);

inline float dbToGain(float db) { return db <= -80.0f ? 0.0f : std::pow(10.0f, db / 20.0f); }
inline float semitonesToPitch(float semitones) { return std::pow(2.0f, semitones / 12.0f); }

// ---- Mixer.json
// An effect of a bus in Mixer.json version 3 (still read; version 4 writes EffectElement chains). Which fields
// count depends on the type; the others keep their defaults.
enum class EffectType : uint8_t { Lowpass, Highpass, Peak, LowShelf, HighShelf, Compressor, Limiter, Reverb, Delay };
struct EffectDesc {
    EffectType type = EffectType::Lowpass;
    bool bypass = false;
    // filters and EQ bands (Lowpass, Highpass, Peak, LowShelf, HighShelf)
    float frequency = 1000.0f;  // Hz
    float q = 0.707f;
    float gainDb = 0.0f;  // Peak and shelves
    // Compressor (and Limiter: thresholdDb is its ceiling, release)
    float thresholdDb = -18.0f;
    float ratio = 4.0f;
    float attack = 0.01f;   // seconds
    float release = 0.2f;   // seconds
    float makeupDb = 0.0f;
    // Compressor: the bus whose level drives it instead of its own input (ducking: music under dialogue). "" = itself.
    std::string sidechain;
    // Reverb (decay: seconds to -60 dB; damping 0..1: how fast highs die) and Delay (time, feedback 0..0.95)
    float decay = 1.5f;
    float damping = 0.5f;
    float time = 0.3f;
    float feedback = 0.3f;
    float mix = 0.25f;  // Reverb, Delay: 0 = dry .. 1 = only the effect (use 1 on a send bus)

    nlohmann::json toJson() const;
    static EffectDesc fromJson(const nlohmann::json& j);
    static const char* typeName(EffectType type);  // "lowpass", "compressor", ...
    // A new effect of a type with that type's usual values (the editor's "add effect").
    static EffectDesc make(EffectType type);
};

// The element of a chain an effect of Mixer.json version 3 becomes ("lowpass" -> "me.lowpass", its fields as
// parameters): `index` makes its id ("fx<index + 1>").
EffectElement effectToElement(const EffectDesc& effect, int index);

struct BusDesc {
    std::string name;
    float volumeDb = 0.0f;
    std::string parent;  // the bus it plays into ("" = Master)
    bool mute = false;
    std::vector<EffectElement> chain;  // in order, after the fader
    std::vector<SendDesc> sends;       // copies of its output (after its fader and chain) into other buses
};

// A mixer state that blends in on top of the designed one: e.g. "Underwater" (everything quieter and
// muffled), "Pause" (only music and UI). Game code starts and stops them (Audio.StartSnapshot).
struct SnapshotBus {
    std::string bus;         // "Master" or a bus
    float volumeDb = 0.0f;   // added at full intensity
    float lowpassHz = 0.0f;  // 0 = unchanged; else the bus is muffled down to this frequency
    // Parameters of the bus's effects at full intensity ("<element id>.<parameter id>" -> value), blended in from
    // the bus's own values with the snapshot's intensity.
    std::vector<std::pair<std::string, float>> params;
};
struct SnapshotDesc {
    std::string name;
    float fadeIn = 0.5f;   // seconds
    float fadeOut = 0.5f;  // seconds
    std::vector<SnapshotBus> buses;
};

struct MixerDesc {
    float masterVolumeDb = 0.0f;
    std::vector<EffectElement> masterChain;
    // A limiter at the very end of Master (after masterEffects): many loud sounds at once do not clip.
    bool limiter = true;
    float limiterCeilingDb = -0.3f;
    std::vector<BusDesc> buses;  // a tree under Master (BusDesc::parent)
    // Version 4 writes chains ("chain": [{"id", "plugin", "params", ...}]); versions 2 and 3 ("effects": [{"type",
    // ...}]) are read into chains that sound the same.
    std::vector<SnapshotDesc> snapshots;

    const SnapshotDesc* findSnapshot(const std::string& name) const;
    const BusDesc* findBus(const std::string& name) const;
    // True if `bus` plays into `ancestor` (directly or through parents); every bus is under "Master".
    bool isUnder(const std::string& bus, const std::string& ancestor) const;
    // Makes the routing valid: parents form a tree, sends and sidechains close no loop, names are known.
    // fromJson() calls it; editors call it after an edit.
    void sanitize();
    nlohmann::json toJson() const;
    static MixerDesc fromJson(const nlohmann::json& j);
    // Music, SFX, UI, Ambience: what a new project starts with.
    static MixerDesc defaults();
};

// ---- audio.project.json
struct AudioProjectSettings {
    uint32_t sampleRate = 48000;
    uint32_t frameSize = 512;  // samples per processing block (and spatializer frame): latency vs CPU
    // Sounds mixed at once (instruments playing). When more want to play, the least audible ones become
    // virtual: their time goes on, nothing is mixed, and they come back when there is room.
    int maxVoices = 128;
    int maxSpatialVoices = 32;  // of those, how many 3D events go through the spatializer (HRTF); the rest are panned
    float virtualBelowDb = -60.0f;  // a sound heard quieter than this is virtual
    int cacheMb = 256;  // memory for decoded sounds; the least recently played ones are dropped beyond it
    std::string device;  // the output device by name ("" = the system's default)
    // Web builds: the most milliseconds of sound mixed ahead. The engine mixes on the page's thread, a little more than
    // one frame of the game ahead; a frame longer than this breaks the sound off.
    int webMaxAheadMs = 250;
    bool compressInBuilds = true;  // game builds write sounds as ADPCM at `sampleRate` (me/audio/SoundFile.h)
    // game builds bake the events that ask for it (AudioEventDesc::bake, me/audio/Bake.h) into Ogg Vorbis sounds of
    // this quality (-0.1 .. 1; 0.5 is about 160 kbit/s for stereo)
    bool bakeInBuilds = true;
    float bakeQuality = 0.5f;
    std::vector<AudioParameterDesc> globalParameters;  // e.g. "TimeOfDay": every event can use them
    nlohmann::json spatializer;  // settings of the spatializer package (e.g. Steam Audio: HRTF file)

    nlohmann::json toJson() const;
    static AudioProjectSettings fromJson(const nlohmann::json& j);
};

bool readJsonFile(const std::filesystem::path& file, nlohmann::json& out, std::string* error = nullptr);
bool writeJsonFile(const std::filesystem::path& file, const nlohmann::json& value, std::string* error = nullptr);

// Creates what is missing of a project's Audio/ folder (Sources/, Events/, Mixer.json,
// audio.project.json). Returns true if anything was created.
bool ensureAudioProject(const std::filesystem::path& audioDir);

// 32-bit FNV-1a of a parameter name (the AudioParameters component stores names as hashes, like
// AnimationParameters; C#: Audio.SetParameter).
uint32_t parameterHash(std::string_view name);

}  // namespace me::audio
