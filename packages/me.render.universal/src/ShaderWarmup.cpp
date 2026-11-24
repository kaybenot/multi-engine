// The shader warm-up's steps (me/render/ShaderWarmup.h, docs/design/pipeline-cache.md).
#include "me/render/ShaderWarmup.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {

namespace {

std::atomic<ShaderWarmup*> g_main{nullptr};

double nowSeconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

}  // namespace

ShaderWarmup* ShaderWarmup::main() { return g_main.load(); }
void ShaderWarmup::setMain(ShaderWarmup* warmup) { g_main.store(warmup); }

uint64_t ShaderWarmup::begin(Request request) {
    if (queue_.empty()) {  // a new run of requests: progress() starts from 0
        runRequests_ = runFinished_ = 0;
        runShown_ = 0;
    }
    ++runRequests_;
    Job job;
    job.id = nextId_++;
    job.request = std::move(request);
    const Request& r = job.request;
    job.total = ((r.scope & kEngine) ? 1 : 0) + ((r.scope & kLoaded) ? 1 : 0) + ((r.scope & kWarmupFrame) ? kWarmupFrames : 0);
    if (r.scope & (kMaterials | kAlwaysWarm)) job.total += r.materials.size() + r.effects.size();
    if (r.scope & kRecorded) job.total += r.recipes.size();
    job.step = Job::Step::Engine;
    queue_.push_back(std::move(job));
    return queue_.back().id;
}

void ShaderWarmup::cancel(uint64_t id) {
    for (Job& j : queue_)
        if (j.id == id) j.cancelled = true;
}

void ShaderWarmup::cancelAll() {
    for (Job& j : queue_) j.cancelled = true;
}

bool ShaderWarmup::wantsWarmupFrame() const { return !queue_.empty() && queue_.front().frameWanted; }

void ShaderWarmup::warmupFrameDone() {
    if (queue_.empty() || !queue_.front().frameWanted) return;
    Job& job = queue_.front();
    job.frameWanted = false;
    ++job.completed;
    // the second frame continues the first (no camera cut): passes that need a previous frame run in it
    if (++job.framesDone >= kWarmupFrames) job.step = Job::Step::Compile;
}

void ShaderWarmup::advance(Job& job) {
    const Request& r = job.request;
    const bool materials = (r.scope & (kMaterials | kAlwaysWarm)) != 0;
    for (;;) {
        job.index = 0;
        switch (job.step) {
            case Job::Step::Engine: job.step = Job::Step::Loaded; break;
            case Job::Step::Loaded: job.step = Job::Step::Materials; break;
            case Job::Step::Materials: job.step = Job::Step::Effects; break;
            case Job::Step::Effects: job.step = Job::Step::Recipes; break;
            case Job::Step::Recipes: job.step = Job::Step::Frame; break;
            case Job::Step::Frame: job.step = Job::Step::Compile; break;
            case Job::Step::Compile:
            case Job::Step::Done: job.step = Job::Step::Done; return;
        }
        // stop at the first step that has work
        if (job.step == Job::Step::Loaded && (r.scope & kLoaded)) return;
        if (job.step == Job::Step::Materials && materials && !r.materials.empty()) return;
        if (job.step == Job::Step::Effects && materials && !r.effects.empty()) return;
        if (job.step == Job::Step::Recipes && (r.scope & kRecorded) && !r.recipes.empty()) return;
        if (job.step == Job::Step::Frame && (r.scope & kWarmupFrame)) return;
        if (job.step == Job::Step::Compile) return;
    }
}

void ShaderWarmup::update(double budgetMs) {
    if (queue_.empty()) return;
    ME_PROFILE_SCOPE("Shader warm-up");
    rhi::Device* device = renderer_.devicePtr();
    const auto start = std::chrono::steady_clock::now();
    auto timeLeft = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() < budgetMs; };
    while (!queue_.empty() && timeLeft()) {
        Job& job = queue_.front();
        if (job.startTime == 0) {
            job.startTime = nowSeconds();
            if (device) {
                const rhi::PipelineStats s = device->pipelineStats();
                job.createdAtStart = s.created;
                job.backgroundAtStart = s.background;
            }
            logInfo("shader warm-up{}{}: started", job.request.label.empty() ? "" : " (", job.request.label.empty() ? "" : job.request.label + ")");
            if (!(job.request.scope & kEngine)) advance(job);
        }
        if (job.cancelled && job.step != Job::Step::Compile && job.step != Job::Step::Done) {
            job.frameWanted = false;
            job.step = Job::Step::Compile;  // what was asked for compiles on; nothing more is asked
        }
        const Request& r = job.request;
        switch (job.step) {
            case Job::Step::Engine:
                renderer_.prewarmEngine();
                ++job.completed;
                advance(job);
                break;
            case Job::Step::Loaded:
                renderer_.prewarmLoadedMaterials();
                ++job.completed;
                advance(job);
                break;
            case Job::Step::Materials:
                if (job.index < r.materials.size()) {
                    renderer_.prewarmMaterial(r.materials[job.index++]);
                    ++job.completed;
                }
                if (job.index >= r.materials.size()) advance(job);
                break;
            case Job::Step::Effects:
                if (job.index < r.effects.size()) {
                    renderer_.prewarmEffect(r.effects[job.index++]);
                    ++job.completed;
                }
                if (job.index >= r.effects.size()) advance(job);
                break;
            case Job::Step::Recipes:
                if (job.index < r.recipes.size()) {
                    renderer_.prewarmRecipe(r.recipes[job.index++]);  // stale ones are skipped quietly
                    ++job.completed;
                }
                if (job.index >= r.recipes.size()) advance(job);
                break;
            case Job::Step::Frame:
                job.frameWanted = true;  // the caller renders it (warmupFrameDone)
                return;
            case Job::Step::Compile:
                if (device && device->pendingPipelines() > 0) return;  // compiling: look again next frame
                job.step = Job::Step::Done;
                [[fallthrough]];
            case Job::Step::Done: {
                Job done = std::move(job);
                queue_.erase(queue_.begin());
                ++runFinished_;
                finish(done);
                break;
            }
        }
    }
}

