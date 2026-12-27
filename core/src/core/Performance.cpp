#include "me/core/Performance.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <vector>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <unistd.h>
#endif

namespace me::perf {

namespace {

int64_t nowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Metric {
    MetricInfo info;
    std::atomic<double> current{0.0};
    uint64_t firstFrame = 0;  // the first frame it has a value for
    float last = 0;
    bool seen = false;        // was ever not 0 (only those go to a profiler recording as counters)
    float ring[kHistory] = {};
};

// Metrics are never removed: a fixed array of pointers, read without locks.
std::atomic<Metric*> g_metrics[kMaxMetrics];
std::atomic<uint32_t> g_count{0};
std::atomic<uint64_t> g_frames{0};
std::mutex& registerMutex() {
    static auto* m = new std::mutex();
    return *m;
}
const MetricInfo kEmpty{};

Metric* get(MetricId id) {
    return id < kMaxMetrics ? g_metrics[id].load(std::memory_order_acquire) : nullptr;
}

MetricId registerLocked(std::string_view name, Unit unit, Kind kind, std::string_view group, bool watch) {
    const uint32_t n = g_count.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < n; ++i)
        if (Metric* m = g_metrics[i].load(std::memory_order_relaxed); m && name == m->info.name) return static_cast<MetricId>(i);
    if (n >= kMaxMetrics) {
        logWarn("Performance: more than {} metrics, \"{}\" is not kept", kMaxMetrics, name);
        return kNoMetric;
    }
    auto* m = new Metric();
    m->info.name = profiling::intern(name);
    m->info.group = profiling::intern(group);
    m->info.unit = unit;
    m->info.kind = kind;
    m->info.watch = watch;
    m->firstFrame = g_frames.load(std::memory_order_relaxed);
    g_metrics[n].store(m, std::memory_order_release);
    g_count.store(n + 1, std::memory_order_release);
    return static_cast<MetricId>(n);
}

struct BuiltIn {
    Stat stat;
    const char* name;
    Unit unit;
    Kind kind;
    const char* group;
};
constexpr BuiltIn kBuiltIns[] = {
    {Stat::FrameTime, "Frame time", Unit::Milliseconds, Kind::Value, "Frame"},
    {Stat::Fps, "FPS", Unit::PerSecond, Kind::Value, "Frame"},
    {Stat::CpuMain, "CPU main thread", Unit::Milliseconds, Kind::Value, "Frame"},
    {Stat::CpuRender, "CPU rendering", Unit::Milliseconds, Kind::Time, "Frame"},
    {Stat::WaitGpu, "Wait: GPU", Unit::Milliseconds, Kind::Time, "Frame"},
    {Stat::WaitSwapchain, "Wait: swapchain", Unit::Milliseconds, Kind::Time, "Frame"},
    {Stat::WaitPresent, "Wait: present", Unit::Milliseconds, Kind::Time, "Frame"},
    {Stat::WaitFrameLimit, "Wait: frame limit", Unit::Milliseconds, Kind::Time, "Frame"},
    {Stat::GpuFrame, "GPU frame", Unit::Milliseconds, Kind::Value, "Frame"},
    {Stat::DrawCalls, "Draw calls", Unit::Count, Kind::Value, "Rendering"},
    {Stat::Triangles, "Triangles", Unit::Count, Kind::Value, "Rendering"},
    {Stat::RenderPasses, "Render passes", Unit::Count, Kind::Value, "Rendering"},
    {Stat::Entities, "Entities", Unit::Count, Kind::Value, "World"},
    {Stat::ManagedHeap, "C# heap", Unit::Bytes, Kind::Value, "Memory"},
    {Stat::GcCount, "GC collections", Unit::Count, Kind::PerFrame, "Memory"},
    {Stat::GcPause, "GC pause", Unit::Milliseconds, Kind::Time, "Memory"},
    {Stat::GpuMemory, "GPU memory", Unit::Bytes, Kind::Value, "Memory"},
    {Stat::GpuBudget, "GPU memory budget", Unit::Bytes, Kind::Value, "Memory"},
    {Stat::ProcessMemory, "Process memory", Unit::Bytes, Kind::Value, "Memory"},
    {Stat::Ping, "Ping", Unit::Milliseconds, Kind::Value, "Network"},
    {Stat::Jitter, "Jitter", Unit::Milliseconds, Kind::Value, "Network"},
    {Stat::PacketLoss, "Packet loss", Unit::Percent, Kind::Value, "Network"},
    {Stat::BytesIn, "Bytes in", Unit::BytesPerSecond, Kind::Value, "Network"},
    {Stat::BytesOut, "Bytes out", Unit::BytesPerSecond, Kind::Value, "Network"},
    {Stat::SnapshotAge, "Snapshot age", Unit::Milliseconds, Kind::Value, "Network"},
    {Stat::InterpolationDelay, "Interpolation delay", Unit::Milliseconds, Kind::Value, "Network"},
    {Stat::ServerTickTime, "Server tick time", Unit::Milliseconds, Kind::Value, "Server"},
    {Stat::ServerTickRate, "Server tick rate", Unit::PerSecond, Kind::Value, "Server"},
    {Stat::ServerTargetRate, "Server target tick rate", Unit::PerSecond, Kind::Value, "Server"},
    {Stat::ServerEntities, "Server entities", Unit::Count, Kind::Value, "Server"},
    {Stat::ServerPlayers, "Server players", Unit::Count, Kind::Value, "Server"},
    {Stat::ServerBytesPerClient, "Server bytes per client", Unit::BytesPerSecond, Kind::Value, "Server"},
    {Stat::ShownFps, "FPS shown", Unit::PerSecond, Kind::Value, "Frame"},
    {Stat::GpuTotal, "GPU whole frame", Unit::Milliseconds, Kind::Value, "Frame"},
    {Stat::GpuUi, "GPU UI", Unit::Milliseconds, Kind::Value, "Frame"},
    {Stat::GpuIdle, "GPU idle", Unit::Milliseconds, Kind::Value, "Frame"},
    {Stat::GpuInterval, "GPU frame to frame", Unit::Milliseconds, Kind::Value, "Frame"},
    {Stat::TimeStep, "Time step", Unit::Milliseconds, Kind::Value, "Frame"},
    {Stat::MotionError, "Motion error", Unit::Milliseconds, Kind::Value, "Frame"},
    {Stat::PresentInterval, "Present to present", Unit::Milliseconds, Kind::Value, "Frame"},
};
static_assert(std::size(kBuiltIns) == static_cast<size_t>(Stat::Count), "every Stat needs a description");

bool registerBuiltIns() {
    std::lock_guard lock(registerMutex());
    for (size_t i = 0; i < std::size(kBuiltIns); ++i) {
        const BuiltIn& b = kBuiltIns[i];
        [[maybe_unused]] const MetricId id = registerLocked(b.name, b.unit, b.kind, b.group, false);
    }
    return true;
}
// registered when the core library loads: built-in ids are valid from the start
const bool g_builtIns = registerBuiltIns();

// ---- watched zones

constexpr uint32_t kMaxWatches = 64;
struct Watch {
    std::string name;  // empty: a free slot
    MetricId metric = kNoMetric;
    std::atomic<int64_t> ns{0};
    std::atomic<bool> active{false};
};
Watch g_watches[kMaxWatches];
std::atomic<uint32_t> g_watchCount{0};    // slots in use (some may be inactive)
std::atomic<uint32_t> g_generation{1};    // changes whenever the watched names change
std::atomic<uint32_t> g_epoch{1};         // changes whenever the receiver is added

// a zone's description (or its name pointer) -> the watch it belongs to, cached per generation
struct Slot {
    std::atomic<const void*> key{nullptr};
    std::atomic<uint32_t> value{0};  // generation << 8 | (watch + 1), 0 = not watched
};
constexpr uint32_t kSlots = 4096;
Slot g_slots[kSlots];

int resolve(const char* name) {
    if (!name) return -1;
    const uint32_t n = g_watchCount.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < n; ++i)
        if (g_watches[i].active.load(std::memory_order_relaxed) && g_watches[i].name == name) return static_cast<int>(i);
    return -1;
}

