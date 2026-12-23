#include "me/core/JobSystem.h"
#include "me/core/Profiler.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace me {

namespace {

constexpr unsigned kMaxWorkers = 1024;  // slots, not threads: more than any machine has cores
constexpr unsigned kNotAWorker = ~0u;

thread_local unsigned t_worker = kNotAWorker;  // index of this thread in the pool
thread_local int t_parallelDepth = 0;

// A build without threads (the web build, kThreads) cannot start workers: a job runs when it is handed in, on the
// calling thread, and a parallelFor is one chunk.
constexpr bool kJobThreads = kThreads;

}  // namespace

struct JobSystem::Handle::State {
    std::atomic<bool> done{false};
    std::mutex mutex;
    std::condition_variable finished;
};

bool JobSystem::Handle::done() const { return !state_ || state_->done.load(std::memory_order_acquire); }

struct JobSystem::Impl {
    struct Task {
        Job job;
        std::shared_ptr<Handle::State> state;  // null: nobody waits for it
        bool background = false;
        // a part of a parallelFor: only for workers of the pool (their `worker` values differ; two threads from
        // outside would share one)
        bool workersOnly = false;
    };
    // A worker's own queue: it pushes and pops at the back, others steal from the front.
    struct Worker {
        std::mutex mutex;
        std::deque<Task> queue;
        std::thread thread;
    };

    std::array<std::unique_ptr<Worker>, kMaxWorkers> slots;
    std::atomic<unsigned> count{0};
    std::mutex grow;  // starting and stopping workers

    // jobs handed in by threads that are not workers
    std::mutex mutex;
    std::deque<Task> queues[3];
    std::deque<Task> helpers;  // parts of parallelFors (workers only)
    std::condition_variable wake;
    std::atomic<int> pending{0};  // jobs in any queue
    std::atomic<bool> quit{false};

    std::atomic<uint64_t> jobs{0}, stolen{0}, parallelFors{0};

    void finish(Task& task) {
        task.job();
        task.job = nullptr;
        jobs.fetch_add(1, std::memory_order_relaxed);
        if (task.state) {
            {
                std::lock_guard lock(task.state->mutex);
                task.state->done.store(true, std::memory_order_release);
            }
            task.state->finished.notify_all();
        }
    }

    // A job for this thread: its own newest, then what was handed in (High, Normal), then the oldest of another
    // worker, then (only for an idle worker) a Background one.
    bool take(Task& out, bool allowBackground) {
        const unsigned self = t_worker;
        const unsigned n = count.load(std::memory_order_acquire);
        const bool isWorker = self < n;
        if (isWorker) {
            Worker& w = *slots[self];
            std::lock_guard lock(w.mutex);
            if (!w.queue.empty()) {
                out = std::move(w.queue.back());
                w.queue.pop_back();
                pending.fetch_sub(1, std::memory_order_relaxed);
                return true;
            }
        }
        {
            std::lock_guard lock(mutex);
            if (isWorker && !helpers.empty()) {  // somebody waits for these
                out = std::move(helpers.front());
                helpers.pop_front();
                pending.fetch_sub(1, std::memory_order_relaxed);
                return true;
            }
            for (int p = 0; p < 2; ++p)
                if (!queues[p].empty()) {
                    out = std::move(queues[p].front());
                    queues[p].pop_front();
                    pending.fetch_sub(1, std::memory_order_relaxed);
                    return true;
                }
        }
        for (unsigned i = 1; i <= n; ++i) {
            const unsigned victim = (self < n ? self + i : i - 1) % n;
            if (victim == self) continue;
            Worker& w = *slots[victim];
            std::lock_guard lock(w.mutex);
            if (w.queue.empty()) continue;
            // a Background job at the front stays for an idle worker when this thread only helps while it waits
            if (!allowBackground && w.queue.front().background) continue;
            if (!isWorker && w.queue.front().workersOnly) continue;
            out = std::move(w.queue.front());
            w.queue.pop_front();
            pending.fetch_sub(1, std::memory_order_relaxed);
            stolen.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        if (allowBackground) {
            std::lock_guard lock(mutex);
            if (!queues[2].empty()) {
                out = std::move(queues[2].front());
                queues[2].pop_front();
                pending.fetch_sub(1, std::memory_order_relaxed);
                return true;
            }
        }
        return false;
    }

    void push(Task task, Priority priority) {
        const unsigned self = t_worker;
        task.background = priority == Priority::Background;
        if (self < count.load(std::memory_order_acquire) && priority != Priority::Background) {
            Worker& w = *slots[self];
            std::lock_guard lock(w.mutex);
            w.queue.push_back(std::move(task));
        } else {
            std::lock_guard lock(mutex);
            if (task.workersOnly) helpers.push_back(std::move(task));
            else queues[static_cast<int>(priority)].push_back(std::move(task));
        }
        pending.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard lock(mutex);  // a worker between its check and its sleep sees the new count
        }
        wake.notify_one();
    }

    void loop(unsigned index) {
        t_worker = index;
        char name[32];
        std::snprintf(name, sizeof name, "Workers %u", index + 1);
        profiling::setThreadName(name);
        for (;;) {
            Task task;
            if (take(task, true)) {
                finish(task);
                continue;
            }
            std::unique_lock lock(mutex);
            if (quit.load()) return;
            wake.wait(lock, [this] { return quit.load() || pending.load(std::memory_order_relaxed) > 0; });
            if (quit.load() && pending.load(std::memory_order_relaxed) <= 0) return;
        }
    }

