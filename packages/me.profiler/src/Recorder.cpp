#include "me/profiler/Recorder.h"

#include "Sampler.h"

#include <algorithm>
#include <ctime>
#include <string>
#include <unordered_map>

#include "me/core/Log.h"
#include "me/core/Performance.h"

namespace me::profiler {

Recorder& Recorder::instance() {
    static Recorder* recorder = new Recorder();  // never destroyed: scopes may end during shutdown
    return *recorder;
}

uint64_t Recorder::now() const {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - origin_).count());
}

Recorder::ThreadBuffer& Recorder::buffer() {
    thread_local ThreadBuffer* local = nullptr;
    if (!local) {
        std::lock_guard lock(mutex_);
        auto buf = std::make_unique<ThreadBuffer>();
        buf->index = static_cast<uint16_t>(threads_.size());
        buf->osId = profiling::currentThreadId();
        local = buf.get();
        threads_.push_back(std::move(buf));
    }
    // A new recording started since this thread last wrote: forget its old state.
    const uint32_t gen = generation_.load(std::memory_order_acquire);
    if (local->generation != gen) {
        std::lock_guard lock(local->mutex);
        local->generation = gen;
        local->open.clear();
        local->done.clear();
        local->counters.clear();
    }
    return *local;
}

void Recorder::start(const char* frameTrack, uint32_t maxFrames) {
    {
        std::lock_guard lock(mutex_);
        frames_.clear();
        frameTrack_ = frameTrack ? profiling::intern(frameTrack) : "";
        maxFrames_ = std::clamp<uint32_t>(maxFrames, 10, 100000);
        origin_ = std::chrono::steady_clock::now();
        frameStart_ = 0;
        framesRecorded_ = 0;
        generation_.fetch_add(1, std::memory_order_acq_rel);
    }
    recording_ = true;
    profiling::setGpuTimeline(true);
    if (samplingWanted_ && Sampler::available()) {
        if (!sampler_) sampler_ = std::make_unique<Sampler>();
        sampler_->start(samplingHz_);
    }
    profiling::addReceiver(this);
}

void Recorder::stop() {
    recording_ = false;
    if (sampler_) sampler_->stop();
    profiling::setGpuTimeline(false);
    profiling::removeReceiver(this);
}

bool Recorder::stop(const std::filesystem::path& file, std::string* error) {
    stop();
    Capture capture = snapshot();
    if (capture.empty()) {
        if (error) *error = "nothing was recorded (no frames)";
        return false;
    }
    return capture.save(file, error);
}

void Recorder::clear() {
    std::lock_guard lock(mutex_);
    frames_.clear();
    framesRecorded_ = 0;
}

size_t Recorder::frameCount() const {
    std::lock_guard lock(mutex_);
    return frames_.size();
}

void Recorder::push(const char* name, const profiling::ZoneDesc* desc) {
    if (!recording_) return;
    ThreadBuffer& b = buffer();
    std::lock_guard lock(b.mutex);
    if (!b.name) b.name = profiling::threadName();
    b.open.push_back({name, desc, now(), 0, static_cast<uint16_t>(b.open.size()), b.index, nullptr, 0.0, 0, -1});
}

void Recorder::begin(const profiling::ZoneDesc* zone) { push(profiling::zoneName(zone), zone); }
void Recorder::begin(const char* name) { push(name, nullptr); }

void Recorder::end() {
    ThreadBuffer& b = buffer();
    std::lock_guard lock(b.mutex);
    if (b.open.empty()) return;  // the scope began before this recording
    RecZone z = b.open.back();
    b.open.pop_back();
    z.end = now();
    z.depth = static_cast<uint16_t>(b.open.size());
    b.done.push_back(z);
}

void Recorder::arg(std::string_view text) {
    if (!recording_) return;
    ThreadBuffer& b = buffer();
    std::lock_guard lock(b.mutex);
    if (b.open.empty()) return;
    b.open.back().argText = profiling::intern(text);
    b.open.back().argKind = 1;
}

void Recorder::arg(double value) {
    if (!recording_) return;
    ThreadBuffer& b = buffer();
    std::lock_guard lock(b.mutex);
    if (b.open.empty()) return;
    b.open.back().argValue = value;
    b.open.back().argKind = 2;
}

void Recorder::alloc(int64_t bytes) {
    if (!recording_) return;
    ThreadBuffer& b = buffer();
    std::lock_guard lock(b.mutex);
    if (b.open.empty()) return;
    RecZone& z = b.open.back();
    z.alloc = (z.alloc < 0 ? 0 : z.alloc) + bytes;
}