int lookup(const void* key, const profiling::ZoneDesc* desc) {
    const uint32_t gen = g_generation.load(std::memory_order_acquire);
    uint32_t h = static_cast<uint32_t>((reinterpret_cast<uintptr_t>(key) >> 3) * 0x9E3779B1u) & (kSlots - 1);
    for (uint32_t probe = 0; probe < 16; ++probe, h = (h + 1) & (kSlots - 1)) {
        Slot& s = g_slots[h];
        const void* k = s.key.load(std::memory_order_acquire);
        if (k == nullptr) {
            const void* expected = nullptr;
            if (!s.key.compare_exchange_strong(expected, key) && expected != key) continue;
            k = key;
        }
        if (k != key) continue;
        const uint32_t v = s.value.load(std::memory_order_acquire);
        if ((v >> 8) == (gen & 0xFFFFFF)) return static_cast<int>(v & 0xFF) - 1;
        const int w = resolve(desc ? profiling::zoneName(desc) : static_cast<const char*>(key));
        s.value.store(((gen & 0xFFFFFF) << 8) | static_cast<uint32_t>(w + 1), std::memory_order_release);
        return w;
    }
    return resolve(desc ? profiling::zoneName(desc) : static_cast<const char*>(key));  // the table is crowded
}

struct ThreadWatch {
    uint32_t epoch = 0;
    int top = 0;
    int8_t stack[256];
    uint16_t depth[kMaxWatches];
    int64_t start[kMaxWatches];
};
thread_local ThreadWatch t_watch;

