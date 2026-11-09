#include "me/profiler/Recorder.h"

#include <algorithm>
#include <ctime>
#include <string>
#include <unordered_map>

#include "me/core/Log.h"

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
    profiling::setSink(this);
}

void Recorder::stop() {
    recording_ = false;
    if (profiling::sink() == this) profiling::setSink(nullptr);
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

void Recorder::begin(const char* name) {
    if (!recording_) return;
    ThreadBuffer& b = buffer();
    std::lock_guard lock(b.mutex);
    b.open.emplace_back(name, now());
}

void Recorder::end() {
    ThreadBuffer& b = buffer();
    std::lock_guard lock(b.mutex);
    if (b.open.empty()) return;  // the scope began before this recording
    auto [name, start] = b.open.back();
    b.open.pop_back();
    b.done.push_back({name, start, now(), static_cast<uint16_t>(b.open.size()), b.index});
}

void Recorder::counter(const char* name, double value) {
    if (!recording_) return;
    ThreadBuffer& b = buffer();
    std::lock_guard lock(b.mutex);
    b.counters.emplace_back(name, value);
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
        b->done.clear();
        b->counters.clear();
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

Capture Recorder::snapshot() const {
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
    for (size_t i = 0; i < threads_.size(); ++i) c.threads.push_back(i == 0 ? "Main" : "Thread " + std::to_string(i));
    const uint64_t base = frames_.empty() ? 0 : frames_.front().start;
    for (const RecFrame& rf : frames_) {
        Frame f;
        f.start = rf.start - base;
        f.end = rf.end - base;
        f.firstZone = static_cast<uint32_t>(c.zones.size());
        f.zoneCount = static_cast<uint32_t>(rf.zones.size());
        f.firstCounter = static_cast<uint32_t>(c.counters.size());
        f.counterCount = static_cast<uint32_t>(rf.counters.size());
        for (const RecZone& z : rf.zones)
            c.zones.push_back({nameIndex(z.name), z.thread, z.depth, z.start >= base ? z.start - base : 0, z.end >= base ? z.end - base : 0});
        for (const auto& [n, v] : rf.counters) c.counters.push_back({nameIndex(n), v});
        c.frames.push_back(f);
    }
    // The thread that cuts frames is the main thread: name it after the track.
    if (!c.threads.empty() && !c.frameTrack.empty()) c.threads[0] = c.frameTrack + " (main)";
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
