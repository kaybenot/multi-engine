#include "me/replication/WorkerPool.h"
#include "me/core/Profiler.h"

#include <algorithm>

namespace me {

namespace {
thread_local WorkerPool* t_pool = nullptr;  // whose parallelFor this thread uses
thread_local unsigned t_index = 0;          // this thread's `worker` in that pool
thread_local bool t_inChunk = false;        // nested parallelFor runs inline
}  // namespace

struct WorkerPool::Group {
    const RangeJob* fn = nullptr;
    size_t count = 0, grain = 1, chunks = 0;
    size_t next = 0, done = 0;
};

WorkerPool::WorkerPool(unsigned workers) {
    for (unsigned i = 1; i <= workers; ++i) threads_.emplace_back([this, i] { loop(i); });
}

WorkerPool::~WorkerPool() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    wake_.notify_all();
    for (std::thread& t : threads_) t.join();
}

bool WorkerPool::takeWork(std::unique_lock<std::mutex>& lock, unsigned index) {
    if (job_ && next_ < count_) {
        const size_t i = next_++;
        const Job* job = job_;
        lock.unlock();
        {
            ME_PROFILE_SCOPE_VALUE("Job", i);
            (*job)(i);
        }
        lock.lock();
        if (++finished_ == count_) done_.notify_all();
        return true;
    }
    for (Group* g : groups_) {
        if (g->next >= g->chunks) continue;
        const size_t c = g->next++;
        lock.unlock();
        const size_t begin = c * g->grain, end = std::min(g->count, begin + g->grain);
        t_inChunk = true;
        (*g->fn)(begin, end, index);
        t_inChunk = false;
        lock.lock();
        if (++g->done == g->chunks) done_.notify_all();
        return true;
    }
    return false;
}

void WorkerPool::loop(unsigned index) {
    t_pool = this;
    t_index = index;
    char name[32];
    std::snprintf(name, sizeof name, "Workers %u", index);
    profiling::setThreadName(name);
    std::unique_lock lock(mutex_);
    for (;;) {
        wake_.wait(lock, [&] {
            if (quit_ || (job_ && next_ < count_)) return true;
            for (const Group* g : groups_)
                if (g->next < g->chunks) return true;
            return false;
        });
        if (quit_) return;
        takeWork(lock, index);
    }
}

void WorkerPool::run(size_t count, const Job& job) {
    if (count == 0) return;
    WorkerPool* previousPool = t_pool;
    const unsigned previousIndex = t_index;
    t_pool = this;
    t_index = 0;
    {
        std::unique_lock lock(mutex_);
        job_ = &job;
        count_ = count;
        next_ = finished_ = 0;
        wake_.notify_all();
        // the calling thread works too: jobs first, then chunks of the jobs' parallelFor, until every job is done
        while (finished_ < count_) {
            if (takeWork(lock, 0)) continue;
            done_.wait(lock, [&] {
                if (finished_ >= count_ || next_ < count_) return true;
                for (const Group* g : groups_)
                    if (g->next < g->chunks) return true;
                return false;
            });
        }
        job_ = nullptr;
        count_ = 0;
    }
    t_pool = previousPool;
    t_index = previousIndex;
}

void WorkerPool::parallelFor(size_t count, size_t grain, const RangeJob& fn) {
    if (count == 0) return;
    grain = std::max<size_t>(grain, 1);
    WorkerPool* pool = t_pool;
    if (!pool || t_inChunk || pool->threads_.empty() || count <= grain) {
        const bool nested = t_inChunk;
        t_inChunk = true;
        fn(0, count, t_index);
        t_inChunk = nested;
        return;
    }
    Group g;
    g.fn = &fn;
    g.count = count;
    g.grain = grain;
    g.chunks = (count + grain - 1) / grain;
    const unsigned index = t_index;
    std::unique_lock lock(pool->mutex_);
    pool->groups_.push_back(&g);
    pool->wake_.notify_all();
    pool->done_.notify_all();  // a thread waiting in run() helps too
    // this thread works on its own group only (then waits for the chunks others took)
    while (g.done < g.chunks) {
        if (g.next < g.chunks) {
            const size_t c = g.next++;
            lock.unlock();
            const size_t begin = c * grain, end = std::min(count, begin + grain);
            t_inChunk = true;
            fn(begin, end, index);
            t_inChunk = false;
            lock.lock();
            if (++g.done == g.chunks) pool->done_.notify_all();
            continue;
        }
        pool->done_.wait(lock, [&] { return g.done >= g.chunks; });
    }
    pool->groups_.erase(std::find(pool->groups_.begin(), pool->groups_.end(), &g));
}

unsigned WorkerPool::maxWorkers() { return t_pool ? t_pool->workers() + 1 : 1; }

WorkerPool::Scope::Scope(WorkerPool* pool) : previous_(t_pool), previousIndex_(t_index) {
    t_pool = pool;
    t_index = 0;
}

WorkerPool::Scope::~Scope() {
    t_pool = previous_;
    t_index = previousIndex_;
}

}  // namespace me