// The receiver of zones while something is watched. Unwatched zones: a hash lookup of the
// description's pointer (cached) and a push on a small per-thread stack, no clock read.
class WatchSink final : public profiling::Sink {
public:
    void begin(const profiling::ZoneDesc* zone) override { push(lookup(zone, zone)); }
    void begin(const char* name) override { push(lookup(name, nullptr)); }
    void end() override {
        ThreadWatch& t = state();
        if (t.top == 0) return;  // a zone opened before the receiver was added
        const int w = t.stack[--t.top];
        if (w >= 0 && --t.depth[w] == 0) g_watches[w].ns.fetch_add(nowNs() - t.start[w], std::memory_order_relaxed);
    }
    void counter(const char*, double) override {}
    void frame(const char*) override {}

private:
    static ThreadWatch& state() {
        ThreadWatch& t = t_watch;
        if (const uint32_t e = g_epoch.load(std::memory_order_relaxed); t.epoch != e) {
            t.epoch = e;
            t.top = 0;
            std::memset(t.depth, 0, sizeof t.depth);
        }
        return t;
    }
    static void push(int w) {
        ThreadWatch& t = state();
        if (t.top >= static_cast<int>(std::size(t.stack))) return;
        t.stack[t.top++] = static_cast<int8_t>(w);
        if (w >= 0 && t.depth[w]++ == 0) t.start[w] = nowNs();
    }
};
WatchSink& watchSink() {
    static auto* s = new WatchSink();  // never destroyed: zones may end during shutdown
    return *s;
}

// ---- spikes

constexpr uint32_t kSpikes = 32;
Spike g_spikes[kSpikes];
std::atomic<uint64_t> g_spikeCount{0};
std::atomic<float> g_spikeThreshold{0.0f};

// ---- frame state (main thread)

struct FrameState {
    int64_t lastStart = 0;
    double average = 0;  // recent frame times (spike detection)
    uint32_t warm = 0;
    std::vector<std::pair<Sampler, void*>> samplers;
    int processCounter = 0;
};
FrameState& frameState() {
    static auto* s = new FrameState();
    return *s;
}
std::mutex& samplerMutex() {
    static auto* m = new std::mutex();
    return *m;
}

struct Benchmark {
    std::atomic<bool> running{false}, finished{false};
    double seconds = 0;
    int64_t startNs = 0;
    std::filesystem::path file;
    std::vector<float> values;      // every frame: count() values (columns of metrics registered later are NaN before)
    std::vector<uint32_t> rowStart;
    std::vector<uint32_t> rowCount;
    uint64_t firstFrame = 0;        // the frame of the first row
};
Benchmark& benchmark() {
    static auto* b = new Benchmark();
    return *b;
}

void sampleProcessMemory() {
    FrameState& fs = frameState();
    if (fs.processCounter-- > 0) return;
    fs.processCounter = 15;  // every 16 frames: reading it is a system call
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) set(Stat::ProcessMemory, static_cast<double>(pmc.WorkingSetSize));
#else
    if (FILE* f = std::fopen("/proc/self/statm", "r")) {
        unsigned long size = 0, resident = 0;
        if (std::fscanf(f, "%lu %lu", &size, &resident) == 2)
            set(Stat::ProcessMemory, static_cast<double>(resident) * static_cast<double>(sysconf(_SC_PAGESIZE)));
        std::fclose(f);
    }
#endif
}

uint32_t available(const Metric& m) {
    const uint64_t frames = g_frames.load(std::memory_order_acquire);
    const uint64_t have = frames > m.firstFrame ? frames - m.firstFrame : 0;
    return static_cast<uint32_t>(std::min<uint64_t>(have, kHistory));
}

// copies the newest n values of m (oldest first)
void copyNewest(const Metric& m, uint32_t n, float* out) {
    const uint64_t frames = g_frames.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < n; ++i) out[i] = m.ring[(frames - n + i) % kHistory];
}

float quantile(float* v, uint32_t n, double q) {
    const double pos = q * static_cast<double>(n - 1);
    const uint32_t lo = static_cast<uint32_t>(pos);
    std::nth_element(v, v + lo, v + n);
    const float a = v[lo];
    if (lo + 1 >= n) return a;
    const float b = *std::min_element(v + lo + 1, v + n);
    return a + static_cast<float>((pos - lo) * (b - a));
}

