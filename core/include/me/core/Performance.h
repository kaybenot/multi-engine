#pragma once
// Performance statistics of the running process: always on, in every build (editor, game client,
// dedicated server), independent of the profiler package. A ring of the last 1024 frames keeps one
// value per frame of every metric: the engine's built-in statistics (Stat) and the metrics packages
// and games register. Reading never allocates.
//
//   // a package's metric (once, e.g. when the package starts)
//   static const perf::MetricId voices = perf::metric("Audio: voices", perf::Unit::Count, perf::Kind::Value, "Audio");
//   perf::set(voices, activeVoices);
//
//   // time a part of the frame: ms per frame in the ring, a zone in the profiler while it records
//   static const perf::MetricId ai = perf::metric("AI", perf::Unit::Milliseconds, perf::Kind::Time);
//   { perf::Measure m(ai); updateAgents(); }
//
//   // read: the last frame, averages and percentiles over a window, history
//   const float fps = perf::value(perf::Stat::Fps);
//   perf::Stats s;
//   if (perf::stats(perf::Stat::FrameTime, 300, s)) log("p99 {} ms", s.p99);
//
//   // the time of an existing profiler zone each frame, without recording
//   const perf::MetricId physics = perf::watch("Physics: step");
//
// Every main loop calls perf::frame() once per frame (the editor, the game client, the dedicated
// server: per tick). The frame's values are written into the ring then.
//
// C#: MultiEngine.Performance (the same metrics, the same ring).
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace me::profiling {
class Sink;
}

