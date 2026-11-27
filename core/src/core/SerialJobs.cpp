#include "me/core/SerialJobs.h"

#include <condition_variable>
#include <deque>
#include <mutex>

namespace me {

struct SerialJobs::State {
    std::mutex mutex;
    std::condition_variable idle;
    std::deque<std::function<void()>> queue;
    bool running = false;  // a job is working through the queue (or is queued to)

    // The job: pieces until none is left.
    static void work(const std::shared_ptr<State>& s) {
        std::unique_lock lock(s->mutex);
        for (;;) {
            if (s->queue.empty()) {
                s->running = false;
                s->idle.notify_all();
                return;
            }
            std::function<void()> piece = std::move(s->queue.front());
            s->queue.pop_front();
            lock.unlock();
            try {
                piece();
            } catch (...) {
            }
            piece = nullptr;  // its captures go before anybody is told that it is over
            lock.lock();
        }
    }
};

SerialJobs::SerialJobs(JobSystem::Priority priority) : state_(std::make_shared<State>()), priority_(priority) {}

SerialJobs::~SerialJobs() {
    std::unique_lock lock(state_->mutex);
    state_->queue.clear();
    state_->idle.wait(lock, [this] { return !state_->running; });
}

void SerialJobs::run(std::function<void()> work) {
    bool start = false;
    {
        std::lock_guard lock(state_->mutex);
        state_->queue.push_back(std::move(work));
        start = !state_->running;
        state_->running = true;
    }
    if (start) JobSystem::instance().run([s = state_] { State::work(s); }, priority_);
}

void SerialJobs::clear() {
    std::lock_guard lock(state_->mutex);
    state_->queue.clear();
}

void SerialJobs::wait() {
    std::unique_lock lock(state_->mutex);
    state_->idle.wait(lock, [this] { return !state_->running; });
}

bool SerialJobs::idle() const {
    std::lock_guard lock(state_->mutex);
    return !state_->running;
}

size_t SerialJobs::queued() const {
    std::lock_guard lock(state_->mutex);
    return state_->queue.size();
}

}  // namespace me