// FPS is a rate: its average is the frames over their time, not the average of every frame's own rate. That one says 325
// for frames of 1.6 and 30 ms in turns, when a second has 63 of them. The frames without a rate (the first one) are left out.
struct Mean {
    explicit Mean(bool rate) : rate_(rate) {}
    void add(double v) {
        if (rate_ && v <= 0) return;
        sum_ += rate_ ? 1.0 / v : v;
        ++n_;
    }
    float value() const { return n_ == 0 ? 0.0f : static_cast<float>(rate_ ? n_ / sum_ : sum_ / n_); }

private:
    bool rate_;
    double sum_ = 0;
    uint32_t n_ = 0;
};
bool isFrameRate(MetricId metric) { return metric == perf::id(Stat::Fps); }

void csvName(std::string& out, const MetricInfo& info) {
    out += '"';
    for (const char* c = info.name; *c; ++c) {
        if (*c == '"') out += '"';
        out += *c;
    }
    if (const char* u = unitName(info.unit); *u) {
        out += " (";
        out += u;
        out += ')';
    }
    out += '"';
}

void appendValue(std::string& out, float v) {
    if (std::isnan(v)) return;
    char buf[32];
    const int n = std::snprintf(buf, sizeof buf, "%.6g", static_cast<double>(v));
    out.append(buf, static_cast<size_t>(std::max(n, 0)));
}

bool writeText(const std::filesystem::path& file, const std::string& text, std::string* error) {
    std::error_code ec;
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary);
    if (!out) {
        if (error) *error = "cannot write " + file.string();
        return false;
    }
    out << text;
    return static_cast<bool>(out);
}

bool finishBenchmark() {
    Benchmark& b = benchmark();
    const uint32_t n = count();
    std::string text = "frame";
    for (uint32_t i = 0; i < n; ++i) {
        text += ',';
        csvName(text, info(static_cast<MetricId>(i)));
    }
    text += '\n';
    std::vector<std::vector<float>> columns(n);
    for (size_t r = 0; r < b.rowStart.size(); ++r) {
        text += std::to_string(r);
        for (uint32_t i = 0; i < n; ++i) {
            text += ',';
            const float v = i < b.rowCount[r] ? b.values[b.rowStart[r] + i] : NAN;
            appendValue(text, v);
            if (!std::isnan(v)) columns[i].push_back(v);
        }
        text += '\n';
    }
    std::string error;
    bool ok = writeText(b.file, text, &error);
    // the statistics of every metric over the whole run
    std::string sum = "metric,unit,group,average,min,max,median,p95,p99,low1,high1,samples\n";
    for (uint32_t i = 0; i < n; ++i) {
        std::vector<float>& c = columns[i];
        if (c.empty()) continue;
        const MetricInfo& mi = info(static_cast<MetricId>(i));
        const bool rate = isFrameRate(static_cast<MetricId>(i));
        Mean total(rate), low(rate), high(rate);
        for (float v : c) total.add(v);
        std::sort(c.begin(), c.end());
        auto q = [&](double p) {
            const double pos = p * static_cast<double>(c.size() - 1);
            const size_t lo = static_cast<size_t>(pos);
            return lo + 1 < c.size() ? c[lo] + static_cast<float>((pos - lo) * (c[lo + 1] - c[lo])) : c[lo];
        };
        const size_t k = std::max<size_t>(1, static_cast<size_t>(std::ceil(c.size() * 0.01)));
        for (size_t j = 0; j < k; ++j) {
            low.add(c[j]);
            high.add(c[c.size() - 1 - j]);
        }
        csvName(sum, MetricInfo{mi.name, "", Unit::Count, mi.kind, false});
        sum += ',';
        sum += unitName(mi.unit);
        sum += ',';
        sum += mi.group;
        for (float v : {total.value(), c.front(), c.back(), q(0.5), q(0.95), q(0.99),
                        low.value(), high.value()}) {
            sum += ',';
            appendValue(sum, v);
        }
        sum += ',' + std::to_string(c.size()) + '\n';
    }
    std::filesystem::path summaryFile = b.file;
    summaryFile.replace_extension(".summary.csv");
    ok = writeText(summaryFile, sum, &error) && ok;
    if (ok) logInfo("Benchmark: {} frames written to {} ({})", b.rowStart.size(), b.file.string(), summary(static_cast<uint32_t>(std::min<size_t>(b.rowStart.size(), kHistory))));
    else logError("Benchmark: {}", error);
    b.values = {};
    b.rowStart = {};
    b.rowCount = {};
    return ok;
}

}  // namespace

