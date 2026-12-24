#include "me/replication/SpawnPacer.h"

#include <algorithm>
#include <cmath>

namespace me {

namespace {
constexpr double kGrow = 1.5;            // per tick while confirmations come in time...
constexpr double kGrowCareful = 1.1;     // ...and once they came late in this flood
constexpr double kBackOff = 0.5;
constexpr double kLateSeconds = 0.075;   // this much over the shortest time: late
constexpr double kUnknownSeconds = 0.5;  // no confirmation seen yet (just joined): late after this
constexpr double kQuietSeconds = 2.0;    // a flood after this much quiet starts anew
constexpr double kPeriodSeconds = 30.0;
constexpr size_t kMaxUnconfirmed = 256;
}  // namespace

void SpawnPacer::noteDelay(uint32_t delay, Tick now) {
    if (now - periodStart_ > periodTicks_) {
        minBefore_ = minNow_;
        minNow_ = UINT32_MAX;
        periodStart_ = now;
    }
    minNow_ = std::min(minNow_, delay);
}

void SpawnPacer::sent(Tick tick) {
    if (unconfirmed_.size() < kMaxUnconfirmed) unconfirmed_.push_back(tick);
}

void SpawnPacer::acked(Tick tick, Tick now) {
    if (now < tick) return;
    const uint32_t delay = now - tick;
    noteDelay(delay, now);
    // only what went through together with this flood says how the connection takes it, and only without a queue
    if (tick >= start_ && delay <= std::min(minNow_, minBefore_) + 1) inTime_ = true;
    // a later one confirmed: the ones before it are lost, not late
    while (!unconfirmed_.empty() && unconfirmed_.front() <= tick) unconfirmed_.pop_front();
}

void SpawnPacer::begin(Tick now, const Limits& limits) {
    const double tickRate = std::max<uint32_t>(1, limits.tickRate);
    auto ticks = [&](double seconds) { return static_cast<Tick>(std::ceil(seconds * tickRate)); };
    periodTicks_ = ticks(kPeriodSeconds);
    const double most = limits.maxBytes > 0.0 ? limits.maxBytes : 1e12;
    started_ = false;
    if (rate_ <= 0.0 || now - last_ > ticks(kQuietSeconds)) {
        rate_ = std::clamp(limits.startBytes, 1.0, most);
        tokens_ = std::max(rate_, kBurstBytes);
        held_ = careful_ = false;
        start_ = now;
        // a snapshot from before the quiet that was lost: nothing came after it to confirm
        while (!unconfirmed_.empty() && now - unconfirmed_.front() > ticks(kUnknownSeconds)) unconfirmed_.pop_front();
    } else {
        const uint32_t shortest = std::min(minNow_, minBefore_);
        const Tick late = shortest != UINT32_MAX ? shortest + std::max<Tick>(2, ticks(kLateSeconds)) : ticks(kUnknownSeconds);
        const Tick waiting = unconfirmed_.empty() ? 0 : now - unconfirmed_.front();
        if (waiting > late) {
            if (!held_) rate_ = std::max(rate_ * kBackOff, std::min(limits.startBytes * 0.25, most));
            held_ = careful_ = true;
            tokens_ = std::min(tokens_, 0.0);
        } else {
            held_ = false;
            // only when it was used up: a few entities a tick say nothing about what the connection takes
            if (tokens_ <= 0.0 && inTime_) rate_ = std::min(rate_ * (careful_ ? kGrowCareful : kGrow), most);
            tokens_ = std::min(tokens_ + rate_ * static_cast<double>(now - last_), std::max(rate_, careful_ ? 0.0 : kBurstBytes));
        }
    }
    inTime_ = false;
    last_ = now;
}

void SpawnPacer::take(size_t bytes) {
    started_ = true;
    tokens_ -= static_cast<double>(bytes);
}

}  // namespace me