    void start(unsigned wanted) {
        if (!kJobThreads) return;  // no workers: everything runs where it is handed in
        std::lock_guard lock(grow);
        wanted = std::min(wanted, kMaxWorkers);
        unsigned n = count.load();
        quit.store(false);
        while (n < wanted) {
            if (!slots[n]) slots[n] = std::make_unique<Worker>();
            Worker& w = *slots[n];
            // counted before it runs: a job pushed by it lands in a queue others already look at
            count.store(n + 1, std::memory_order_release);
            w.thread = std::thread([this, n] { loop(n); });
            ++n;
        }
    }

    void ensureStarted() {
        if (count.load(std::memory_order_acquire) > 0) return;
        const unsigned hardware = std::thread::hardware_concurrency();
        start(std::max(1u, hardware > 1 ? hardware - 1 : 1u));
    }
};

JobSystem& JobSystem::instance() {
    // Never destroyed: its threads must not be joined while the process unloads libraries.
    static JobSystem* jobs = new JobSystem();
    return *jobs;
}

JobSystem::JobSystem() : impl_(std::make_unique<Impl>()) {}
JobSystem::~JobSystem() { shutdown(); }

unsigned JobSystem::workers() const { return impl_->count.load(std::memory_order_acquire); }
unsigned JobSystem::workerSlots() const { return std::max(workers(), 1u) + 1; }

unsigned JobSystem::currentWorker() const {
    const unsigned n = workers();
    return t_worker < n ? t_worker : n;
}

bool JobSystem::insideParallelFor() { return t_parallelDepth > 0; }

void JobSystem::ensureWorkers(unsigned count) {
    impl_->ensureStarted();
    if (count > workers()) impl_->start(count);
}

JobSystem::Handle JobSystem::run(Job job, Priority priority) {
    Handle handle;
    handle.state_ = std::make_shared<Handle::State>();
    if (!kJobThreads) {
        Impl::Task task{std::move(job), handle.state_, false};
        impl_->finish(task);
        return handle;
    }
    impl_->ensureStarted();
    impl_->push({std::move(job), handle.state_, false}, priority);
    return handle;
}

void JobSystem::wait(const Handle& handle) {
    if (!handle.state_) return;
    Handle::State& state = *handle.state_;
    while (!state.done.load(std::memory_order_acquire)) {
        Impl::Task task;
        if (impl_->take(task, false)) {
            impl_->finish(task);
            continue;
        }
        std::unique_lock lock(state.mutex);
        state.finished.wait_for(lock, std::chrono::milliseconds(1), [&] { return state.done.load(std::memory_order_acquire); });
    }
}

void JobSystem::parallelFor(size_t count, size_t grain, const RangeJob& fn, unsigned maxThreads) {
    if (count == 0) return;
    grain = std::max<size_t>(grain, 1);
    const size_t chunks = (count + grain - 1) / grain;
    if (chunks <= 1 || maxThreads == 1 || t_parallelDepth > 0 || !kJobThreads) {
        ++t_parallelDepth;
        fn(0, count, currentWorker());
        --t_parallelDepth;
        return;
    }
    impl_->ensureStarted();
    impl_->parallelFors.fetch_add(1, std::memory_order_relaxed);
    struct Shared {
        std::atomic<size_t> next{0};
        std::atomic<size_t> finished{0};
        size_t count = 0, grain = 1, chunks = 0;
        const RangeJob* fn = nullptr;
        std::mutex mutex;
        std::condition_variable done;
    };
    auto shared = std::make_shared<Shared>();
    shared->count = count;
    shared->grain = grain;
    shared->chunks = chunks;
    shared->fn = &fn;
    JobSystem* self = this;
    // Chunks are claimed one by one: a thread that comes late finds none and leaves at once.
    auto work = [shared, self] {
        ++t_parallelDepth;
        const unsigned worker = self->currentWorker();
        for (;;) {
            const size_t chunk = shared->next.fetch_add(1, std::memory_order_relaxed);
            if (chunk >= shared->chunks) break;
            const size_t begin = chunk * shared->grain;
            (*shared->fn)(begin, std::min(shared->count, begin + shared->grain), worker);
            if (shared->finished.fetch_add(1, std::memory_order_acq_rel) + 1 == shared->chunks) {
                std::lock_guard lock(shared->mutex);
                shared->done.notify_all();
            }
        }
        --t_parallelDepth;
    };
    unsigned helpers = workers();
    if (maxThreads > 0) helpers = std::min(helpers, maxThreads - 1);
    helpers = static_cast<unsigned>(std::min<size_t>(helpers, chunks - 1));
    // the caller works too; the other parts go to workers of the pool only, whose `worker` values differ
    for (unsigned i = 0; i < helpers; ++i) impl_->push({work, nullptr, false, true}, Priority::High);
    work();
    // chunks other threads are still inside (`fn` and the caller's captures stay alive until then)
    std::unique_lock lock(shared->mutex);
    shared->done.wait(lock, [&] { return shared->finished.load(std::memory_order_acquire) >= shared->chunks; });
}

JobSystem::Stats JobSystem::stats() const {
    Stats s;
    s.jobs = impl_->jobs.load(std::memory_order_relaxed);
    s.stolen = impl_->stolen.load(std::memory_order_relaxed);
    s.parallelFors = impl_->parallelFors.load(std::memory_order_relaxed);
    return s;
}

void JobSystem::shutdown() {
    std::lock_guard lock(impl_->grow);
    const unsigned n = impl_->count.load();
    if (n == 0) return;
    {
        std::lock_guard queueLock(impl_->mutex);
        impl_->quit.store(true);
    }
    impl_->wake.notify_all();
    for (unsigned i = 0; i < n; ++i)
        if (impl_->slots[i]->thread.joinable()) impl_->slots[i]->thread.join();
    impl_->count.store(0, std::memory_order_release);
    impl_->quit.store(false);
}

}  // namespace me