void Recorder::counter(const char* name, double value) {
    if (!recording_) return;
    ThreadBuffer& b = buffer();
    std::lock_guard lock(b.mutex);
    b.counters.emplace_back(name, value);
}

void Recorder::gpu(const profiling::GpuZone& zone) {
    if (!recording_) return;
    ThreadBuffer& b = buffer();
    std::lock_guard lock(b.mutex);
    b.gpu.push_back(zone);
}

void Recorder::frame(const char* track) {
    if (!recording_ || !track || std::string_view(track) != frameTrack_) return;
    const uint64_t t = now();
    std::lock_guard lock(mutex_);
    RecFrame f;
    f.start = frameStart_;
    f.end = t;
    for (auto& b : threads_) {
        std::lock_guard bl(b->mutex);
        if (b->generation != generation_.load(std::memory_order_acquire)) continue;
        f.zones.insert(f.zones.end(), b->done.begin(), b->done.end());
        f.counters.insert(f.counters.end(), b->counters.begin(), b->counters.end());
        f.gpu.insert(f.gpu.end(), b->gpu.begin(), b->gpu.end());
        b->done.clear();
        b->counters.clear();
        b->gpu.clear();
    }
    std::sort(f.zones.begin(), f.zones.end(), [](const RecZone& a, const RecZone& b) {
        if (a.thread != b.thread) return a.thread < b.thread;
        if (a.start != b.start) return a.start < b.start;
        return a.depth < b.depth;
    });
    frameStart_ = t;
    if (framesRecorded_++ == 0 && f.zones.empty()) return;  // the partial frame before the first mark
    frames_.push_back(std::move(f));
    while (frames_.size() > maxFrames_) frames_.pop_front();
}

Recorder::Recorder() = default;
Recorder::~Recorder() = default;

bool Recorder::samplingAvailable() { return Sampler::available(); }

void Recorder::setSampling(bool on, uint32_t hz) {
    samplingWanted_ = on && Sampler::available();
    samplingHz_ = hz;
    if (!recording_) return;
    if (samplingWanted_) {
        if (!sampler_) sampler_ = std::make_unique<Sampler>();
        if (!sampler_->running()) sampler_->start(samplingHz_);
    } else if (sampler_) {
        sampler_->stop();
    }
}

