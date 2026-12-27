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
// until that is kSpare, and shrinks at once when a frame came too late, since an idle card costs frames. With a frame
// rate limit, vsync or a slow CPU nothing is blocked and nothing sleeps.
#include <algorithm>
#include <cstdint>

namespace me {

class FramePacer {
public:
    static constexpr int64_t kSpare = 2'000'000;  ///< how early a frame should come: the swings of the GPU's and CPU's times

    /// Nanoseconds to sleep before the input is read. `blocked`: how long the wait for the GPU just took.
    int64_t delay(int64_t blocked) {
        const int64_t early = blocked - kSpare;
        if (blocked < kSpare / 4) sleep_ -= std::max(kSpare, sleep_ / 4);  // too late, or nearly
        else sleep_ += early / (early > 0 ? 8 : 2);
        sleep_ = std::clamp<int64_t>(sleep_, 0, kMost);
        return sleep_;
    }
    void reset() { sleep_ = 0; }

private:
    static constexpr int64_t kMost = 100'000'000;
    int64_t sleep_ = 0;
};

}  // namespace me
