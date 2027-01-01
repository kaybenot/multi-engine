#pragma once
// The game client's run as a C++20 coroutine (main.cpp: runClient). Each resumption runs until the next
// `co_await NextFrame{}`, one frame: the desktop resumes it in a loop, a browser from its animation frames (a page
// may not loop or wait: the browser draws and answers WebGPU and the network only after the page's task ends).
#include <coroutine>
#include <exception>
#include <utility>

namespace me {

class ClientRun {
public:
    struct promise_type {
        int result = 0;
        std::exception_ptr error;
        ClientRun get_return_object() { return ClientRun(std::coroutine_handle<promise_type>::from_promise(*this)); }
        std::suspend_never initial_suspend() noexcept { return {}; }  // starts at once, until its first frame
        std::suspend_always final_suspend() noexcept { return {}; }   // the result stays readable
        void return_value(int value) { result = value; }
        void unhandled_exception() { error = std::current_exception(); }
    };

    ClientRun() = default;
    explicit ClientRun(std::coroutine_handle<promise_type> h) : handle_(h) {}
    ClientRun(ClientRun&& o) noexcept : handle_(std::exchange(o.handle_, {})) {}
    ClientRun& operator=(ClientRun&& o) noexcept {
        if (this != &o) {
            if (handle_) handle_.destroy();
            handle_ = std::exchange(o.handle_, {});
        }
        return *this;
    }
    ClientRun(const ClientRun&) = delete;
    ClientRun& operator=(const ClientRun&) = delete;
    ~ClientRun() {
        if (handle_) handle_.destroy();
    }

    bool done() const { return !handle_ || handle_.done(); }
    // runs one frame; an exception the run did not catch comes out here
    void resume() {
        handle_.resume();
        rethrow();
    }
    // The exit code. An exception from before the first frame comes out here: the run is done then, nobody resumes it.
    int result() {
        rethrow();
        return handle_ ? handle_.promise().result : 1;
    }

private:
    void rethrow() {
        if (handle_ && handle_.done() && handle_.promise().error) std::rethrow_exception(std::exchange(handle_.promise().error, {}));
    }

    std::coroutine_handle<promise_type> handle_;
};

// co_await NextFrame{}: the end of a frame
struct NextFrame : std::suspend_always {};

}  // namespace me
