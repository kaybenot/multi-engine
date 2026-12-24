#include "me/replication/AdaptiveBudget.h"

#include <algorithm>
#include <cmath>

namespace me {

namespace {
constexpr double kPacketBytes = 1200.0;   // a bigger snapshot travels in several packets: one lost loses it all
constexpr float kLossHigh = 0.10f;        // more packets lost than this: too much is sent
constexpr float kLossLow = 0.05f;         // no growing above this
constexpr double kGrow = 1.25;            // per window while it is far from the last congestion...
constexpr double kGrowCareful = 1.04;     // ...and near it
constexpr double kBackOff = 0.75;         // when a queue builds up
constexpr float kWindowSeconds = 0.5f;
constexpr float kQueueSeconds = 0.075f;   // a delay this much over the shortest one: a queue
constexpr float kPeriodSeconds = 15.0f;   // how long the shortest delay is remembered (one to two of these)
constexpr float kCeilingSeconds = 30.0f;  // how long a congestion makes growing careful
constexpr float kProbeSeconds = 10.0f;    // a used up budget is halved for a moment this often
constexpr size_t kMinSamples = 4;
}  // namespace

void AdaptiveBudget::start(uint32_t start, const Limits& limits) {
    if (started()) return;
    limits_ = limits;
    limits_.tickRate = std::max<uint32_t>(1, limits.tickRate);
    budget_ = std::max<uint32_t>(1, start);
}

Tick AdaptiveBudget::ticks(float seconds) const { return static_cast<Tick>(std::ceil(seconds * static_cast<float>(limits_.tickRate))); }

uint32_t AdaptiveBudget::baseDelay() const {
    const uint32_t shortest = std::min(minNow_, minBefore_);
    return shortest == UINT32_MAX ? 0 : shortest;
}

void AdaptiveBudget::noteDelay(uint32_t delay, Tick now) {
    if (now - periodStart_ > ticks(kPeriodSeconds)) {
        minBefore_ = minNow_;
        minNow_ = UINT32_MAX;
        periodStart_ = now;
    }
    minNow_ = std::min(minNow_, delay);
}

void AdaptiveBudget::sent(Tick tick, size_t bytes, bool limited) {
    if (!started()) return;
    if (window_.empty()) windowStart_ = tick;
    window_.push_back({tick, static_cast<uint32_t>(std::min<size_t>(bytes, UINT32_MAX)), 0, limited, false});
}

void AdaptiveBudget::acked(Tick tick, Tick now) {
    if (!started() || now < tick) return;
    const uint32_t delay = now - tick;
    noteDelay(delay, now);
    auto it = std::lower_bound(window_.begin(), window_.end(), tick, [](const Sent& s, Tick t) { return s.tick < t; });
    if (it == window_.end() || it->tick != tick) return;
    it->acked = true;
    it->delay = delay;
}

void AdaptiveBudget::update(Tick now) {
    if (!started() || window_.empty()) return;
    const Tick length = std::max<Tick>(8, ticks(kWindowSeconds));
    // the last snapshots of the window get time to be confirmed: the shortest delay and a good margin for a queue
    const Tick settle = baseDelay() + std::max<Tick>(4, static_cast<Tick>(limits_.tickRate / 4));
    if (now - windowStart_ < length + settle) return;
    // snapshots too young to judge are not counted
    while (!window_.empty() && now - window_.back().tick < settle && !window_.back().acked) window_.pop_back();
    evaluate(now);
    window_.clear();  // what is sent from now on has the new budget
}

void AdaptiveBudget::evaluate(Tick now) {
    if (window_.size() < kMinSamples) return;
    size_t confirmed = 0, limited = 0;
    double bytes = 0.0;
    uint32_t delay = UINT32_MAX;
    for (const Sent& s : window_) {
        bytes += s.bytes;
        limited += s.limited;
        if (!s.acked) continue;
        ++confirmed;
        delay = std::min(delay, s.delay);
    }
    // Silence says nothing about the bandwidth (a client loading, a break in the connection): keep what we have.
    if (confirmed == 0) return;
    const double count = static_cast<double>(window_.size()), average = bytes / count;
    const double packets = std::max(1.0, std::ceil(average / kPacketBytes));
    loss_ = static_cast<float>(1.0 - std::pow(static_cast<double>(confirmed) / count, 1.0 / packets));
    ackDelay_ = delay;

    if (probe_) {  // (its delays are noted: the next window is judged by them)
        probe_ = false;
        probed_ = true;
        probedAt_ = now;
        return;
    }
    const bool queue = delay >= baseDelay() + std::max<Tick>(2, ticks(kQueueSeconds));
    // a player who gets much less than the budget does not lose packets because of it
    const bool lossy = loss_ > kLossHigh && average > budget_ * 0.5;
    if (ceiling_ > 0.0 && now - ceilingAt_ > ticks(kCeilingSeconds)) ceiling_ = 0.0;

    const double least = limits_.minBytes, most = limits_.maxBytes ? std::max<double>(limits_.maxBytes, least) : 4e9;
    if (queue || lossy) {
        ceiling_ = budget_;
        ceilingAt_ = now;
        const double factor = queue ? kBackOff : std::max(0.5, 1.0 - 0.5 * static_cast<double>(loss_));
        budget_ = std::clamp(budget_ * factor, least, most);
        ++decreases_;
        return;
    }
    if (limited * 2 >= window_.size() && (!probed_ || now - probedAt_ > ticks(kProbeSeconds))) probe_ = true;
    if (loss_ <= kLossLow && limited * 4 >= window_.size()) {
        const bool careful = ceiling_ > 0.0 && budget_ >= ceiling_ * 0.8;
        budget_ = std::clamp(budget_ * (careful ? kGrowCareful : kGrow), least, most);
    }
}

}  // namespace me
