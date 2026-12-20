#pragma once
// Rendering an event to samples without a device, faster than real time and the same every time: "Render to new
// file" in the Audio Designer, exports, freezing, assistants that "listen" to an event.
//
// Each render runs an engine of its own (AudioEngine::createOffline: no device, its own decoded sounds, a fixed
// random seed), so it works while the editor plays through the process's engine. 3D events are panned by the
// built-in panner: the spatializer of the process stays with the engine that plays.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "me/audio/AudioEvent.h"
#include "me/audio/Loudness.h"
#include "me/core/Types.h"

namespace me::audio {

struct RenderOptions {
    std::filesystem::path audioDir;  // the project's Audio/ folder; empty: the active AssetDatabase's
    const MixerDesc* mixer = nullptr;  // null: Audio/Mixer.json
    float startTime = 0.0f;   // seconds of the event's timeline to start from
    // Seconds of output at most. A looping event is released at `releaseAt` (< 0: at its timeline's length, so
    // the loop region plays once and the rest of the timeline follows) and the render ends when it is over.
    float maxSeconds = 600.0f;
    float releaseAt = -1.0f;
    float tailSeconds = 0.0f;  // silence after the event ends (reverb tails of buses ring out into it)
    uint32_t seed = 1;
    std::vector<std::pair<std::string, float>> parameters;  // start values of the event's parameters
    bool positioned = false;  // 3D: the event at `position`, the listener at the origin looking along -Z
    Vec3 position;
    // Only these tracks of the event (by index) are heard; empty: all.
    std::vector<int> tracks;
};

struct RenderResult {
    std::vector<float> samples;  // interleaved stereo
    uint32_t sampleRate = 0;
    uint64_t frames = 0;
    Loudness loudness;
    uint32_t latencyFrames = 0;  // the tracks' sound starts this late (their chains' latency, AudioEngine::trackLatency)
};

// Renders `event` (an .audioevent's description). False with `error` when the engine cannot start.
bool renderEvent(const AudioEventDesc& event, const RenderOptions& options, RenderResult& out, std::string* error = nullptr);

// Writes interleaved float samples as a .wav: 16 or 24-bit PCM, or 32-bit float (bits 32).
bool writeWavFile(const std::filesystem::path& file, const float* samples, uint64_t frames, uint32_t channels, uint32_t sampleRate,
                  int bits = 24, std::string* error = nullptr);

}  // namespace me::audio
