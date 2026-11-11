#pragma once
// The files of a project's sound project (the Audio/ folder, like an FMOD Studio project inside the
// engine):
//
//   Audio/
//     audio.project.json   output settings (sample rate, processing block size), global parameters
//                          and the spatializer's settings ("spatializer": {...}, read by that package)
//     Mixer.json           the buses events play into (Master + named buses) and snapshots
//     Sources/             the sound files (wav, ogg, flac, mp3), any subfolders
//     Events/              *.audioevent: what game code plays (AudioEmitter, Audio.PlayOneShot)
//
// An audio event is a small timeline, like an FMOD event: tracks of instruments placed in time
// (each instrument plays one of its sounds: random, shuffle or sequential), an optional loop region,
// parameters (game code sets them: "Speed", "Health") that drive automation curves (a track's volume
// or pitch against a parameter) and trigger conditions (an instrument plays only while a parameter
// is in a range). Around it the event's macros: volume and pitch with randomization, the bus, 3D
// (distance attenuation, HRTF), voice limits, cooldown, fades.
//
// A simple event (one sound or a few to pick from) is one track with one instrument at 0 s; files
// of stage 1 ({"sounds": [...]} without tracks) are read that way. Every file is JSON written by the
// editor (Audio Designer, Audio Event inspector) and readable / editable by hand or by AI tools.
// Missing keys keep defaults.
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"

namespace me::audio {

enum class Playlist : uint8_t { Random, Shuffle, Sequential };
// How loudness falls with distance between minDistance and maxDistance (see distanceGain()).
enum class Rolloff : uint8_t { Inverse, Linear, None };
// What happens when an event is already playing maxInstances times: the oldest one stops, or the
// new one does not play.
enum class Stealing : uint8_t { Oldest, None };

struct AudioEventSound {
    AssetId source = 0;   // a sound file under Audio/
    float weight = 1.0f;  // chance among the others (Random playlist)
};

// A value game code sets on a playing event (local) or for every event (global, audio.project.json).
struct AudioParameterDesc {
    std::string name;
    float min = 0.0f;
    float max = 1.0f;
    float defaultValue = 0.0f;
    float seekSpeed = 0.0f;  // units per second the value moves towards what is set; 0 = at once

    nlohmann::json toJson() const;
    static AudioParameterDesc fromJson(const nlohmann::json& j);
};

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

// Something placed on a track's timeline that plays one of its sounds.
struct AudioInstrument {
    std::string name;
    float start = 0.0f;   // seconds on the event's timeline
    float length = 0.0f;  // seconds it may play; 0 = the sound's own length (a looping one: until the event stops)
    std::vector<AudioEventSound> sounds;
    Playlist playlist = Playlist::Random;
    bool loop = false;  // repeat the sound while the instrument plays
    float volumeDb = 0.0f;
    float volumeRandomDb = 0.0f;
    float pitchSemitones = 0.0f;
    float pitchRandomSemitones = 0.0f;
    float fadeIn = 0.0f;   // seconds
    float fadeOut = 0.0f;  // seconds, before the instrument's end (length > 0)
    float probability = 1.0f;  // chance to play when the playhead reaches it
    // Trigger condition (like FMOD's parameter sheets): plays only if this parameter is within
    // [conditionMin, conditionMax] when the playhead reaches the instrument. Empty = always.
    std::string conditionParameter;
    float conditionMin = 0.0f;
    float conditionMax = 1.0f;

