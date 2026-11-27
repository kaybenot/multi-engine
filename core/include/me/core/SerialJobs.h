#pragma once
// Work done one piece after another on the job system, in the order it was handed in: what used to be "a
// thread of its own that reads files" (a streamer, a compiler's queue, an editor's background work). The
// pieces run as one Background job at a time (me/core/JobSystem.h): on a worker that has nothing else to do,
// never on a thread that waits for something, and never two at once, so they need no locks among themselves.
//
//   SerialJobs reads;
//   reads.run([this, cell] { results_.push(read(cell)); });   // returns at once
//   ...
//   reads.wait();                                             // or: the destructor
//
// The destructor drops what has not started and waits for the piece that runs: nothing of the owner is touched
// afterwards. Do not wait (or destroy one) inside a job of the pool: a Background job runs only when a worker
// is free.
#include <cstddef>
#include <functional>
#include <memory>

#include "me/core/JobSystem.h"

namespace me {

class SerialJobs {
public:
    explicit SerialJobs(JobSystem::Priority priority = JobSystem::Priority::Background);
    ~SerialJobs();
    SerialJobs(const SerialJobs&) = delete;
    SerialJobs& operator=(const SerialJobs&) = delete;

    // Runs `work` after everything handed in before it. An exception it throws is swallowed (the next piece runs).
    void run(std::function<void()> work);
    // Drops the pieces that have not started.
    void clear();
    // Returns when nothing runs and nothing is queued.
    void wait();
    // Nothing runs and nothing is queued.
    bool idle() const;
    // Pieces that have not started.
    size_t queued() const;

private:
    struct State;
    std::shared_ptr<State> state_;  // shared with the job that runs the pieces
    JobSystem::Priority priority_;
};

}  // namespace me