void ShaderWarmup::finish(Job& job) {
    Finished f;
    f.id = job.id;
    f.label = job.request.label;
    f.seconds = nowSeconds() - job.startTime;
    f.cancelled = job.cancelled;
    if (rhi::Device* device = renderer_.devicePtr()) {
        f.pipelines = device->pipelineStats().created - job.createdAtStart;
        device->savePipelineCache();  // the next start finds them on disk
    }
    finished_.push_back(job.id);
    if (finished_.size() > 64) finished_.erase(finished_.begin());
    logInfo("shader warm-up{}{}: {} after {:.2f} s, {} pipelines", f.label.empty() ? "" : " (", f.label.empty() ? "" : f.label + ")",
            f.cancelled ? "cancelled" : "done", f.seconds, f.pipelines);
    if (onFinished_) onFinished_(f);
}

float ShaderWarmup::jobProgress(const Job& job) const {
    if (job.step == Job::Step::Done) return 1.0f;
    // steps done + pipelines compiled, over steps + pipelines queued so far. A step that queues new
    // pipelines makes the denominator grow, so the value can drop: what is shown is the highest so far
    // (it waits until the work catches up instead of going back).
    double queued = 0, compiled = 0;
    if (const rhi::Device* device = renderer_.devicePtr(); device && job.startTime != 0) {
        queued = static_cast<double>(device->pipelineStats().background - job.backgroundAtStart);
        compiled = std::max(0.0, queued - device->pendingPipelines());
    }
    const double total = static_cast<double>(job.total) + queued;
    float value = 0.0f;
    if (total <= 0) value = job.step == Job::Step::Compile ? 0.99f : 0.0f;
    else value = static_cast<float>(std::clamp((static_cast<double>(job.completed) + compiled) / total, 0.0, 0.999));
    job.shown = std::max(job.shown, value);
    return job.shown;
}

float ShaderWarmup::progress() const {
    if (queue_.empty()) return 1.0f;
    // the requests of this run: the finished ones count whole, the running one by its progress; a
    // request queued meanwhile adds to the denominator, so again the highest value so far is shown
    const double requests = static_cast<double>(std::max(runRequests_, runFinished_ + queue_.size()));
    const double value = (static_cast<double>(runFinished_) + jobProgress(queue_.front())) / requests;
    runShown_ = std::max(runShown_, static_cast<float>(std::min(value, 0.999)));
    return runShown_;
}

float ShaderWarmup::progress(uint64_t id) const {
    for (const Job& j : queue_)
        if (j.id == id) return j.startTime == 0 ? 0.0f : jobProgress(j);
    return 1.0f;
}

bool ShaderWarmup::done(uint64_t id) const {
    for (const Job& j : queue_)
        if (j.id == id) return false;
    return true;
}

std::string ShaderWarmup::status() const {
    if (queue_.empty()) return "";
    const Job& j = queue_.front();
    switch (j.step) {
        case Job::Step::Engine: return "Engine";
        case Job::Step::Loaded: return "Loaded materials";
        case Job::Step::Materials: return std::format("Materials {} / {}", j.index, j.request.materials.size());
        case Job::Step::Effects: return std::format("Effects {} / {}", j.index, j.request.effects.size());
        case Job::Step::Recipes: return std::format("Recorded pipelines {} / {}", j.index, j.request.recipes.size());
        case Job::Step::Frame: return "Warm-up frame";
        case Job::Step::Compile: {
            const rhi::Device* device = renderer_.devicePtr();
            return std::format("Compiling {} pipelines", device ? device->pendingPipelines() : 0);
        }
        case Job::Step::Done: return "Done";
    }
    return "";
}

}  // namespace me::render
