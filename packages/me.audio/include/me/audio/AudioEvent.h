#pragma once
// The files of a project's sound project (the Audio/ folder, like an FMOD Studio project inside the
// engine):
//
//   Audio/
//     audio.project.json   output settings (sample rate, processing block size) and the
//                          spatializer's settings ("spatializer": {...}, read by that package)
//     Mixer.json           the buses events play into: Master + named buses with a volume
//     Sources/             the sound files (wav, ogg, flac, mp3), any subfolders
//     Events/              *.audioevent: what game code plays (AudioEmitter, Audio.PlayOneShot)
//
// An audio event names one or more sounds and how to play them: a playlist (random, shuffle,
// sequential), volume and pitch with randomization, looping, 3D (distance attenuation, HRTF), voice
// limits and a cooldown. Every file is JSON written by the editor (Audio Event inspector) and
// readable / editable by hand or by AI tools. Unknown keys are kept off; missing keys keep defaults.
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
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

struct AudioEventDesc {
    std::vector<AudioEventSound> sounds;
    Playlist playlist = Playlist::Random;
    float volumeDb = 0.0f;              // decibels (0 = the file as it is, -6 = half as loud)
    float volumeRandomDb = 0.0f;        // each play: up to this many dB quieter
    float pitchSemitones = 0.0f;        // 12 = an octave up
    float pitchRandomSemitones = 0.0f;  // each play: +/- this much
    bool loop = false;
    bool stream = false;  // read the file while playing (music, long ambiences) instead of decoding it all
    std::string bus;      // a bus of Mixer.json ("" = Master)
    // 3D
    bool spatial = true;  // false: 2D (UI, music): same volume everywhere, no panning
    float spatialBlend = 1.0f;  // 0 = 2D .. 1 = fully 3D
    float minDistance = 1.0f;   // meters: full volume up to here
    float maxDistance = 40.0f;  // meters: Inverse holds its level from here on, Linear is silent
    Rolloff rolloff = Rolloff::Inverse;
    bool hrtf = true;           // spatializer: binaural (HRTF) for headphones; false: speaker panning
    bool airAbsorption = true;  // spatializer: far sounds lose their highs
    // voices
    int maxInstances = 0;  // 0 = unlimited
    Stealing stealing = Stealing::Oldest;
    float cooldown = 0.0f;  // seconds: plays closer together than this are skipped
    float fadeIn = 0.0f;    // seconds
    float fadeOut = 0.05f;  // seconds, when stopped (Audio.Stop, the entity goes away)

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
struct MixerDesc {
    float masterVolumeDb = 0.0f;
    std::vector<BusDesc> buses;  // all under Master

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
    nlohmann::json spatializer;  // settings of the spatializer package (e.g. Steam Audio: HRTF file)

    nlohmann::json toJson() const;
    static AudioProjectSettings fromJson(const nlohmann::json& j);
};

bool readJsonFile(const std::filesystem::path& file, nlohmann::json& out, std::string* error = nullptr);
bool writeJsonFile(const std::filesystem::path& file, const nlohmann::json& value, std::string* error = nullptr);

// Creates what is missing of a project's Audio/ folder (Sources/, Events/, Mixer.json,
// audio.project.json). Returns true if anything was created.
bool ensureAudioProject(const std::filesystem::path& audioDir);

}  // namespace me::audio