const char* unitName(Unit unit) {
    switch (unit) {
        case Unit::Milliseconds: return "ms";
        case Unit::Bytes: return "B";
        case Unit::Percent: return "%";
        case Unit::PerSecond: return "/s";
        case Unit::BytesPerSecond: return "B/s";
        case Unit::Count: break;
    }
    return "";
}

MetricId metric(std::string_view name, Unit unit, Kind kind, std::string_view group) {
    if (name.empty()) return kNoMetric;
    std::lock_guard lock(registerMutex());
    return registerLocked(name, unit, kind, group, false);
}

MetricId find(std::string_view name) {
    const uint32_t n = g_count.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < n; ++i)
        if (Metric* m = g_metrics[i].load(std::memory_order_acquire); m && name == m->info.name) return static_cast<MetricId>(i);
    return kNoMetric;
}

uint32_t count() { return g_count.load(std::memory_order_acquire); }

const MetricInfo& info(MetricId id) {
    const Metric* m = get(id);
    return m ? m->info : kEmpty;
}

void set(MetricId id, double value) {
    if (Metric* m = get(id)) m->current.store(value, std::memory_order_relaxed);
}

void setPast(MetricId id, uint64_t frame, double value) {
    Metric* m = get(id);
    if (!m) return;
    m->current.store(value, std::memory_order_relaxed);
    const uint64_t frames = g_frames.load(std::memory_order_relaxed);
    if (frame < m->firstFrame || frame >= frames || frames - frame > kHistory) return;  // (the frame now running: `current` is its value)
    const float v = static_cast<float>(value);
    m->ring[frame % kHistory] = v;
    if (frame + 1 == frames) m->last = v;
    Benchmark& b = benchmark();
    if (!b.running.load(std::memory_order_relaxed) || b.rowStart.empty() || frame < b.firstFrame) return;
    const size_t row = static_cast<size_t>(frame - b.firstFrame);
    if (row < b.rowStart.size() && id < b.rowCount[row]) b.values[b.rowStart[row] + id] = v;
}

void add(MetricId id, double value) {
    if (Metric* m = get(id)) m->current.fetch_add(value, std::memory_order_relaxed);
}

Measure::Measure(MetricId id) : id_(id), sink_(profiling::sink()), start_(nowNs()) {
    if (sink_) sink_->begin(info(id).name);
}

Measure::~Measure() {
    add(id_, static_cast<double>(nowNs() - start_) * 1e-6);
    if (sink_) sink_->end();
}

void frame() {
    (void)g_builtIns;
    FrameState& fs = frameState();
    const int64_t now = nowNs();
    float frameMs = 0;
    if (fs.lastStart != 0) {
        frameMs = static_cast<float>(static_cast<double>(now - fs.lastStart) * 1e-6);
        set(Stat::FrameTime, frameMs);
        set(Stat::Fps, frameMs > 0 ? 1000.0 / frameMs : 0.0);
        const double waits = current(id(Stat::WaitGpu)) + current(id(Stat::WaitSwapchain)) + current(id(Stat::WaitPresent)) +
                             current(id(Stat::WaitFrameLimit));
        set(Stat::CpuMain, std::max(0.0, frameMs - waits));
    }
    fs.lastStart = now;
    sampleProcessMemory();
    {
        std::lock_guard lock(samplerMutex());
        for (auto& [sampler, user] : fs.samplers) sampler(user);
    }
    // watched zones -> their metrics
    const uint32_t watches = g_watchCount.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < watches; ++i) {
        const int64_t ns = g_watches[i].ns.exchange(0, std::memory_order_relaxed);
        if (g_watches[i].metric != kNoMetric) set(g_watches[i].metric, static_cast<double>(ns) * 1e-6);
    }
    const uint64_t f = g_frames.load(std::memory_order_relaxed);
    const uint32_t slot = static_cast<uint32_t>(f % kHistory);
    const uint32_t n = g_count.load(std::memory_order_acquire);
    profiling::Sink* recording = profiling::sink();
    // the longest Time metrics of the frame (for a spike)
    SpikeZone top[8];
    uint32_t topCount = 0;
    Benchmark& bench = benchmark();
    bool benchRunning = bench.running.load(std::memory_order_relaxed);
    if (benchRunning && bench.startNs == 0) {  // started before the main loop: counts from its first frame
        bench.startNs = now;
        benchRunning = false;
    }
    if (benchRunning) {
        if (bench.rowStart.empty()) bench.firstFrame = f;
        bench.rowStart.push_back(static_cast<uint32_t>(bench.values.size()));
        bench.rowCount.push_back(n);
    }
    for (uint32_t i = 0; i < n; ++i) {
        Metric* m = g_metrics[i].load(std::memory_order_relaxed);
        if (!m) continue;
        const double v = m->info.kind == Kind::Value || m->info.watch ? m->current.load(std::memory_order_relaxed)
                                                                      : m->current.exchange(0.0, std::memory_order_relaxed);
        const float fv = static_cast<float>(v);
        m->ring[slot] = fv;
        m->last = fv;
        if (fv != 0.0f) m->seen = true;
        if (recording && m->seen && !m->info.watch) recording->counter(m->info.name, v);
        if (benchRunning) bench.values.push_back(f >= m->firstFrame ? fv : NAN);
        if (m->info.kind == Kind::Time && fv > 0.0f) {
            // keep the 8 longest, sorted
            uint32_t at = topCount;
            while (at > 0 && top[at - 1].ms < fv) --at;
            if (at < 8) {
                for (uint32_t j = std::min<uint32_t>(topCount, 7); j > at; --j) top[j] = top[j - 1];
                top[at] = {static_cast<MetricId>(i), fv};
                topCount = std::min<uint32_t>(topCount + 1, 8);
            }
        }
    }
    // spikes: a frame much longer than the recent average
    if (frameMs > 0) {
        if (fs.warm < 30) {  // the first frames (loading) teach the average
            fs.average = fs.warm == 0 ? frameMs : fs.average * 0.9 + frameMs * 0.1;
            ++fs.warm;
        } else {
            const float fixed = g_spikeThreshold.load(std::memory_order_relaxed);
            const float threshold = fixed > 0 ? fixed : static_cast<float>(std::max(fs.average * 2.0, fs.average + 8.0));
            if (frameMs > threshold) {
                const uint64_t s = g_spikeCount.load(std::memory_order_relaxed);
                Spike& sp = g_spikes[s % kSpikes];
                sp.frame = f;
                sp.frameMs = frameMs;
                sp.thresholdMs = threshold;
                sp.zoneCount = topCount;
                std::copy(top, top + topCount, sp.zones);
                g_spikeCount.store(s + 1, std::memory_order_release);
            } else {
                fs.average = fs.average * 0.95 + frameMs * 0.05;
            }
        }
    }
    g_frames.store(f + 1, std::memory_order_release);
    if (benchRunning && static_cast<double>(now - bench.startNs) * 1e-9 >= bench.seconds) {
        bench.running.store(false);
        finishBenchmark();
        bench.finished.store(true);
    }
}