    float end() const { return start + length; }
};

struct AudioTrack {
    std::string name = "Audio 1";
    float volumeDb = 0.0f;
    bool mute = false;
    std::vector<AudioInstrument> instruments;
    std::vector<AutomationCurve> automation;
};

struct AudioEventDesc {
    std::vector<AudioTrack> tracks;
    std::vector<AudioParameterDesc> parameters;  // local parameters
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
    std::string bus;      // a bus of Mixer.json ("" = Master)
    // 3D
    bool spatial = true;  // false: 2D (UI, music): same volume everywhere, no panning
    float spatialBlend = 1.0f;  // 0 = 2D .. 1 = fully 3D
    float minDistance = 1.0f;   // meters: full volume up to here
    float maxDistance = 40.0f;  // meters: Inverse holds its level from here on, Linear is silent
    Rolloff rolloff = Rolloff::Inverse;
    bool hrtf = true;           // spatializer: binaural (HRTF) for headphones; false: speaker panning
    bool airAbsorption = true;  // spatializer: far sounds lose their highs
    bool occlusion = true;      // spatializer: walls between the sound and the listener muffle it
    bool reverb = true;         // spatializer: the room's reverb (AcousticGeometry around the listener)
    // voices
    int maxInstances = 0;  // 0 = unlimited
    Stealing stealing = Stealing::Oldest;
    float cooldown = 0.0f;  // seconds: plays closer together than this are skipped
    float fadeIn = 0.0f;    // seconds
    float fadeOut = 0.05f;  // seconds, when stopped (Audio.Stop, the entity goes away)

    // ---- simple events: one track, one instrument at 0 s, no loop region, no automation / conditions
    bool isSimple() const;
    // The instrument a simple event edits (created if there is none).
    AudioInstrument& simpleInstrument();
    // Plays until stopped: a loop region or a looping instrument without a length.
    bool loops() const;
    // Seconds of the timeline: the end of the last instrument with a length, or of the loop region
    // (instruments without a length count as `soundLength`).
    float timelineLength(float soundLength = 0.0f) const;
    const AudioParameterDesc* findParameter(const std::string& name) const;
    // Every sound the event can play.
    std::vector<AssetId> allSounds() const;

    nlohmann::json toJson() const;
    static AudioEventDesc fromJson(const nlohmann::json& j);
};

bool readAudioEvent(const std::filesystem::path& file, AudioEventDesc& out, std::string* error = nullptr);
bool writeAudioEvent(const std::filesystem::path& file, const AudioEventDesc& desc, std::string* error = nullptr);

// Loudness (0..1) of a sound `distance` meters away:
//   Inverse: min / distance (physical: -6 dB per doubling), held at its value beyond maxDistance
//   Linear:  1 at minDistance down to 0 at maxDistance
//   None:    1
float distanceGain(Rolloff rolloff, float distance, float minDistance, float maxDistance);

inline float dbToGain(float db) { return db <= -80.0f ? 0.0f : std::pow(10.0f, db / 20.0f); }
inline float semitonesToPitch(float semitones) { return std::pow(2.0f, semitones / 12.0f); }

// ---- Mixer.json
struct BusDesc {
    std::string name;
    float volumeDb = 0.0f;
};

// A mixer state that blends in on top of the designed one: e.g. "Underwater" (everything quieter and
// muffled), "Pause" (only music and UI). Game code starts and stops them (Audio.StartSnapshot).
struct SnapshotBus {
    std::string bus;         // "Master" or a bus
    float volumeDb = 0.0f;   // added at full intensity
    float lowpassHz = 0.0f;  // 0 = unchanged; else the bus is muffled down to this frequency
};
struct SnapshotDesc {
    std::string name;
    float fadeIn = 0.5f;   // seconds
    float fadeOut = 0.5f;  // seconds
    std::vector<SnapshotBus> buses;
};

struct MixerDesc {
    float masterVolumeDb = 0.0f;
    std::vector<BusDesc> buses;  // all under Master
    std::vector<SnapshotDesc> snapshots;

    const SnapshotDesc* findSnapshot(const std::string& name) const;
    nlohmann::json toJson() const;
    static MixerDesc fromJson(const nlohmann::json& j);
    // Music, SFX, UI, Ambience: what a new project starts with.
    static MixerDesc defaults();
};

// ---- audio.project.json
struct AudioProjectSettings {
    uint32_t sampleRate = 48000;
    uint32_t frameSize = 512;  // samples per processing block (and spatializer frame): latency vs CPU
    int maxVoices = 128;       // sounds playing at once; more are not started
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
