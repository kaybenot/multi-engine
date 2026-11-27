#include "me/editor/EditorTask.h"

#include <algorithm>
#include <exception>
#include <thread>

#include "me/core/Log.h"

namespace me::editor {

namespace {
using Clock = std::chrono::steady_clock;
double msSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
}  // namespace

EditorTask::~EditorTask() { joinWorker(); }  // a worker step always ends on its own

// (waiting for a job lets this thread run other jobs of the pool meanwhile, never Background ones)
void EditorTask::joinWorker() {
    if (!worker_.valid()) return;
    JobSystem::instance().wait(worker_);
    worker_ = {};
}

void EditorTask::add(std::string name, Where where, StepFn fn, float weight, bool cancellable) {
    steps_.push_back({std::move(name), where, std::move(fn), std::max(weight, 0.0f), cancellable});
}

void EditorTask::setStepProgress(float fraction) { stepProgress_ = std::clamp(fraction, 0.0f, 1.0f); }

void EditorTask::note(std::string line) {
    logInfo("{}", line);
    std::lock_guard lock(mutex_);
    notes_.push_back(std::move(line));
    while (notes_.size() > 64) notes_.pop_front();
}

void EditorTask::fail(std::string error) {
    std::lock_guard lock(mutex_);
    if (error_.empty()) error_ = std::move(error);
}

std::string EditorTask::error() const {
    std::lock_guard lock(mutex_);
    return error_;
}

std::vector<std::string> EditorTask::notes(size_t last) const {
    std::lock_guard lock(mutex_);
    const size_t first = notes_.size() > last ? notes_.size() - last : 0;
    return {notes_.begin() + static_cast<std::ptrdiff_t>(first), notes_.end()};
}

bool EditorTask::canCancel() const {
    if (finished()) return false;
    if (!stepStarted_ || current_ >= steps_.size()) return true;
    return steps_[current_].cancellable;
}

float EditorTask::progress() const {
    if (state_ == State::Succeeded) return 1.0f;
    float total = 0, done = 0;
    for (size_t i = 0; i < steps_.size(); ++i) {
        total += steps_[i].weight;
        if (i < current_) done += steps_[i].weight;
        else if (i == current_ && stepStarted_) done += steps_[i].weight * stepProgress_.load();
    }
    return total > 0 ? std::clamp(done / total, 0.0f, 1.0f) : 0.0f;
}

std::string EditorTask::currentStep() const { return current_ < steps_.size() ? steps_[current_].name : std::string(); }

double EditorTask::elapsedMs() const { return taskStarted_ ? msSince(taskStart_) : 0.0; }

void EditorTask::beginStep() {
    stepStarted_ = true;
    stepStart_ = Clock::now();
    stepProgress_ = 0.0f;
    timings_.push_back({steps_[current_].name, steps_[current_].where, 0, 0, 0});
    if (steps_[current_].where == Where::Worker) {
        workerDone_ = false;
        StepFn& fn = steps_[current_].fn;
        // Background: a step may take seconds, and no thread that waits for a short job must end up running it
        worker_ = JobSystem::instance().run([this, &fn] {
            Result r = Result::Failed;
            try {
                r = fn(*this);
                if (r == Result::More || r == Result::Wait) r = Result::Done;  // a worker step runs to its end in one call
            } catch (const std::exception& e) {
                fail(e.what());
            } catch (...) {
                fail("unknown error");
            }
            workerResult_ = static_cast<int>(r);
            workerDone_ = true;
        }, JobSystem::Priority::Background);
    }
}

void EditorTask::endStep(Result result) {
    timings_.back().totalMs = msSince(stepStart_);
    stepStarted_ = false;
    const bool hasError = !error().empty();
    if (result == Result::Failed || hasError) {
        if (!hasError) fail("step \"" + steps_[current_].name + "\" failed");
        finish(State::Failed);
        return;
    }
    ++current_;
    if (current_ >= steps_.size()) finish(State::Succeeded);
    else if (cancel_) finish(State::Cancelled);  // between steps: always safe
}

void EditorTask::finish(State state) {
    state_ = state;
    joinWorker();
}

bool EditorTask::pump(std::chrono::milliseconds budget) {
    if (finished()) return false;
    const auto start = Clock::now();
    if (!taskStarted_) {
        taskStarted_ = true;
        taskStart_ = start;
    }
    while (!finished()) {
        if (!stepStarted_) {
            if (cancel_) {
                finish(State::Cancelled);
                break;
            }
            beginStep();
        }
        Step& step = steps_[current_];
        if (step.where == Where::Worker) {
            if (!workerDone_) break;  // still running: look again next frame
            joinWorker();
            endStep(static_cast<Result>(workerResult_.load()));
        } else {
            const auto sliceStart = Clock::now();
            Result r = Result::Failed;
            try {
                r = step.fn(*this);
            } catch (const std::exception& e) {
                fail(e.what());
            } catch (...) {
                fail("unknown error");
            }
            StepTiming& t = timings_.back();
            t.longestSliceMs = std::max(t.longestSliceMs, msSince(sliceStart));
            ++t.slices;
            if ((r == Result::More || r == Result::Wait) && error().empty()) {
                if (cancel_ && step.cancellable) {
                    timings_.back().totalMs = msSince(stepStart_);
                    stepStarted_ = false;
                    finish(State::Cancelled);
                    break;
                }
                if (r == Result::Wait) break;
            } else {
                endStep(r);
            }
        }
        if (Clock::now() - start >= budget) break;
    }
    longestPumpMs_ = std::max(longestPumpMs_, msSince(start));
    return !finished();
}

void EditorTask::runToEnd() {
    while (pump(std::chrono::milliseconds(1000)))
        if (stepStarted_ && current_ < steps_.size() && steps_[current_].where == Where::Worker) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

}  // namespace me::editor
