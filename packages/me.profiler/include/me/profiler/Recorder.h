#pragma once
// Collects profiling data while recording (the engine's profiling Sink, me/core/Profiler.h).
//
// Every thread writes into its own buffer (the lock is only ever contended while a frame is
// being closed). A frame of the chosen track (e.g. "Editor") closes the current frame: the
// zones finished since the previous one move into it. The newest `maxFrames` frames are kept.
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "me/core/Profiler.h"
#include "me/profiler/Capture.h"

namespace me::profiler {

class Sampler;

class Recorder final : public profiling::Sink, public profiling::Controller {
public:
    // One per process: profiling scopes may run on any thread at any time.
    static Recorder& instance();

    // ---- Controller
    bool recording() const override { return recording_; }
    void start(const char* frameTrack, uint32_t maxFrames) override;
    bool stop(const std::filesystem::path& file, std::string* error) override;

    void stop();  // keeps the data (snapshot() still works)
    void clear();
    void setSource(std::string source) { source_ = std::move(source); }
    uint32_t maxFrames() const { return maxFrames_; }
    size_t frameCount() const;
    uint64_t framesRecorded() const { return framesRecorded_; }  // ever, including dropped ones
    // Everything recorded so far (or since the last clear) as a capture.
    // `withSamples`: also the C++ samples with their symbols (slower: the live view leaves them out).
    Capture snapshot(bool withSamples = true) const;
    /// C++ sampling (Windows x64): the engine's named threads' call stacks `hz` times a second while
    /// recording, shown as functions with the time they took (PDB symbols). Costs the sampled threads about 30-90 us per frame at 1 kHz (up to ~12% in CPU-heavy frames: docs/design/profiler-benchmark.md).
    void setSampling(bool on, uint32_t hz = 1000);
    bool sampling() const { return samplingWanted_; }
    static bool samplingAvailable();

    // ---- Sink
    void begin(const profiling::ZoneDesc* zone) override;
    void begin(const char* name) override;
    void end() override;
    void arg(std::string_view text) override;
    void arg(double value) override;
    void alloc(int64_t bytes) override;
    void counter(const char* name, double value) override;
    void frame(const char* track) override;
    void gpu(const profiling::GpuZone& zone) override;

private:
    Recorder();
    ~Recorder() override;
    struct RecZone {
        const char* name;
        const profiling::ZoneDesc* desc;  // null: a zone named at run time
        uint64_t start, end;
        uint16_t depth, thread;
        const char* argText;  // interned
        double argValue;
        uint8_t argKind;      // 0 none, 1 text, 2 value
        int64_t alloc;        // -1: not measured
    };
    struct ThreadBuffer {
        std::mutex mutex;
        uint16_t index = 0;
        uint32_t generation = 0;  // recordings started; old data is dropped on a new one
        const char* name = nullptr;  // profiling::setThreadName
        uint64_t osId = 0;
        std::vector<RecZone> open;   // stack (end not set yet)
        std::vector<RecZone> done;
        std::vector<std::pair<const char*, double>> counters;
        std::vector<profiling::GpuZone> gpu;
    };
    void push(const char* name, const profiling::ZoneDesc* desc);
    struct RecFrame {
        uint64_t start = 0, end = 0;
        std::vector<RecZone> zones;
        std::vector<std::pair<const char*, double>> counters;
        std::vector<profiling::GpuZone> gpu;  // arrived during this frame (its work is a few frames older)
    };

    ThreadBuffer& buffer();
    uint64_t now() const;

    std::atomic<bool> recording_{false};
    std::string source_ = "Engine";
    const char* frameTrack_ = "";
    uint32_t maxFrames_ = 600;
    std::atomic<uint32_t> generation_{0};
    std::chrono::steady_clock::time_point origin_{};
    uint64_t frameStart_ = 0;
    uint64_t framesRecorded_ = 0;
    mutable std::mutex mutex_;  // frames_, threads_
    std::deque<RecFrame> frames_;
    std::vector<std::unique_ptr<ThreadBuffer>> threads_;  // never shrinks: thread_local pointers stay valid
    std::unique_ptr<Sampler> sampler_;
    bool samplingWanted_ = false;
    uint32_t samplingHz_ = 1000;
};

// "2026-11-09 14:03:12" and "20261109-140312" (file names) for captures.
std::string localTimeText(bool forFileName);

}  // namespace me::profiler
