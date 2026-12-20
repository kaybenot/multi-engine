#pragma once
// The shapes of sounds for the Audio Designer's clips and the sound inspector: per sound a list of peaks (the
// lowest and highest sample of every 256 frames), made on a worker thread the first time a sound is shown and
// kept in the project's Library/AudioPeaks/<asset id>.peaks, so a project's sounds are decoded for drawing once.
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <imgui.h>

#include "me/assets/AssetDatabase.h"
#include "me/core/SerialJobs.h"

namespace me::editor {
class EditorContext;

struct Waveform {
    std::vector<float> peaks;  // (min, max) per peak
    uint32_t framesPerPeak = 256;
    uint32_t sampleRate = 48000;
    uint32_t channels = 1;
    float seconds = 0.0f;
    size_t count() const { return peaks.size() / 2; }
};

class WaveformCache {
public:
    WaveformCache() = default;
    ~WaveformCache();
    WaveformCache(const WaveformCache&) = delete;
    WaveformCache& operator=(const WaveformCache&) = delete;

    // The sound's shape, or null while it is being made (ask again next frame) or when the file cannot be read.
    const Waveform* get(EditorContext& context, AssetId sound);
    // Forgets everything (the project's files changed): shapes are read again, from Library/ when still current.
    void clear();

    // Draws the part [from, to] seconds of a sound into a rectangle. `gain` scales it (a clip's volume). `reverse`:
    // `to` at the left edge, `from` at the right (a clip that plays its sound backwards).
    static void draw(ImDrawList* draw, const Waveform& wave, ImVec2 min, ImVec2 max, float from, float to, ImU32 color, float gain = 1.0f, bool reverse = false);

private:
    struct Entry {
        std::shared_ptr<Waveform> wave;  // null: being made, or failed
        bool failed = false;
    };
    struct Job {
        AssetId id;
        std::filesystem::path file;
        std::filesystem::path cacheFile;
    };
    void makeNext();  // one piece of work_: the next sound asked for

    std::unordered_map<AssetId, Entry> entries_;
    std::mutex mutex_;
    std::deque<Job> jobs_;
    std::vector<std::pair<AssetId, std::shared_ptr<Waveform>>> results_;
    uint64_t generation_ = 0;  // results of before a clear() are dropped
    uint64_t jobGeneration_ = 0;
    SerialJobs work_;  // one sound after another in the background (the last member: destroyed first)
};

}  // namespace me::editor
