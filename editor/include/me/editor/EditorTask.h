#pragma once
// EditorTask: a long editor operation (opening a project, a large map, an import, a bake) as a
// list of steps that never stall the editor's frame. A step runs either on a worker (a Background job
// of the process's job system, me/core/JobSystem.h: work
// that touches nothing the main thread uses meanwhile: files, parsing, importers that allow it) or
// on the main thread in slices: the step returns More while it has work left, and pump() calls it
// again until the frame's time budget is used up. The editor keeps handling window events and
// drawing (a progress screen) the whole time.
//
//   EditorTask task("Opening MyGame");
//   task.add("Scanning assets", EditorTask::Where::Worker, [&](EditorTask& t) { ...; return EditorTask::Result::Done; });
//   task.add("Loading packages", EditorTask::Where::Main, [&, i = size_t{0}](EditorTask& t) mutable {
//       loadOne(i++);
//       t.setStepProgress(float(i) / count);
//       return i < count ? EditorTask::Result::More : EditorTask::Result::Done;
//   });
//   while (!task.finished()) task.pump(std::chrono::milliseconds(30));  // once per frame
//
// A step that fails calls fail("why") (or returns Result::Failed): the task stops and error() says
// why. Cancelling (requestCancel()) is honoured between steps and by steps that check
// cancelRequested(); a step that must not be interrupted is added with cancellable = false (the
// task then cancels after it).
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "me/core/JobSystem.h"

namespace me::editor {

class EditorTask {
public:
    enum class Where { Main, Worker };
    // Done: next step. More: call again (this frame if time is left). Wait: call again next frame
    // (waiting for something the frame does, e.g. the first pictures of a scene). Failed: stop.
    enum class Result { Done, More, Wait, Failed };
    using StepFn = std::function<Result(EditorTask&)>;

    struct StepTiming {
        std::string name;
        Where where = Where::Main;
        double totalMs = 0;         // from start to end of the step (worker: wall time)
        double longestSliceMs = 0;  // main thread: the longest single call (what one frame paid)
        int slices = 0;
    };

    explicit EditorTask(std::string title) : title_(std::move(title)) {}
    ~EditorTask();
    EditorTask(const EditorTask&) = delete;
    EditorTask& operator=(const EditorTask&) = delete;

    // weight: the step's share of the progress bar (relative to the other steps).
    void add(std::string name, Where where, StepFn fn, float weight = 1.0f, bool cancellable = true);

    // Runs the task on the calling (main) thread for at most `budget`: main-thread steps slice by
    // slice, worker steps are started and polled. Returns true while the task is not finished.
    bool pump(std::chrono::milliseconds budget);
    // Runs everything to the end on the calling thread (tests, tools without a window).
    void runToEnd();

    // ---- for steps (thread-safe)
    void setStepProgress(float fraction);  // 0..1 of the current step
    void note(std::string line);           // a line for the progress screen (also logged)
    void fail(std::string error);          // the task stops after this step
    bool cancelRequested() const { return cancel_.load(); }

    // ---- state (main thread)
    const std::string& title() const { return title_; }
    bool finished() const { return state_ != State::Running; }
    bool succeeded() const { return state_ == State::Succeeded; }
    bool failed() const { return state_ == State::Failed; }
    bool cancelled() const { return state_ == State::Cancelled; }
    bool started() const { return current_ > 0 || stepStarted_; }
    void requestCancel() { cancel_ = true; }
    // Whether cancelling now takes effect at once (between steps or in a cancellable step).
    bool canCancel() const;
    std::string error() const;
    float progress() const;  // 0..1 over all steps
    std::string currentStep() const;
    size_t stepCount() const { return steps_.size(); }
    size_t stepIndex() const { return current_; }
    std::vector<std::string> notes(size_t last) const;
    const std::vector<StepTiming>& timings() const { return timings_; }
    double elapsedMs() const;
    // The longest time one pump() call spent on the main thread (what the slowest frame paid).
    double longestPumpMs() const { return longestPumpMs_; }

private:
    enum class State { Running, Succeeded, Failed, Cancelled };
    struct Step {
        std::string name;
        Where where;
        StepFn fn;
        float weight;
        bool cancellable;
    };
    void beginStep();
    void endStep(Result result);
    void finish(State state);

    std::string title_;
    std::vector<Step> steps_;
    std::vector<StepTiming> timings_;
    size_t current_ = 0;
    bool stepStarted_ = false;
    std::chrono::steady_clock::time_point stepStart_{};
    std::chrono::steady_clock::time_point taskStart_{};
    bool taskStarted_ = false;
    double longestPumpMs_ = 0;
    State state_ = State::Running;
    std::atomic<bool> cancel_{false};
    std::atomic<float> stepProgress_{0.0f};
    // worker step
    JobSystem::Handle worker_;  // the worker step that runs
    void joinWorker();
    std::atomic<bool> workerDone_{false};
    std::atomic<int> workerResult_{0};
    mutable std::mutex mutex_;  // error_, notes_
    std::string error_;
    std::deque<std::string> notes_;
};

}  // namespace me::editor
