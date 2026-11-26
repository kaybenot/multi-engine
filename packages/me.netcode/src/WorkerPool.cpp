#include "me/replication/WorkerPool.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>

#include "me/core/JobSystem.h"
#include "me/core/Profiler.h"

namespace me {

namespace {
// How many threads this thread's parallelFor may use, the thread itself included (0: it has no pool: inline).
thread_local unsigned t_threads = 0;
}  // namespace

WorkerPool::WorkerPool(unsigned workers) : workers_(workers) {
    if (workers > 0) JobSystem::instance().ensureWorkers(workers);
}

void WorkerPool::run(size_t count, const Job& job) {
    if (count == 0) return;
    const unsigned threads = workers_ + 1;
    const unsigned previous = t_threads;
    struct Shared {
        std::atomic<size_t> next{0};
        std::atomic<size_t> finished{0};
        size_t count = 0;
        const Job* job = nullptr;
        unsigned threads = 1;
        std::mutex mutex;
        std::condition_variable done;
    };
    auto shared = std::make_shared<Shared>();
    shared->count = count;
    shared->job = &job;
    shared->threads = threads;
    // Jobs are claimed one by one; a thread that comes late finds none and leaves at once. A job is not a chunk
    // of a parallelFor: parallelFor called from inside it gets help from the workers that have no job.
    auto work = [shared] {
        const unsigned before = t_threads;
        t_threads = shared->threads;
        for (;;) {
            const size_t i = shared->next.fetch_add(1, std::memory_order_relaxed);
            if (i >= shared->count) break;
            {
                ME_PROFILE_SCOPE_VALUE("Job", i);
                (*shared->job)(i);
            }
            if (shared->finished.fetch_add(1, std::memory_order_acq_rel) + 1 == shared->count) {
                std::lock_guard lock(shared->mutex);
                shared->done.notify_all();
            }
        }
        t_threads = before;
    };
    const size_t helpers = std::min<size_t>(workers_, count - 1);
    for (size_t i = 0; i < helpers; ++i) JobSystem::instance().run(work, JobSystem::Priority::High);
    work();
    {
        std::unique_lock lock(shared->mutex);
        shared->done.wait(lock, [&] { return shared->finished.load(std::memory_order_acquire) >= shared->count; });
    }
    t_threads = previous;
}

void WorkerPool::parallelFor(size_t count, size_t grain, const RangeJob& fn) {
    if (count == 0) return;
    JobSystem& jobs = JobSystem::instance();
    if (t_threads <= 1) {  // no pool on this thread: here, as one range
        fn(0, count, 0u);  // maxWorkers() is 1 here
        return;
    }
    jobs.parallelFor(count, grain, fn, t_threads);
}

unsigned WorkerPool::maxWorkers() { return t_threads > 1 ? JobSystem::instance().workerSlots() : 1; }

WorkerPool::Scope::Scope(WorkerPool* pool) : previous_(t_threads) { t_threads = pool ? pool->workers() + 1 : 0; }

WorkerPool::Scope::~Scope() { t_threads = previous_; }

}  // namespace me
