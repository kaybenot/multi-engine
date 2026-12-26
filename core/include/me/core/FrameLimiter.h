#pragma once
// Paces a main loop to at most N frames per second (Project Settings > Player > Frame rate limit, C#
// DisplaySettings.FrameRateLimit). Only the arithmetic, without a clock: the loop asks how long is left, waits the
// way its platform can (a precise sleep; a browser skips animation frames) and says when the frame started.
//
//   limiter.remaining(now, fps) > 0: wait;  then limiter.started(now, fps)
#include <algorithm>
#include <cstdint>

namespace me {

class FrameLimiter {
public:
    /// Nanoseconds until the next frame may start; 0: now (always with fps <= 0, no limit).
    int64_t remaining(int64_t now, int32_t fps) const {
        if (fps <= 0 || !running_) return 0;
        return std::clamp<int64_t>(last_ + period(fps) - now, 0, period(fps));
    }
    /// The frame starts. Late by less than a frame, the next one is still due when it would have been: a sleep that
    /// takes a little too long, or a display whose refresh is no multiple of the limit, does not lower the average.
    void started(int64_t now, int32_t fps) {
        if (fps > 0 && running_) {
            const int64_t due = last_ + period(fps);
            last_ = now - due < period(fps) && due - now < period(fps) ? due : now;
        } else {
            last_ = now;
        }
        running_ = true;
    }

private:
    static int64_t period(int32_t fps) { return 1'000'000'000 / fps; }
    int64_t last_ = 0;
    bool running_ = false;
};

}  // namespace me