Capture Recorder::snapshot(bool withSamples) const {
    Capture c;
    c.source = source_;
    c.frameTrack = frameTrack_;
    c.created = localTimeText(false);
    std::unordered_map<const char*, uint32_t> names;  // interned pointers
    std::unordered_map<std::string, uint32_t> byText;
    auto nameIndex = [&](const char* n) {
        auto it = names.find(n);
        if (it != names.end()) return it->second;
        auto t = byText.find(std::string(n));  // the same text from different literals
        uint32_t index;
        if (t != byText.end()) {
            index = t->second;
        } else {
            index = static_cast<uint32_t>(c.names.size());
            c.names.emplace_back(n);
            byText.emplace(n, index);
        }
        names.emplace(n, index);
        return index;
    };
    std::lock_guard lock(mutex_);
    for (size_t i = 0; i < threads_.size(); ++i)
        c.threads.push_back(threads_[i]->name ? std::string(threads_[i]->name) : i == 0 ? "Main" : "Thread " + std::to_string(i));
    auto source = [&](uint32_t name, const profiling::ZoneDesc* desc) {
        if (!desc) return;
        if (c.sources.size() <= name) c.sources.resize(name + 1);
        if (c.sources[name].known()) return;
        c.sources[name] = {desc->file ? desc->file : "", desc->function ? desc->function : "", desc->line, desc->flags};
    };
    const uint64_t base = frames_.empty() ? 0 : frames_.front().start;
    for (const RecFrame& rf : frames_) {
        Frame f;
        f.start = rf.start - base;
        f.end = rf.end - base;
        f.firstZone = static_cast<uint32_t>(c.zones.size());
        f.zoneCount = static_cast<uint32_t>(rf.zones.size());
        f.firstCounter = static_cast<uint32_t>(c.counters.size());
        f.counterCount = static_cast<uint32_t>(rf.counters.size());
        for (const RecZone& z : rf.zones) {
            Zone zone{nameIndex(z.name), z.thread, z.depth, z.start >= base ? z.start - base : 0, z.end >= base ? z.end - base : 0};
            source(zone.name, z.desc);
            if (z.argKind) {
                zone.arg = static_cast<uint32_t>(c.args.size());
                c.args.push_back(z.argKind == 1 ? ZoneArg{true, z.argText ? z.argText : "", 0} : ZoneArg{false, {}, z.argValue});
            }
            zone.alloc = z.alloc;
            c.zones.push_back(zone);
        }
        for (const auto& [n, v] : rf.counters) c.counters.push_back({nameIndex(n), v});
        c.frames.push_back(f);
        // GPU zones: absolute steady-clock times onto the capture's clock (work before the first frame is dropped)
        const int64_t origin = std::chrono::duration_cast<std::chrono::nanoseconds>(origin_.time_since_epoch()).count() + static_cast<int64_t>(base);
        for (const profiling::GpuZone& g : rf.gpu) {
            if (g.end < origin || g.end < g.start) continue;
            c.gpuZones.push_back({nameIndex(g.name), nameIndex(g.track), g.depth, static_cast<uint64_t>(std::max<int64_t>(g.start - origin, 0)),
                                  static_cast<uint64_t>(g.end - origin), static_cast<uint8_t>(g.kind)});
        }
    }
    // counters that are performance metrics: their module and unit (me/core/Performance.h)
    for (const CounterValue& v : c.counters) {
        if (v.name < c.counterInfo.size() && c.counterInfo[v.name].known()) continue;
        const perf::MetricId id = perf::find(c.names[v.name]);
        if (id == perf::kNoMetric) continue;
        if (c.counterInfo.size() <= v.name) c.counterInfo.resize(v.name + 1);
        c.counterInfo[v.name] = {perf::info(id).group, perf::unitName(perf::info(id).unit)};
    }
    std::sort(c.gpuZones.begin(), c.gpuZones.end(), [](const GpuZone& a, const GpuZone& b) { return a.start != b.start ? a.start < b.start : a.depth < b.depth; });
    if (!c.gpuZones.empty()) c.gpuClock = profiling::gpuClockNote();
    // C++ samples: on the capture's clock, threads by their OS id, functions from the PDBs
    if (withSamples && sampler_ && !frames_.empty()) {
        const int64_t origin = std::chrono::duration_cast<std::chrono::nanoseconds>(origin_.time_since_epoch()).count() + static_cast<int64_t>(base);
        std::unordered_map<uint64_t, uint16_t> threadOf;
        for (const auto& t : threads_) threadOf.emplace(t->osId, t->index);
        std::unordered_map<uint64_t, uint32_t> functionOfPc;
        std::unordered_map<std::string, uint32_t> functionOfName;
        auto functionIndex = [&](uint64_t pc) {
            if (auto it = functionOfPc.find(pc); it != functionOfPc.end()) return it->second;
            Sampler::Symbol sym;
            Sampler::resolve(pc, sym);
            std::string key = sym.name.empty() ? "[" + (sym.module.empty() ? std::string("unknown") : sym.module) + "]" : sym.name;
            const std::string id = key + "|" + sym.module;
            uint32_t f;
            if (auto it = functionOfName.find(id); it != functionOfName.end()) {
                f = it->second;
            } else {
                f = static_cast<uint32_t>(c.functions.size());
                c.functions.push_back({key, sym.module, sym.file, sym.line});
                functionOfName.emplace(id, f);
            }
            functionOfPc.emplace(pc, f);
            return f;
        };
        for (const Sampler::RawSample& r : sampler_->samples(origin)) {
            auto t = threadOf.find(r.thread);
            uint16_t thread;
            if (t != threadOf.end()) {
                thread = t->second;
            } else {  // a named thread that recorded no zone: a lane of its own
                thread = static_cast<uint16_t>(c.threads.size());
                c.threads.push_back("Thread " + std::to_string(r.thread));
                threadOf.emplace(r.thread, thread);
            }
            Sample s{thread, static_cast<uint64_t>(r.time - origin), static_cast<uint32_t>(c.sampleStacks.size()), r.count};
            for (uint8_t k = 0; k < r.count; ++k) c.sampleStacks.push_back(functionIndex(r.pcs[k]));
            c.samples.push_back(s);
        }
        c.sampleIntervalMs = static_cast<double>(sampler_->interval().count()) / 1000.0;
    }
    // The thread that cuts frames is the main thread: name it after the track (unless it has a name).
    if (!c.threads.empty() && !c.frameTrack.empty() && !threads_[0]->name) c.threads[0] = c.frameTrack + " (main)";
    return c;
}

std::string localTimeText(bool forFileName) {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), forFileName ? "%Y%m%d-%H%M%S" : "%Y-%m-%d %H:%M:%S", &tm);
    return buf;
}

}  // namespace me::profiler
