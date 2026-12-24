#pragma once
// Network time (docs/design/realtime-interactions.md, sections 2-3): integer microseconds since a map instance
// started, the same scale on the server and on every client. The server's time is the time of its ticks (a pause
// stops it, the time scale does not change it); a client estimates it with ClockSync. Integers, so windows,
// phases of actions and trajectories compare the same way on both sides.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "me/core/Types.h"

namespace me {

using NetTime = int64_t;  // microseconds since the instance started
inline constexpr NetTime kNoNetTime = INT64_MIN;
inline constexpr NetTime kNetSecond = 1'000'000;
inline constexpr NetTime kNetMillisecond = 1'000;

// The time of tick `tick` (the state numbered `tick` describes this moment). Integer division: the same on every
// machine.
inline NetTime tickToTime(Tick tick, uint32_t tickRate) {
    return static_cast<NetTime>(tick) * kNetSecond / static_cast<NetTime>(tickRate ? tickRate : 1);
}
// The tick whose time is at or before `time` (0 before the start).
inline Tick timeToTick(NetTime time, uint32_t tickRate) {
    if (time <= 0) return 0;
    return static_cast<Tick>(time * static_cast<NetTime>(tickRate ? tickRate : 1) / kNetSecond);
}
inline NetTime secondsToNetTime(double seconds) { return static_cast<NetTime>(std::llround(seconds * 1e6)); }
inline double netTimeToSeconds(NetTime t) { return static_cast<double>(t) * 1e-6; }
// A time another machine claims, no further from `now` than an hour: whatever it sent, sums and differences of times
// cannot overflow. (What is plausible is up to the caller; an honest time is never near these limits.)
inline NetTime saneNetTime(NetTime claimed, NetTime now) { return std::clamp(claimed, now - 3600 * kNetSecond, now + 3600 * kNetSecond); }
inline NetTime msToNetTime(double ms) { return static_cast<NetTime>(std::llround(ms * 1e3)); }

// A client's estimate of the server's clock. The client sends TimeRequest(t0) now and then; the server answers with
// its time ts; the answer arrives at t3 (t0, t3: the client's own clock, microseconds). Each sample's offset is off by
// half the difference of its two legs (and of the waiting for a tick / frame on each side). Of the last 32 samples
// the better half by round trip (the least queuing) is averaged: one sample with the smallest round trip is often
// lopsided under jitter, the average of several is not. The clock shown to game code
// moves towards it by changing its rate (at most +/- kMaxSlew), so it never jumps and never goes backwards; only the
// first sample (and a reset after a map change) sets it directly.
class ClockSync {
public:
    static constexpr double kMaxSlew = 0.05;         // the shown clock runs at 0.95x .. 1.05x while it catches up
    static constexpr NetTime kSnapError = 250'000;  // a bigger error (before the first sample settles) is set at once
    static constexpr int kWindow = 32;

    void reset() { *this = ClockSync{}; }
    // A pause of the server or the end of one: the offset changes on purpose, old samples no longer apply.
    void clearSamples() {
        count_ = 0;
        next_ = 0;
    }

    void addSample(int64_t t0, NetTime serverTime, int64_t t3) {
        if (t3 < t0) return;
        const int64_t rtt = t3 - t0;
        // offset = server - local, at the middle of the round trip
        const int64_t offset = serverTime - (t0 + rtt / 2);
        window_[static_cast<size_t>(next_)] = {rtt, offset};
        next_ = (next_ + 1) % kWindow;
        if (count_ < kWindow) ++count_;
        ++samples_;
        // the better half of the window by round trip
        std::array<int, kWindow> order{};
        double sum = 0.0;
        for (int i = 0; i < count_; ++i) {
            order[static_cast<size_t>(i)] = i;
            sum += static_cast<double>(window_[static_cast<size_t>(i)].rtt);
        }
        std::sort(order.begin(), order.begin() + count_,
                  [&](int a, int b) { return window_[static_cast<size_t>(a)].rtt < window_[static_cast<size_t>(b)].rtt; });
        const int used = count_ < 4 ? count_ : count_ / 2;
        double offsets = 0.0;
        for (int i = 0; i < used; ++i) offsets += static_cast<double>(window_[static_cast<size_t>(order[static_cast<size_t>(i)])].offset);
        targetOffset_ = static_cast<int64_t>(std::llround(offsets / used));
        minRtt_ = window_[static_cast<size_t>(order[0])].rtt;
        const double mean = sum / count_;
        double dev = 0.0;
        for (int i = 0; i < count_; ++i) dev += std::abs(static_cast<double>(window_[static_cast<size_t>(i)].rtt) - mean);
        jitter_ = dev / count_;
        rttSmoothed_ = rttSmoothed_ <= 0.0 ? static_cast<double>(rtt) : rttSmoothed_ + (static_cast<double>(rtt) - rttSmoothed_) * 0.1;
        hasTarget_ = true;
    }

    // Moves the shown clock to the local time `local` (microseconds of the client's clock). paused: the server stands
    // still, so does the clock. Returns now().
    NetTime update(int64_t local, bool paused) {
        if (!hasTarget_) {
            lastLocal_ = local;
            return shown_;
        }
        if (!hasShown_) {
            shown_ = local + targetOffset_;
            hasShown_ = true;
            lastLocal_ = local;
            return shown_;
        }
        const int64_t elapsed = local - lastLocal_;
        lastLocal_ = local;
        if (elapsed <= 0) return shown_;
        if (paused) return shown_;
        const NetTime target = local + targetOffset_;
        const NetTime free = shown_ + elapsed;
        const int64_t error = target - free;
        if (error > kSnapError) {  // far behind (a long hitch): catch up at once, forwards only
            shown_ = target;
            return shown_;
        }
        const int64_t limit = static_cast<int64_t>(static_cast<double>(elapsed) * kMaxSlew);
        const int64_t correction = error > limit ? limit : (error < -limit ? -limit : error);
        shown_ = free + correction;
        return shown_;
    }

    bool synced() const { return hasShown_; }
    NetTime now() const { return shown_; }
    // What the clock aims at for the local time `local` (tests: the error of now()).
    NetTime target(int64_t local) const { return local + targetOffset_; }
    double rttMs() const { return rttSmoothed_ * 1e-3; }      // smoothed round trip
    double minRttMs() const { return static_cast<double>(minRtt_) * 1e-3; }  // the best of the window
    double jitterMs() const { return jitter_ * 1e-3; }       // mean deviation of the window's round trips
    uint64_t samples() const { return samples_; }

private:
    struct Sample {
        int64_t rtt = 0;
        int64_t offset = 0;
    };
    std::array<Sample, kWindow> window_{};
    int count_ = 0, next_ = 0;
    uint64_t samples_ = 0;
    int64_t targetOffset_ = 0;
    int64_t minRtt_ = 0;
    double jitter_ = 0.0;
    double rttSmoothed_ = 0.0;
    bool hasTarget_ = false;
    bool hasShown_ = false;
    NetTime shown_ = 0;
    int64_t lastLocal_ = 0;
};

}  // namespace me