uint64_t frames() { return g_frames.load(std::memory_order_acquire); }

float value(MetricId id) {
    const Metric* m = get(id);
    return m ? m->last : 0.0f;
}

float valueAt(MetricId id, uint64_t frame) {
    const Metric* m = get(id);
    const uint64_t frames = g_frames.load(std::memory_order_acquire);
    return m && frame >= m->firstFrame && frame < frames && frames - frame <= kHistory ? m->ring[frame % kHistory] : 0.0f;
}

double current(MetricId id) {
    const Metric* m = get(id);
    return m ? m->current.load(std::memory_order_relaxed) : 0.0;
}

bool stats(MetricId id, uint32_t frames, Stats& out) {
    out = {};
    const Metric* m = get(id);
    if (!m) return false;
    uint32_t n = available(*m);
    if (frames != 0) n = std::min(n, frames);
    if (n == 0) return false;
    thread_local float scratch[kHistory];
    copyNewest(*m, n, scratch);
    const bool rate = isFrameRate(id);
    Mean all(rate), low(rate), high(rate);
    float lo = scratch[0], hi = scratch[0];
    for (uint32_t i = 0; i < n; ++i) {
        all.add(scratch[i]);
        lo = std::min(lo, scratch[i]);
        hi = std::max(hi, scratch[i]);
    }
    out.samples = n;
    out.average = all.value();
    out.min = lo;
    out.max = hi;
    out.median = quantile(scratch, n, 0.5);
    out.p95 = quantile(scratch, n, 0.95);
    out.p99 = quantile(scratch, n, 0.99);
    const uint32_t k = std::max<uint32_t>(1, static_cast<uint32_t>(std::ceil(n * 0.01)));
    std::nth_element(scratch, scratch + (k - 1), scratch + n);
    for (uint32_t i = 0; i < k; ++i) low.add(scratch[i]);
    std::nth_element(scratch, scratch + (n - k), scratch + n);
    for (uint32_t i = n - k; i < n; ++i) high.add(scratch[i]);
    out.low1 = low.value();
    out.high1 = high.value();
    return true;
}

uint32_t framesIn(double seconds) {
    const Metric* m = get(id(Stat::FrameTime));
    const uint64_t frames = g_frames.load(std::memory_order_acquire);
    const uint32_t have = static_cast<uint32_t>(std::min<uint64_t>(frames, kHistory));
    double ms = 0;
    uint32_t n = 0;
    while (n < have && ms < seconds * 1000.0) {
        ms += m->ring[(frames - 1 - n) % kHistory];
        ++n;
    }
    return std::max<uint32_t>(n, have > 0 ? 1 : 0);
}

