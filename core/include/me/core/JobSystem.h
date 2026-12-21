#pragma once
// The threads of the process that run work side by side: one pool for everything (a server's map instances
// and their systems, loading assets, decoding sounds, an editor's background work), so that nothing brings
// threads of its own and the machine is never oversubscribed.
//
//   - run(): a job that runs some time later on a worker; wait() for it helps with other work meanwhile.
//     Background jobs (loading, decoding) run only on workers that have nothing else to do and never on a
//     thread that waits, so a frame never ends up doing a long load because it waited for a short job.
//   - parallelFor(): [0, count) in chunks of `grain` on the workers and the calling thread, done when it
//     returns. Chunks are fixed ranges, so what a chunk computes does not depend on how many threads there
//     are (determinism is the caller's: chunks must not depend on each other's results).
//
//       JobSystem::instance().parallelFor(agents.size(), 64, [&](size_t begin, size_t end, unsigned worker) {
//           for (size_t i = begin; i < end; ++i) steer(agents[i], scratch[worker]);
//       });
//
//     `worker` is below workerSlots() and unique among the threads running chunks of one parallelFor at a
//     time: index per-thread scratch with it.
//
// Work is kept in a queue per worker (a worker takes its newest job, idle workers steal the oldest of the
// others) plus queues for jobs handed in from other threads, by priority.
//
// The pool starts on first use with one worker less than the machine has hardware threads (at least one);
// ensureWorkers() grows it (a dedicated server with more map instances than that). It lives until the process
// ends; shutdown() joins it earlier (tests).
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <type_traits>

namespace me {

// Whether this build can start threads. The web build has none (no SharedArrayBuffer, so pages need no COOP / COEP
// headers; docs/design/web-builds.md): the pool runs a job where it is handed in, and code that would start a
// thread of its own does its work in place or later on the main loop.
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
inline constexpr bool kThreads = false;
#else
inline constexpr bool kThreads = true;
#endif

// Blocking work (a file, a request) away from the calling thread: std::async. Without threads it runs at once and
// the future is ready when this returns, so code that polls it (wait_for(0) == ready) works the same.
template <class F>
std::future<std::invoke_result_t<F>> runAsync(F&& fn) {
    if constexpr (kThreads) {
        return std::async(std::launch::async, std::forward<F>(fn));
    } else {
        std::promise<std::invoke_result_t<F>> done;
        if constexpr (std::is_void_v<std::invoke_result_t<F>>) {
            fn();
            done.set_value();
        } else {
            done.set_value(fn());
        }
        return done.get_future();
    }
}

class JobSystem {
public:
    enum class Priority : uint8_t {
        High,        // parts of something a thread is waiting for
        Normal,
        Background,  // loading, decoding: when nothing else is to do
    };
    using Job = std::function<void()>;
    using RangeJob = std::function<void(size_t begin, size_t end, unsigned worker)>;

    static JobSystem& instance();

    // A job that was handed in: done() once it ran. Copies share the job.
    class Handle {
    public:
        bool valid() const { return state_ != nullptr; }
        bool done() const;

    private:
        friend class JobSystem;
        struct State;
        std::shared_ptr<State> state_;
    };

    Handle run(Job job, Priority priority = Priority::Normal);
    // Returns when the job is done; this thread runs other (not Background) jobs meanwhile.
    void wait(const Handle& handle);

    // maxThreads: how many threads work on it at most, the caller included (0 = all of them; 1 = the caller alone).
    // Nested in another parallelFor it runs on the calling thread: fn(0, count, worker).
    void parallelFor(size_t count, size_t grain, const RangeJob& fn, unsigned maxThreads = 0);

    // Worker threads (besides the threads that call in).
    unsigned workers() const;
    // At least `count` workers from now on (never fewer than there are).
    void ensureWorkers(unsigned count);
    // How many different `worker` values parallelFor may pass: size of per-thread scratch.
    unsigned workerSlots() const;
    // This thread's worker value: its index for a worker of the pool, workers() for any other thread.
    unsigned currentWorker() const;
    // True on a thread that is running a chunk of a parallelFor.
    static bool insideParallelFor();

    // Jobs run since the pool started, and how many of them a thread took from another worker's queue.
    struct Stats {
        uint64_t jobs = 0;
        uint64_t stolen = 0;
        uint64_t parallelFors = 0;
    };
    Stats stats() const;

    // Finishes what is queued and joins the workers; the next use starts them again.
    void shutdown();

    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;

private:
    JobSystem();
    ~JobSystem();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace me
