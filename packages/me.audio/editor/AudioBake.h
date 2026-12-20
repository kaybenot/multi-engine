#pragma once
// What a game build does with audio events that do not need to be computed while the game runs (me/audio/Bake.h):
// their tracks that sound the same every time are rendered into one Ogg Vorbis sound of the build, and the event
// in the build plays it instead. Also the Vorbis encoder (libvorbis, BSD-3-Clause), which only the editor has:
// games decode Vorbis with the decoder miniaudio already contains.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace me::audio {

// Writes interleaved float samples (1 or 2 channels) as Ogg Vorbis, variable bit rate. `quality`: -0.1 .. 1
// (0.5 is about 160 kbit/s for stereo at 48 kHz). The same samples always give the same file.
bool writeOggVorbis(const std::filesystem::path& file, const float* samples, uint64_t frames, uint32_t channels, uint32_t sampleRate,
                    float quality = 0.5f, std::string* error = nullptr);

struct BakeOptions {
    std::filesystem::path projectAudio;  // the project's Audio/ folder (events and sounds as made)
    std::filesystem::path buildAudio;    // the build's Audio/ folder (a copy of it, written over)
    float quality = 0.5f;                // Vorbis quality of baked sounds
    bool measureCpu = true;              // render the first seconds before and after: the report's CPU estimate
};

struct BakeReport {
    struct Event {
        std::string name;                                       // the event's path under Audio/Events
        std::vector<std::string> baked;                         // names of the tracks rendered
        std::vector<std::pair<std::string, std::string>> live;  // tracks that stay live, and why
        uint64_t bytes = 0;                                     // of the baked sound
        float seconds = 0.0f;
        bool streamed = false;
        // the share of one core the event takes while it plays, before and after (measured on this machine)
        float cpuBefore = 0.0f, cpuAfter = 0.0f;
    };
    std::vector<Event> events;
    std::vector<std::string> warnings;
};

// Bakes every event of `projectAudio`/Events whose AudioEventDesc::bake asks for it into `buildAudio`: the baked
// sounds go to Sources/Baked/ (with .meta files: assets of the build), the events are written over with the baked
// track. False with `error` when a file cannot be written; an event that cannot be rendered is left live (warning).
bool bakeAudioEvents(const BakeOptions& options, BakeReport& report, std::string* error = nullptr);

// The report as lines for the build's log.
std::vector<std::string> bakeReportLines(const BakeReport& report);

}  // namespace me::audio