uint32_t history(MetricId id, std::span<float> out) {
    const Metric* m = get(id);
    if (!m) return 0;
    const uint32_t n = std::min<uint32_t>(available(*m), static_cast<uint32_t>(out.size()));
    copyNewest(*m, n, out.data());
    return n;
}

MetricId watch(std::string_view zone) {
    if (zone.empty()) return kNoMetric;
    std::lock_guard lock(registerMutex());
    const uint32_t n = g_watchCount.load(std::memory_order_relaxed);
    int slot = -1;
    for (uint32_t i = 0; i < n; ++i)
        if (g_watches[i].name == zone) slot = static_cast<int>(i);
    bool anyActive = false;
    for (uint32_t i = 0; i < n; ++i) anyActive |= g_watches[i].active.load(std::memory_order_relaxed);
    if (slot < 0) {
        if (n >= kMaxWatches) {
            logWarn("Performance: more than {} watched zones, \"{}\" is not watched", kMaxWatches, zone);
            return kNoMetric;
        }
        // the zone's metric: its name, unless a metric of another kind already has it
        MetricId metricId = kNoMetric;
        for (uint32_t i = 0, c = g_count.load(); i < c; ++i)
            if (Metric* m = g_metrics[i].load(); m && zone == m->info.name) metricId = static_cast<MetricId>(i);
        if (metricId != kNoMetric && !info(metricId).watch)
            metricId = registerLocked(std::string(zone) + " (zone)", Unit::Milliseconds, Kind::Time, "Zones", true);
        else if (metricId == kNoMetric)
            metricId = registerLocked(zone, Unit::Milliseconds, Kind::Time, "Zones", true);
        g_watches[n].name = std::string(zone);
        g_watches[n].metric = metricId;
        slot = static_cast<int>(n);
        g_watchCount.store(n + 1, std::memory_order_release);
    }
    g_watches[slot].active.store(true, std::memory_order_release);
    g_generation.fetch_add(1, std::memory_order_acq_rel);
    if (!anyActive && !profiling::hasReceiver(&watchSink())) {
        g_epoch.fetch_add(1, std::memory_order_acq_rel);
        profiling::addReceiver(&watchSink());
    }
    return g_watches[slot].metric;
}

void unwatch(std::string_view zone) {
    std::lock_guard lock(registerMutex());
    const uint32_t n = g_watchCount.load(std::memory_order_relaxed);
    bool anyActive = false;
    for (uint32_t i = 0; i < n; ++i) {
        if (g_watches[i].name == zone) {
            g_watches[i].active.store(false, std::memory_order_release);
            if (g_watches[i].metric != kNoMetric) set(g_watches[i].metric, 0.0);
        }
        anyActive |= g_watches[i].active.load(std::memory_order_relaxed);
    }
    g_generation.fetch_add(1, std::memory_order_acq_rel);
    if (!anyActive) profiling::removeReceiver(&watchSink());
}

void setSpikeThreshold(float ms) { g_spikeThreshold.store(std::max(ms, 0.0f), std::memory_order_relaxed); }
float spikeThreshold() { return g_spikeThreshold.load(std::memory_order_relaxed); }
uint64_t spikeCount() { return g_spikeCount.load(std::memory_order_acquire); }

uint32_t spikes(std::span<Spike> out) {
    const uint64_t total = g_spikeCount.load(std::memory_order_acquire);
    const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>({total, kSpikes, out.size()}));
    for (uint32_t i = 0; i < n; ++i) out[i] = g_spikes[(total - n + i) % kSpikes];
    return n;
}

