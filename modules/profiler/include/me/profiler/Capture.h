#pragma once
// A profiler recording: frames, the timed zones inside them (per thread, nested) and counter
// values. Saved as .meprof (JSON), exportable as a Chrome trace (Perfetto, chrome://tracing).
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace me::profiler {

struct Zone {
    uint32_t name = 0;    // index into Capture::names
    uint16_t thread = 0;  // index into Capture::threads
    uint16_t depth = 0;   // nesting level within its thread (0 = outermost)
    uint64_t start = 0;   // ns since the capture started
    uint64_t end = 0;
    uint64_t duration() const { return end - start; }
};

struct CounterValue {
    uint32_t name = 0;  // index into Capture::names
    double value = 0;
};

struct Frame {
    uint64_t start = 0;  // ns since the capture started
    uint64_t end = 0;
    uint32_t firstZone = 0;
    uint32_t zoneCount = 0;
    uint32_t firstCounter = 0;
    uint32_t counterCount = 0;
    double milliseconds() const { return static_cast<double>(end - start) / 1e6; }
};

struct Capture {
    std::string source;      // "Editor", "SampleGame (client)", ...
    std::string frameTrack;  // which main loop cut the frames
    std::string created;     // local time, informative
    std::vector<std::string> names;
    std::vector<std::string> threads;
    std::vector<Frame> frames;
    std::vector<Zone> zones;            // grouped by frame (Frame::firstZone), sorted by start
    std::vector<CounterValue> counters;  // grouped by frame

    bool empty() const { return frames.empty(); }
    // Last value of a counter in a frame (or NaN-free fallback `missing`).
    double counter(const Frame& frame, uint32_t name, double missing = 0.0) const;
    int findName(std::string_view name) const;  // -1 if absent

    bool save(const std::filesystem::path& file, std::string* error = nullptr) const;
    static bool load(const std::filesystem::path& file, Capture& out, std::string* error = nullptr);
    // Trace Event Format: open in https://ui.perfetto.dev or chrome://tracing.
    bool exportChromeTrace(const std::filesystem::path& file, std::string* error = nullptr) const;
};

// Per-zone-name totals of one or more frames (hierarchy / "top functions" views).
struct ZoneStats {
    uint32_t name = 0;
    uint32_t calls = 0;
    double totalMs = 0;  // including children
    double selfMs = 0;   // excluding children
    double maxMs = 0;
};
std::vector<ZoneStats> summarize(const Capture& capture, size_t firstFrame, size_t frameCount);

}  // namespace me::profiler
