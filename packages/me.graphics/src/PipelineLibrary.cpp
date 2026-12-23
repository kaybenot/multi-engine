// rhi::Device's pipeline library: content keys, statistics, the latest pipelines and the jobs
// that compile background pipelines (docs/design/pipeline-cache.md).
#include "PipelineLibrary.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <thread>

#include "me/core/Hash.h"
#include "me/core/JobSystem.h"
#include "me/core/Log.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"

namespace me::rhi {

const char* pipelinePhaseName(PipelinePhase phase) {
    switch (phase) {
        case PipelinePhase::Loading: return "loading";
        case PipelinePhase::Gameplay: return "gameplay";
        case PipelinePhase::Editing: return "editing";
    }
    return "?";
}

namespace {

// A browser build without pthreads (the web probe) has no pipeline threads: a queued job runs on the
// thread that queues it. (The WebGPU backend queues none there: the browser compiles shaders itself.)
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
constexpr bool kPipelineThreads = false;
#else
constexpr bool kPipelineThreads = true;
#endif

// FNV-1a over raw bytes (keys only need to be stable between runs and well spread).
uint64_t hashBytes(const void* data, size_t size, uint64_t h = 14695981039346656037ull) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}
uint64_t hashText(const char* text, uint64_t h) { return text ? fnv1a64(text, h) : hashCombine(h, 0); }
template <class T>
uint64_t hashValue(uint64_t h, const T& v) {
    return hashCombine(h, static_cast<uint64_t>(v));
}

double msSince(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

}  // namespace

// ============================================================================== keys

uint64_t shaderCodeHash(const ShaderCode& code) {
    if (!code.wgsl.empty()) return hashBytes(code.wgsl.data(), code.wgsl.size(), 0x5747534cull);
    return hashBytes(code.spirv.data(), code.spirv.size_bytes());
}

uint64_t setLayoutContentHash(std::span<const ResourceBinding> bindings) {
    uint64_t h = 0x5345544cull;
    for (const ResourceBinding& b : bindings) {
        h = hashValue(h, b.binding);
        h = hashValue(h, b.type);
        h = hashValue(h, b.count);
        h = hashValue(h, b.stages);
        h = hashValue(h, b.immutableSampler ? 1 : 0);  // which sampler does not change the compiled code
        h = hashValue(h, b.table ? 1 : 0);
    }
    return h;
}

uint64_t Device::pipelineKey(const GraphicsPipelineDesc& d) const {
    uint64_t h = 0x47524150ull;
    {
        std::lock_guard lock(pipelines_->keyMutex);
        auto shader = [&](ShaderModule m) {
            auto it = pipelines_->shaderHash.find(m.value);
            return it != pipelines_->shaderHash.end() ? it->second : 0;
        };
        h = hashCombine(h, shader(d.vertex));
        h = hashCombine(h, d.fragment ? shader(d.fragment) : 0);
        auto layout = pipelines_->layoutHash.find(d.layout.value);
        h = hashCombine(h, layout != pipelines_->layoutHash.end() ? layout->second : 0);
    }
    h = hashText(d.vertexEntry, h);
    h = hashText(d.fragment ? d.fragmentEntry : nullptr, h);
    // field by field: structs with padding would hash garbage bytes
    for (const VertexBufferLayout& b : d.vertexBuffers) {
        h = hashValue(h, b.binding);
        h = hashValue(h, b.stride);
        h = hashValue(h, b.rate);
    }
    for (const VertexAttribute& a : d.vertexAttributes) {
        h = hashValue(h, a.location);
        h = hashValue(h, a.binding);
        h = hashValue(h, a.format);
        h = hashValue(h, a.offset);
    }
    h = hashValue(h, d.topology);
    h = hashValue(h, d.polygonMode);
    h = hashValue(h, d.cull);
    h = hashValue(h, d.frontFace);
    h = hashValue(h, d.depthClamp && caps_.depthClamp);
    h = hashValue(h, d.depthBias);
    if (d.depthBias) {
        h = hashBytes(&d.depthBiasConstant, sizeof(float), h);
        h = hashBytes(&d.depthBiasSlope, sizeof(float), h);
        h = hashBytes(&d.depthBiasClamp, sizeof(float), h);
    }
    h = hashValue(h, d.depthTest);
    h = hashValue(h, d.depthWrite);
    h = hashValue(h, d.depthCompare);
    h = hashValue(h, std::max(d.samples, 1u));
    for (size_t i = 0; i < d.colorFormats.size(); ++i) {
        h = hashValue(h, d.colorFormats[i]);
        const BlendState b = i < d.blend.size() ? d.blend[i] : BlendState{};
        h = hashValue(h, b.enable);
        if (b.enable) {
            h = hashValue(h, (uint64_t{static_cast<uint32_t>(b.srcColor)} << 32) | static_cast<uint32_t>(b.dstColor));
            h = hashValue(h, (uint64_t{static_cast<uint32_t>(b.srcAlpha)} << 32) | static_cast<uint32_t>(b.dstAlpha));
            h = hashValue(h, (uint64_t{static_cast<uint32_t>(b.colorOp)} << 32) | static_cast<uint32_t>(b.alphaOp));
        }
        h = hashValue(h, b.writeMask);
    }
    h = hashValue(h, d.depthFormat);
    h = hashValue(h, caps_.tier);
    return h;
}

uint64_t Device::pipelineKey(const ComputePipelineDesc& d) const {
    uint64_t h = 0x434f4d50ull;
    {
        std::lock_guard lock(pipelines_->keyMutex);
        auto it = pipelines_->shaderHash.find(d.shader.value);
        h = hashCombine(h, it != pipelines_->shaderHash.end() ? it->second : 0);
        auto layout = pipelines_->layoutHash.find(d.layout.value);
        h = hashCombine(h, layout != pipelines_->layoutHash.end() ? layout->second : 0);
    }
    h = hashText(d.entry, h);
    h = hashValue(h, caps_.tier);
    return h;
}

// ============================================================================== statistics

void Device::PipelineLibrary::addEvent(PipelineEvent e) {
    auto push = [](std::vector<PipelineEvent>& ring, size_t& next, const PipelineEvent& ev) {
        if (ring.size() < kRecent) ring.push_back(ev);
        else ring[next] = ev;
        next = (next + 1) % kRecent;
    };
    if (e.phase == PipelinePhase::Gameplay && (!e.background || e.waited)) push(recentGameplay, recentGameplayNext, e);
    push(recent, recentNext, e);
}

void Device::notePipeline(Pipeline p, uint64_t key, const char* name, bool background, double ms, int8_t cacheHit, const std::source_location& where) {
    if (!p) return;
    PipelineLibrary& lib = *pipelines_;
    const PipelinePhase phase = pipelinePhase();
    std::string at = std::format("{}:{}", where.file_name(), where.line());
    if (const size_t slash = at.find_last_of("/\\", at.rfind(':')); slash != std::string::npos) at = at.substr(slash + 1);
    std::lock_guard lock(lib.statsMutex);
    ++lib.stats.created;
    ++lib.sinceSave;
    if (background) {
        ++lib.stats.background;
        return;  // the job reports its compile time when it is done
    }
    lib.stats.compileMs += ms;
    if (cacheHit == 1) ++lib.stats.cacheHits;
    if (cacheHit == 0) ++lib.stats.cacheMisses;
    ++lib.frameCreated;
    lib.frameMs += ms;
    PipelineEvent e;
    e.name = name ? name : "";
    e.key = key;
    e.ms = ms;
    e.frame = frameNumber();
    e.phase = phase;
    e.cacheHit = cacheHit;
    e.createdAt = at;
    if (phase == PipelinePhase::Gameplay) {
        ++lib.stats.duringGameplay;
        if (lib.warnings)
            logWarn("pipeline '{}' ({:016x}) created during gameplay ({:.1f} ms) at {}: add it to the shader warm-up", e.name, key, ms, at);
    }
    lib.addEvent(std::move(e));
}

void Device::noteLatePipeline(const char* name, double ms, int8_t cacheHit, std::source_location where) {
    notePipeline(Pipeline{1}, 0, name, false, ms, cacheHit, where);  // any non-zero handle: counted
}

void Device::beginPipelineFrame() {
    static const perf::MetricId created = perf::metric("Pipelines created", perf::Unit::Count, perf::Kind::Value, "Rendering");
    static const perf::MetricId createdMs = perf::metric("Pipeline compile time", perf::Unit::Milliseconds, perf::Kind::Value, "Rendering");
    static const perf::MetricId pending = perf::metric("Pipelines compiling", perf::Unit::Count, perf::Kind::Value, "Rendering");
    uint32_t count = 0;
    double ms = 0;
    {
        std::lock_guard lock(pipelines_->statsMutex);
        PipelineLibrary& lib = *pipelines_;
        lib.stats.createdLastFrame = count = lib.frameCreated;
        lib.stats.createdLastFrameMs = ms = lib.frameMs;
        lib.frameCreated = 0;
        lib.frameMs = 0;
    }
    perf::set(created, count);
    perf::set(createdMs, ms);
    perf::set(pending, pendingPipelines());
    ME_PROFILE_COUNTER("Pipelines created", count);
}

PipelineStats Device::pipelineStats() const {
    PipelineStats s;
    {
        std::lock_guard lock(pipelines_->statsMutex);
        s = pipelines_->stats;
    }
    s.pending = pendingPipelines();
    return s;
}

std::vector<PipelineEvent> Device::recentPipelines(bool gameplayOnly) const {
    std::lock_guard lock(pipelines_->statsMutex);
    const std::vector<PipelineEvent>& ring = gameplayOnly ? pipelines_->recentGameplay : pipelines_->recent;
    const size_t next = gameplayOnly ? pipelines_->recentGameplayNext : pipelines_->recentNext;
    std::vector<PipelineEvent> out;
    out.reserve(ring.size());
    if (ring.size() < PipelineLibrary::kRecent) return ring;
    for (size_t i = 0; i < ring.size(); ++i) out.push_back(ring[(next + i) % ring.size()]);
    return out;
}

void Device::setPipelinePhase(PipelinePhase phase) { phase_.store(phase, std::memory_order_relaxed); }

void Device::setPipelineWarnings(bool on) {
    std::lock_guard lock(pipelines_->statsMutex);
    pipelines_->warnings = on;
}

uint64_t Device::pipelinesSinceSave() const {
    std::lock_guard lock(pipelines_->statsMutex);
    return pipelines_->sinceSave;
}

void Device::markPipelineCacheSaved() {
    std::lock_guard lock(pipelines_->statsMutex);
    pipelines_->sinceSave = 0;
}

// ============================================================================== pipeline threads

// Background pipelines are compiled by jobs of the process's job system (Priority::Background: on workers that
// have nothing else to do, never on a thread that waits for a job, so a frame is not held up by a compile it
// did not ask for). Up to runnerLimit() of them work through the queue side by side; each ends when the queue
// is empty.
unsigned Device::PipelineLibrary::runnerLimit() const {
    unsigned n = wantedThreads;
    if (n == 0) {
        const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
        n = std::clamp(hw > 2 ? hw - 2 : 1u, 1u, 8u);
    }
    return n;
}

void Device::PipelineLibrary::startRunner() {
    if (quit || runners >= runnerLimit()) return;
    ++runners;
    started = true;
    JobSystem::instance().run([this] { drain(*device); }, JobSystem::Priority::Background);
}

void Device::PipelineLibrary::run(Device& dev, const std::shared_ptr<Job>& job, std::unique_lock<std::mutex>& lock, bool waited) {
    job->state = Job::State::Running;
    lock.unlock();
    PipelineJobResult result;
    if (job->task) {
        job->task();
    } else {
        ME_PROFILE_SCOPE_TEXT("Pipeline compile", job->event.name);
        const auto start = std::chrono::steady_clock::now();
        result = job->fn();
        if (result.ms <= 0) result.ms = msSince(start);
    }
    lock.lock();
    job->state = Job::State::Done;
    if (job->fn) {
        jobs.erase(job->id);
        PipelineEvent e = job->event;
        e.ms = result.ms;
        e.cacheHit = result.cacheHit;
        const bool anyWait = waited || job->event.waited;
        e.waited = anyWait;
        e.background = true;
        std::lock_guard statsLock(statsMutex);
        this->stats.compileMs += result.ms;
        if (result.cacheHit == 1) ++this->stats.cacheHits;
        if (result.cacheHit == 0) ++this->stats.cacheMisses;
        if (anyWait) {
            e.phase = dev.pipelinePhase();
            if (waited) ++this->stats.waits;  // (a wait for a running job is counted by the waiter)
            if (e.phase == PipelinePhase::Gameplay) {
                if (waited) ++this->stats.duringGameplay;
                if (warnings)
                    logWarn("a frame waited for pipeline '{}' ({:016x}, {:.1f} ms) during gameplay, asked for at {}: add it to the shader warm-up",
                            e.name, e.key, result.ms, e.createdAt);
            }
        }
        addEvent(std::move(e));
    }
    jobDone.notify_all();
}

void Device::PipelineLibrary::drain(Device& dev) {
    std::unique_lock lock(jobMutex);
    while (!queue.empty()) {  // (also while the device shuts down: what was queued is compiled)
        std::shared_ptr<Job> job = std::move(queue.front());
        queue.pop_front();
        run(dev, job, lock, false);
    }
    --runners;
    jobDone.notify_all();
}

uint64_t Device::queuePipelineJob(std::function<PipelineJobResult()> fn) {
    PipelineLibrary& lib = *pipelines_;
    auto job = std::make_shared<PipelineLibrary::Job>();
    job->fn = std::move(fn);
    job->event = lib.pendingEvent;
    std::unique_lock lock(lib.jobMutex);
    job->id = lib.nextJob++;
    lib.jobs[job->id] = job;
    if constexpr (!kPipelineThreads) {
        lib.run(*this, job, lock, false);
        return job->id;
    }
    lib.queue.push_back(job);
    lib.startRunner();
    return job->id;
}

void Device::queuePipelineTask(std::function<void()> task) {
    PipelineLibrary& lib = *pipelines_;
    auto job = std::make_shared<PipelineLibrary::Job>();
    job->task = std::move(task);
    std::unique_lock lock(lib.jobMutex);
    job->id = lib.nextJob++;
    if constexpr (!kPipelineThreads) {
        lib.run(*this, job, lock, false);
        return;
    }
    lib.queue.push_back(job);
    lib.startRunner();
}

void Device::waitPipelineJob(uint64_t id) {
    PipelineLibrary& lib = *pipelines_;
    std::unique_lock lock(lib.jobMutex);
    auto it = lib.jobs.find(id);
    if (it == lib.jobs.end()) return;  // done already
    std::shared_ptr<PipelineLibrary::Job> job = it->second;
    if (job->state == PipelineLibrary::Job::State::Queued) {
        // not started: compile it here (the frame needs it now)
        lib.queue.erase(std::remove(lib.queue.begin(), lib.queue.end(), job), lib.queue.end());
        lib.run(*this, job, lock, true);
        return;
    }
    ME_PROFILE_WAIT("Pipeline compile (waiting)");
    job->event.waited = true;
    {
        std::lock_guard stats(lib.statsMutex);
        ++lib.stats.waits;
        if (pipelinePhase() == PipelinePhase::Gameplay) ++lib.stats.duringGameplay;
    }
    lib.jobDone.wait(lock, [&] { return job->state == PipelineLibrary::Job::State::Done; });
}

uint32_t Device::pendingPipelines() const {
    std::lock_guard lock(pipelines_->jobMutex);
    return static_cast<uint32_t>(pipelines_->jobs.size());
}

bool Device::waitPipelines(double timeoutMs) {
    PipelineLibrary& lib = *pipelines_;
    std::unique_lock lock(lib.jobMutex);
    auto none = [&] { return lib.jobs.empty(); };
    if (timeoutMs < 0) {
        lib.jobDone.wait(lock, none);
        return true;
    }
    return lib.jobDone.wait_for(lock, std::chrono::duration<double, std::milli>(timeoutMs), none);
}

void Device::setPipelineThreads(unsigned count) {
    std::lock_guard lock(pipelines_->jobMutex);
    pipelines_->wantedThreads = std::min(count, 64u);
}

unsigned Device::pipelineThreads() const {
    std::lock_guard lock(pipelines_->jobMutex);
    return pipelines_->started ? pipelines_->runnerLimit() : pipelines_->wantedThreads;
}

void Device::stopPipelineThreads() {
    PipelineLibrary& lib = *pipelines_;
    std::unique_lock lock(lib.jobMutex);
    lib.quit = true;  // no new runners
    // whatever is queued: compiled here (the runners take from the same queue while they are at it)
    while (!lib.queue.empty()) {
        std::shared_ptr<PipelineLibrary::Job> job = std::move(lib.queue.front());
        lib.queue.pop_front();
        lib.run(*this, job, lock, false);
    }
    // the runners use this object: none may be left (one that has not started yet finds the queue empty)
    lib.jobDone.wait(lock, [&] { return lib.runners == 0; });
}

}  // namespace me::rhi