size_t summary(char* buffer, size_t capacity, uint32_t frames) {
    size_t len = 0;
    auto put = [&](const char* fmt, auto... args) {
        if (capacity == 0) return;
        const int w = std::snprintf(buffer + std::min(len, capacity - 1), capacity - std::min(len, capacity - 1), fmt, args...);
        if (w > 0) len += static_cast<size_t>(w);
    };
    if (capacity) buffer[0] = 0;
    Stats ft, fps;
    if (!stats(Stat::FrameTime, frames, ft) || !stats(Stat::Fps, frames, fps)) {
        put("no frames yet");
        return len;
    }
    put("FPS %.0f (1%% low %.0f) | frame %.2f ms (p95 %.2f, p99 %.2f)", static_cast<double>(fps.average), static_cast<double>(fps.low1),
        static_cast<double>(ft.average), static_cast<double>(ft.p95), static_cast<double>(ft.p99));
    auto avg = [&](Stat s) {
        Stats st;
        return stats(s, frames, st) ? static_cast<double>(st.average) : 0.0;
    };
    put(" | CPU %.2f ms", avg(Stat::CpuMain));
    if (const double gpu = avg(Stat::GpuFrame); gpu > 0) put(" | GPU %.2f ms", gpu);
    if (const double whole = avg(Stat::GpuTotal); whole > 0) put(" (whole frame %.2f, idle %.2f)", whole, avg(Stat::GpuIdle));
    const double wg = avg(Stat::WaitGpu), ws = avg(Stat::WaitSwapchain), wp = avg(Stat::WaitPresent);
    if (wg + ws + wp > 0.005) put(" | wait GPU %.2f, swapchain %.2f, present %.2f ms", wg, ws, wp);
    if (const double wl = avg(Stat::WaitFrameLimit); wl > 0.005) put(" | frame limit %.2f ms", wl);
    if (const double draws = avg(Stat::DrawCalls); draws > 0) put(" | %.0f draws, %.2fM triangles", draws, avg(Stat::Triangles) * 1e-6);
    if (const double ping = avg(Stat::Ping); ping > 0) put(" | ping %.0f ms, jitter %.1f ms, loss %.1f%%", ping, avg(Stat::Jitter), avg(Stat::PacketLoss));
    if (const double tick = avg(Stat::ServerTickTime); tick > 0) put(" | server tick %.2f ms at %.0f/s", tick, avg(Stat::ServerTickRate));
    if (const double heap = value(Stat::ManagedHeap); heap > 0) put(" | C# heap %.0f MB", heap / (1024.0 * 1024.0));
    if (const double mem = value(Stat::ProcessMemory); mem > 0) put(" | process %.0f MB", mem / (1024.0 * 1024.0));
    if (const double gpuMem = value(Stat::GpuMemory); gpuMem > 0) put(" | GPU memory %.0f MB", gpuMem / (1024.0 * 1024.0));
    return len;
}

std::string summary(uint32_t frames) {
    char buf[512];
    const size_t n = summary(buf, sizeof buf, frames);
    return std::string(buf, std::min(n, sizeof buf - 1));
}

bool writeCsv(const std::filesystem::path& file, uint32_t frames, std::string* error) {
    const uint64_t total = g_frames.load(std::memory_order_acquire);
    uint32_t rows = static_cast<uint32_t>(std::min<uint64_t>(total, kHistory));
    if (frames != 0) rows = std::min(rows, frames);
    const uint32_t n = count();
    std::string text = "frame";
    for (uint32_t i = 0; i < n; ++i) {
        text += ',';
        csvName(text, info(static_cast<MetricId>(i)));
    }
    text += '\n';
    for (uint32_t r = 0; r < rows; ++r) {
        const uint64_t f = total - rows + r;
        text += std::to_string(f);
        for (uint32_t i = 0; i < n; ++i) {
            text += ',';
            const Metric* m = get(static_cast<MetricId>(i));
            if (m && f >= m->firstFrame) appendValue(text, m->ring[f % kHistory]);
        }
        text += '\n';
    }
    return writeText(file, text, error);
}

void startBenchmark(double seconds, const std::filesystem::path& file) {
    Benchmark& b = benchmark();
    b.seconds = std::max(seconds, 0.001);
    b.file = file;
    b.values.clear();
    b.rowStart.clear();
    b.rowCount.clear();
    b.values.reserve(static_cast<size_t>(seconds * 240.0) * count());
    b.startNs = 0;  // the next frame starts it
    b.finished.store(false);
    b.running.store(true);
    logInfo("Benchmark: {} s, results to {}", seconds, file.string());
}

bool benchmarkRunning() { return benchmark().running.load(); }
bool benchmarkFinished() { return benchmark().finished.load(); }

int benchmarkArgument(int argc, char** argv, int i) {
    if (i >= argc || std::strcmp(argv[i], "--benchmark") != 0) return 0;
    if (i + 2 >= argc) {
        logError("--benchmark needs <seconds> <file.csv>");
        return 1;
    }
    const double seconds = std::atof(argv[i + 1]);
    if (seconds <= 0) {
        logError("--benchmark: \"{}\" is not a number of seconds", argv[i + 1]);
        return 3;
    }
    startBenchmark(seconds, argv[i + 2]);
    return 3;
}

void addSampler(Sampler sampler, void* user) {
    std::lock_guard lock(samplerMutex());
    frameState().samplers.emplace_back(sampler, user);
}

void removeSampler(Sampler sampler, void* user) {
    std::lock_guard lock(samplerMutex());
    auto& list = frameState().samplers;
    list.erase(std::remove(list.begin(), list.end(), std::make_pair(sampler, user)), list.end());
}

}  // namespace me::perf
