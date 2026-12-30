#pragma once
// Keeps the delay between the player's input and the picture short when the graphics card is the limit.
//
// A frame that is ready early only waits in the queue behind the one the card draws, with input that gets older. So the
// loop first waits until the card is done with the frame before the last (that frame's resources are needed anyway), then
// sleeps for as long as the new frame would stand in the queue, and only then reads the input:
//
//   blocked = wait for the GPU;  sleep(pacer.delay(blocked));  read the input, simulate, record, submit
//
// Only the arithmetic, without a clock. How long the loop is blocked says how early the last frame came: the sleep grows
// until the earliest frames of a stretch still come kSpare early.
//
// The sleep itself has to be steady. It decides when the input is read, so every change of it is a step of the mouse and
// of all movement that is too short or too long for the picture it is shown in. The CPU's time differs from frame to
// frame (a local server's ticks fall on some of them only), hence the look at a stretch of frames and the small steps.
// Only frames that keep coming too late shrink it quickly, since an idle card costs frames. With a frame rate limit,
// vsync or a slow CPU nothing is blocked and nothing sleeps.
#include <algorithm>
#include <cstdint>
#include <utility>

namespace me {

class FramePacer {
public:
    static constexpr int64_t kSpare = 1'000'000;  ///< how early the latest frames of a stretch should come
    static constexpr int kStretch = 32;           ///< frames looked at: many ticks of a local server, half a second at 60 FPS

    /// Nanoseconds to sleep before the input is read. `blocked`: how long the wait for the GPU just took.
    int64_t delay(int64_t blocked) {
        blocked_[next_++ % kStretch] = blocked;
        late_ = blocked < kLate ? late_ + 1 : 0;
        if (late_ > 1) {  // not a single long frame: the card got faster or the game slower
            sleep_ -= std::max(kSpare, sleep_ / 4);
        } else {
            const int64_t early = usualLeast() - kSpare;
            sleep_ += early / (early > 0 ? kStretch : 16);
        }
        sleep_ = std::clamp<int64_t>(sleep_, 0, kMost);
        return sleep_;
    }
    void reset() { *this = {}; }

private:
    static constexpr int64_t kMost = 100'000'000;
    static constexpr int64_t kLate = 50'000;

    // The second shortest wait of the stretch: one long frame alone does not count.
    int64_t usualLeast() const {
        int64_t least = INT64_MAX, second = INT64_MAX;
        for (int i = 0; i < static_cast<int>(std::min<uint32_t>(next_, kStretch)); ++i) {
            if (blocked_[i] < least) second = std::exchange(least, blocked_[i]);
            else second = std::min(second, blocked_[i]);
        }
        return second == INT64_MAX ? least : second;
    }

    int64_t blocked_[kStretch] = {};
    uint32_t next_ = 0;
    int late_ = 0;
    int64_t sleep_ = 0;
};

}  // namespace me
