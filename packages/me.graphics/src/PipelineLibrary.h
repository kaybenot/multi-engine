#pragma once
// rhi::Device's pipeline library (docs/design/pipeline-cache.md): what determines each pipeline
// (content keys of shaders and layouts), statistics, the log of the latest pipelines and the
// jobs that compile background pipelines ("the pipeline threads": Background jobs of the process's
// job system, me/core/JobSystem.h). Only object creation and those jobs touch it; drawing never does.
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/rhi/Rhi.h"

namespace me::rhi {

struct Device::PipelineLibrary {
    // ---- content keys (mutex: shaders may be created on loader threads)
    mutable std::mutex keyMutex;
    std::unordered_map<uint64_t, uint64_t> shaderHash;     // ShaderModule -> hash of its code
    std::unordered_map<uint64_t, uint64_t> setLayoutHash;  // ResourceSetLayout -> hash of its bindings
    std::unordered_map<uint64_t, uint64_t> layoutHash;     // PipelineLayout -> hash of its sets and push constants

    // ---- statistics and the log of the latest pipelines
    mutable std::mutex statsMutex;
    PipelineStats stats;
    uint32_t frameCreated = 0;  // made on the calling thread in the frame being recorded
    double frameMs = 0;
    std::vector<PipelineEvent> recent;  // ring of the latest kRecent
    size_t recentNext = 0;
    std::vector<PipelineEvent> recentGameplay;  // ring of the latest made in Gameplay
    size_t recentGameplayNext = 0;
    uint64_t sinceSave = 0;  // pipelines made since the persistent cache was written
    static constexpr size_t kRecent = 64;
    void addEvent(PipelineEvent e);

    // ---- the pipeline threads
    struct Job {
        uint64_t id = 0;
        std::function<PipelineJobResult()> fn;  // a compile job (counted) ...
        std::function<void()> task;             // ... or a task (writing the cache)
        PipelineEvent event;                    // filled in when it is done
        enum class State : uint8_t { Queued, Running, Done } state = State::Queued;
    };
    std::mutex jobMutex;
    std::condition_variable jobDone;
    std::deque<std::shared_ptr<Job>> queue;
    std::unordered_map<uint64_t, std::shared_ptr<Job>> jobs;  // queued or running compile jobs
    unsigned runners = 0;        // jobs of the pool that are working through the queue (or are about to)
    bool started = false;        // a runner was started at least once
    unsigned wantedThreads = 0;  // 0 = automatic
    uint64_t nextJob = 1;
    bool quit = false;
    // What the job being queued is (set by Device::create*Pipeline before the backend queues it).
    PipelineEvent pendingEvent;

    unsigned runnerLimit() const;  // how many compile side by side
    void startRunner();            // jobMutex held: one more runner, up to the limit
    void drain(Device& device);    // a runner: jobs until the queue is empty
    // Runs a job on this thread (jobMutex held on entry and exit, released while it runs).
    void run(Device& device, const std::shared_ptr<Job>& job, std::unique_lock<std::mutex>& lock, bool waited);
    Device* device = nullptr;
    bool warnings = true;
};

}  // namespace me::rhi
