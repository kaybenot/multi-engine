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
    uint32_t arg = UINT32_MAX;  // index into Capture::args (a text or a number given with the zone)
    int64_t alloc = -1;         // managed (C#) bytes allocated inside it, -1 = not measured
    uint64_t duration() const { return end - start; }
};

// Where a zone is in the code (version 2): by name index (Capture::sources[name]).
struct ZoneSource {
    std::string file;      // as the compiler saw it (C++: absolute path; C#: the script's path)
    std::string function;
    uint32_t line = 0;
    uint32_t flags = 0;    // profiling::zone_flag (Wait)
    bool known() const { return !file.empty(); }
};

// GPU work on the capture's clock (version 3): render graph passes (depth 0) and the labelled groups
// inside them, per track (the graph's label: "Game", "Scene view").
struct GpuZone {
    uint32_t name = 0;   // index into Capture::names
    uint32_t track = 0;  // index into Capture::names
    uint16_t depth = 0;  // row in the track: groups of passes, the pass, labels inside it
    uint64_t start = 0, end = 0;
    uint8_t kind = 0;    // profiling::GpuZoneKind: 0 pass, 1 label inside a pass, 2 group of passes ("gpuKinds", optional)
    uint64_t duration() const { return end - start; }
};
// A sampled call stack (version 3, C++ sampling): its functions innermost first,
// Capture::sampleStacks[first .. first + count) as indices into Capture::functions.
struct Sample {
    uint16_t thread = 0;
    uint64_t time = 0;  // ns, the capture's clock
    uint32_t first = 0;
    uint16_t count = 0;
};
struct SampledFunction {
    std::string name;    // "me::render::SceneRenderer::render"; "[module]" without symbols (C#, drivers)
    std::string module;  // "me.render.universal"
    std::string file;
    uint32_t line = 0;
};
struct ZoneArg {
    bool isText = false;
    std::string text;
    double value = 0;
};

// What a counter is (version 3): its module (the group a package registered it in: "Rendering",
// "Physics", "Network", ...) and unit ("ms", "B", ""). Counters without it are in "Other".
struct CounterInfo {
    std::string group;
    std::string unit;
    bool known() const { return !group.empty(); }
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
    std::vector<ZoneSource> sources;     // per name (may be shorter than names: unknown)
    std::vector<ZoneArg> args;
    std::vector<CounterInfo> counterInfo;  // per name (may be shorter than names)
    std::vector<GpuZone> gpuZones;
    std::vector<Sample> samples;           // sorted by time
    std::vector<uint32_t> sampleStacks;
    std::vector<SampledFunction> functions;
    double sampleIntervalMs = 0;           // between two samples of one thread       // sorted by start; may begin before the first frame (late results)
    std::string gpuClock;                // how GPU times were put on the CPU's clock (empty: no GPU track)

    const CounterInfo* counterMeta(uint32_t name) const { return name < counterInfo.size() && counterInfo[name].known() ? &counterInfo[name] : nullptr; }
    const ZoneSource* zoneSource(uint32_t name) const { return name < sources.size() && sources[name].known() ? &sources[name] : nullptr; }
    bool isWait(uint32_t name) const { return name < sources.size() && (sources[name].flags & 1u); }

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
    int64_t allocBytes = -1;  // managed allocations inside (-1: not measured)
};
std::vector<ZoneStats> summarize(const Capture& capture, size_t firstFrame, size_t frameCount);
// The zones of a frame range as a call tree: a root per thread, then zones merged by their path of
// names (the same zone called from two places is two nodes). Times summed over the range.
struct CallNode {
    uint32_t name = UINT32_MAX;  // index into Capture::names; UINT32_MAX: a thread's root
    uint16_t thread = 0;
    uint16_t depth = 0;          // 0: a thread's root
    uint32_t parent = UINT32_MAX;
    std::vector<uint32_t> children;
    uint32_t calls = 0;
    double totalMs = 0, selfMs = 0, maxMs = 0;
    int64_t allocBytes = -1;
};
std::vector<CallNode> callTree(const Capture& capture, size_t firstFrame, size_t frameCount);
// The innermost zone open on `thread` at `time` (its name index), or UINT32_MAX.
uint32_t zoneAt(const Capture& capture, uint16_t thread, uint64_t time);
// Functions in the samples of a frame range: self (the innermost frame) and total (anywhere in the
// stack, once per sample), and the zone they spent most samples in.
struct FunctionStats {
    uint32_t function = 0;
    uint32_t selfSamples = 0, totalSamples = 0;
    uint32_t zone = UINT32_MAX;  // name index of the zone with the most of its samples
    uint32_t zoneSamples = 0;
};
std::vector<FunctionStats> sampledFunctions(const Capture& capture, size_t firstFrame, size_t frameCount);

// Who calls a zone / what it calls (the zone it is nested in on its thread), over frames: name =
// UINT32_MAX for "top level"; ms: the time of the called zone.
struct ZoneEdge {
    uint32_t name = UINT32_MAX;
    uint32_t calls = 0;
    double ms = 0;
};
std::vector<ZoneEdge> callers(const Capture& capture, size_t firstFrame, size_t frameCount, uint32_t name);
std::vector<ZoneEdge> callees(const Capture& capture, size_t firstFrame, size_t frameCount, uint32_t name);

// Two frame ranges (of one capture or two files) zone by zone (by name), per frame on average.
struct ZoneDiff {
    std::string name;
    double totalA = 0, totalB = 0, selfA = 0, selfB = 0, callsA = 0, callsB = 0;
};
std::vector<ZoneDiff> compare(const Capture& a, size_t aFirst, size_t aCount, const Capture& b, size_t bFirst, size_t bCount);

}  // namespace me::profiler
