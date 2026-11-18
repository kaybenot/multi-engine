#pragma once
// Threads that run work side by side (package me.netcode): the server's map instances (ServerHost::tick
// runs every due instance as one job of a batch) and, inside them, parallelFor of their systems (navigation
// agents, ...). One pool per process, no threads per instance and no oversubscription: while a batch runs,
// the threads that have no instance left to tick help with the parallelFor work of the instances that are
// still ticking; when every thread is busy with an instance, parallelFor simply runs on the calling thread.
//
//   WorkerPool::parallelFor(agents.size(), 64, [&](size_t begin, size_t end, unsigned worker) {
//       for (size_t i = begin; i < end; ++i) steer(agents[i], scratch[worker]);
//   });
//
// `worker` is 0..maxWorkers()-1, unique among the threads running chunks of one parallelFor at a time:
// index per-thread scratch with it. Chunks are fixed ranges of `grain` items, so what a chunk computes does
// not depend on how many threads there are (determinism is the caller's: chunks must not depend on each
// other's results). Chunks may run on threads that are not ticking their instance: they must not call into
// the process (sending, transfers): only compute.
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace me {

class WorkerPool {
public:
    using Job = std::function<void(size_t index)>;
    using RangeJob = std::function<void(size_t begin, size_t end, unsigned worker)>;

    // `workers` threads besides the ones that call run() (0: everything runs on the caller).
    explicit WorkerPool(unsigned workers);
    ~WorkerPool();
    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    unsigned workers() const { return static_cast<unsigned>(threads_.size()); }

    // job(0..count-1) on the workers and the calling thread; returns when every job is done. While it runs,
    // parallelFor called from a job uses this pool.
    void run(size_t count, const Job& job);

    // [0, count) in chunks of `grain`: fn(begin, end, worker) on the threads of the pool this thread works for
    // (inside run() or a Scope), and on this thread. Without a pool, or nested in another parallelFor: on this
    // thread only (fn(0, count, worker)).
    static void parallelFor(size_t count, size_t grain, const RangeJob& fn);
    // How many different `worker` values parallelFor may pass on this thread (size of per-thread scratch).
    static unsigned maxWorkers();

    // Makes `pool` the pool of this thread's parallelFor (tests, benchmarks, a client) until the scope ends.
    class Scope {
    public:
        explicit Scope(WorkerPool* pool);
        ~Scope();

    private:
        WorkerPool* previous_;
        unsigned previousIndex_;
    };

private:
    struct Group;
    void loop(unsigned index);
    bool takeWork(std::unique_lock<std::mutex>& lock, unsigned index);  // runs one job or chunk (unlocks while running)

    std::vector<std::thread> threads_;
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    const Job* job_ = nullptr;
    size_t count_ = 0, next_ = 0, finished_ = 0;
    std::vector<Group*> groups_;
    bool quit_ = false;
};

}  // namespace me