namespace me::perf {

using MetricId = uint16_t;
inline constexpr MetricId kNoMetric = 0xFFFF;
/// How many frames the ring keeps.
inline constexpr uint32_t kHistory = 1024;
/// How many metrics a process can have (built-in ones included).
inline constexpr uint32_t kMaxMetrics = 512;

/// What a metric's values are (shown with them, written to CSV headers).
enum class Unit : uint8_t {
    Count,         ///< draw calls, entities, players
    Milliseconds,  ///< times
    Bytes,         ///< memory, bytes per frame
    Percent,       ///< 0..100
    PerSecond,     ///< rates (FPS, ticks per second)
    BytesPerSecond,
};
const char* unitName(Unit unit);  ///< "ms", "B", "%", "/s", "B/s", ""

/// How a metric's value for a frame is made.
enum class Kind : uint8_t {
    Value,     ///< the last value set (kept until set again): entities, memory, ping
    PerFrame,  ///< the sum of add() during the frame (0 when nothing was added): spawned enemies, bytes sent
    Time,      ///< milliseconds summed during the frame (Measure, add): a zone in the profiler too
};

/// The engine's built-in statistics: fixed ids, always registered. Values the process does not have
/// stay 0 (a dedicated server has no GPU, a client without a connection no ping).
enum class Stat : MetricId {
    // frame (group "Frame")
    FrameTime,        ///< ms between the starts of two frames
    Fps,              ///< 1000 / FrameTime
    CpuMain,          ///< ms the main thread worked (the frame without the waits below)
    CpuRender,        ///< ms recording and submitting the frame's rendering (part of CpuMain)
    WaitGpu,          ///< ms waiting for the GPU to finish an earlier frame (fence)
    WaitSwapchain,    ///< ms waiting for a swapchain image (with vsync: often the display)
    WaitPresent,      ///< ms in present (with vsync: may wait for the display)
    WaitFrameLimit,   ///< ms the frame rate limit held the next frame back
    GpuFrame,         ///< GPU ms of the frame's rendering (a few frames old; 0 = not measured)
    // rendering (group "Rendering")
    DrawCalls,
    Triangles,
    RenderPasses,     ///< render graph passes executed
    // world (group "World")
    Entities,         ///< entities of the client's world (a server: its maps' worlds)
    // memory (group "Memory")
    ManagedHeap,      ///< bytes of the C# heap
    GcCount,          ///< garbage collections in this frame
    GcPause,          ///< ms the garbage collector paused threads in this frame
    GpuMemory,        ///< bytes of GPU memory in use by the process
    GpuBudget,        ///< bytes the driver lets the process use (0 = unknown)
    ProcessMemory,    ///< bytes of the process (working set / resident)
    // network, client (group "Network")
    Ping,             ///< round trip ms to the server
    Jitter,           ///< variation of the round trip (ms)
    PacketLoss,       ///< % of packets lost
    BytesIn,          ///< bytes received per second
    BytesOut,         ///< bytes sent per second
    SnapshotAge,      ///< ms since the newest state from the server arrived
    InterpolationDelay,  ///< ms the client shows the world behind the newest state (interpolation buffer)
    // server (group "Server"): the local server, or the one connected to when it sends its statistics
    ServerTickTime,   ///< ms of the last tick
    ServerTickRate,   ///< ticks in the last second
    ServerTargetRate, ///< ticks per second the server should make
    ServerEntities,
    ServerPlayers,
    ServerBytesPerClient,  ///< bytes per second sent to a client (average over clients)
    // frame (group "Frame"; last, so that the numbers above stay)
    ShownFps,         ///< pictures sent to the display per second, over the last half second: more than Fps with frame generation
    // The whole of what the GPU did for a frame, and how evenly the pictures came (0 = not measured). Known a few frames
    // late and then written to the frame they belong to (setPast), so the newest frames still have older values.
    GpuTotal,         ///< GPU ms of everything the frame sent, the UI and the window's image too (GpuFrame: the scene's passes only)
    GpuUi,            ///< GPU ms of the pass on the window's image: the game's UI, overlays (part of GpuTotal)
    GpuIdle,          ///< ms between two frames' ends in which the GPU did nothing for this process: no work yet, a wait for the display
    GpuInterval,      ///< ms from the GPU's end of the frame before to its end of this one: GpuTotal + GpuIdle
    TimeStep,         ///< ms the game moved on by in the frame (its delta time)
    MotionError,      ///< GpuInterval - TimeStep: how far the movement in a picture is from the time it really took (either sign)
    PresentInterval,  ///< ms from handing the picture before to the display (the start of the present call) to handing over this one
    Count
};
constexpr MetricId id(Stat stat) { return static_cast<MetricId>(stat); }

/// A metric's description (names are kept for the whole process).
struct MetricInfo {
    const char* name = "";
    const char* group = "";  ///< the module it belongs to: "Frame", "Rendering", "Physics", "Game", ...
    Unit unit = Unit::Count;
    Kind kind = Kind::Value;
    bool watch = false;      ///< the time of a profiler zone (watch())
};

/// Registers a metric (or finds the one with this name: the same name gives the same id). Call once
/// and keep the id: registering takes a lock and copies the texts. kNoMetric when kMaxMetrics are used.
///
///     static const perf::MetricId enemies = perf::metric("Enemies", perf::Unit::Count, perf::Kind::Value, "Game");
MetricId metric(std::string_view name, Unit unit = Unit::Count, Kind kind = Kind::Value, std::string_view group = "Game");
/// The metric with this name, or kNoMetric.
MetricId find(std::string_view name);
/// How many metrics are registered (ids 0 .. count()-1).
uint32_t count();
/// A metric's description; ids out of range give an empty one.
const MetricInfo& info(MetricId id);

/// Sets a metric's value for this frame (any thread).
void set(MetricId id, double value);
/// Adds to a metric's value for this frame (any thread): PerFrame and Time metrics.
void add(MetricId id, double value);
inline void set(Stat stat, double value) { set(id(stat), value); }
/// A value that is known only later (the GPU's times): written to the frame it belongs to, `frame` as frames() was while
/// that frame ran, and the metric's value from now on. Frames the ring no longer has are left out. On the main thread.
void setPast(MetricId id, uint64_t frame, double value);
inline void setPast(Stat stat, uint64_t frame, double value) { setPast(id(stat), frame, value); }
inline void add(Stat stat, double value) { add(id(stat), value); }

/// Times a scope into a Time metric (and, while the profiler records, a zone named after the metric).
///
///     static const perf::MetricId ai = perf::metric("AI", perf::Unit::Milliseconds, perf::Kind::Time);
///     { perf::Measure m(ai); updateAgents(); }
class Measure {
public:
    explicit Measure(MetricId id);
    explicit Measure(Stat stat) : Measure(perf::id(stat)) {}
    ~Measure();
    Measure(const Measure&) = delete;
    Measure& operator=(const Measure&) = delete;

private:
    MetricId id_;
    profiling::Sink* sink_;
    int64_t start_;
};

/// Ends the frame of the process's main loop and starts the next one: writes every metric's value
/// into the ring (resets PerFrame / Time metrics), measures the frame time, looks for a spike. Once
/// per frame, on the main thread.
void frame();
/// Frames since the process started (the newest complete frame is frames() - 1).
uint64_t frames();

/// The value of the last complete frame.
float value(MetricId id);
inline float value(Stat stat) { return value(id(stat)); }
/// The value of a complete frame the ring still has (0 for others).
float valueAt(MetricId id, uint64_t frame);
inline float valueAt(Stat stat, uint64_t frame) { return valueAt(id(stat), frame); }
/// The value being collected for the frame now running (a Value metric: the last one set).
double current(MetricId id);

/// Average, extremes and percentiles over a window of frames.
struct Stats {
    float average = 0, min = 0, max = 0, median = 0, p95 = 0, p99 = 0;
    float low1 = 0;   ///< the average of the lowest 1% of values ("1% low" of FPS)
    float high1 = 0;  ///< the average of the highest 1% (the slowest 1% of frame times)
    uint32_t samples = 0;
};
/// Statistics of the last `frames` frames (0 = all the ring keeps). Percentiles interpolate between
/// the two nearest values. False when the metric has no values yet. Never allocates.
bool stats(MetricId id, uint32_t frames, Stats& out);
inline bool stats(Stat stat, uint32_t frames, Stats& out) { return stats(id(stat), frames, out); }
/// How many of the newest frames together last `seconds` (at least 1 when there are frames).
uint32_t framesIn(double seconds);
/// Copies the newest values (oldest first, the newest last) into `out`; returns how many.
uint32_t history(MetricId id, std::span<float> out);
inline uint32_t history(Stat stat, std::span<float> out) { return history(id(stat), out); }

// ---- zones of the profiler watched without recording

/// Sums each frame the time of the profiler zone named `zone` (all threads; nested zones of the same
/// name count once) into a Time metric in group "Zones", and returns it. Zones nobody watches cost
/// nothing more while there are no watches; with watches, a lookup of the zone's description.
MetricId watch(std::string_view zone);
/// Stops watching (the metric stays, with 0 from now on).
void unwatch(std::string_view zone);

// ---- spikes: frames much longer than the ones before

struct SpikeZone {
    MetricId metric = kNoMetric;  ///< a watched zone or a Time metric
    float ms = 0;
};
struct Spike {
    uint64_t frame = 0;
    float frameMs = 0;
    float thresholdMs = 0;
    uint32_t zoneCount = 0;
    SpikeZone zones[8];  ///< the longest watched zones and Time metrics of that frame, longest first
};
/// A frame longer than `ms` is a spike. 0 (default): automatic, twice the average of recent frames
/// and at least 8 ms more.
void setSpikeThreshold(float ms);
float spikeThreshold();
/// Spikes since the process started (the id of the newest is spikeCount() - 1).
uint64_t spikeCount();
/// The newest spikes (newest last, at most 32 are kept); returns how many were copied.
uint32_t spikes(std::span<Spike> out);

// ---- text, files, benchmarks

/// A short line about the last `frames` frames (0 = the whole ring): FPS and 1% low, frame time with
/// p95 / p99, CPU, GPU, waits, draw calls, ping, memory. Returns its length (written up to `capacity`
/// - 1 bytes, zero terminated).
size_t summary(char* buffer, size_t capacity, uint32_t frames = 0);
std::string summary(uint32_t frames = 0);
/// Writes the last `frames` frames (0 = the whole ring) of every metric as CSV: one row per frame,
/// one column per metric ("Frame time (ms)").
bool writeCsv(const std::filesystem::path& file, uint32_t frames, std::string* error = nullptr);
/// Benchmark mode (--benchmark <seconds> <file.csv>): from now on every frame is kept; after `seconds`
/// the frames go to `file` (and the statistics of every metric to <file>.summary.csv) and
/// benchmarkFinished() turns true: the main loop then quits.
void startBenchmark(double seconds, const std::filesystem::path& file);
bool benchmarkRunning();
bool benchmarkFinished();
/// Reads `--benchmark <seconds> <file>` from a command line and starts it. Returns how many arguments
/// at argv[i] it used (0: not this option).
int benchmarkArgument(int argc, char** argv, int i);

// ---- values sampled once per frame by their owners

/// Called by frame() right before the frame's values are written (main thread): owners of values
/// that are cheaper to read once per frame (the C# heap, the process's memory) set them here.
using Sampler = void (*)(void* user);
void addSampler(Sampler sampler, void* user);
void removeSampler(Sampler sampler, void* user);

}  // namespace me::perf
