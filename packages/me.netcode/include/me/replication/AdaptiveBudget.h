#pragma once
#include <cstdint>
#include <vector>

#include "me/core/Types.h"

namespace me {

// How many unreliable bytes one player gets per tick, found from how its connection takes them
// (docs/design/crowd-replication.md, section 8). It only looks at the snapshots the client acknowledged: the share that
// never was (loss) and how long the fastest one of a while took (a queue that grows in a router shows as a delay long
// before packets are dropped). It grows only while there is more to send than fits.
//
// Counts in ticks, no clock of its own: the same traffic gives the same budgets.
class AdaptiveBudget {
public:
    struct Limits {
        uint32_t minBytes = 400;   // never less than this per tick...
        uint32_t maxBytes = 0;     // ...nor more (0: no limit)
        uint32_t tickRate = 20;
    };
    // `start`: bytes per tick before anything is known. A second call changes nothing (reset() first).
    void start(uint32_t start, const Limits& limits);
    bool started() const { return budget_ > 0.0; }
    void reset() { *this = AdaptiveBudget{}; }

    // For the next packet: the budget, now and then half of it (see probe_).
    uint32_t bytes() const { return static_cast<uint32_t>(probe_ ? budget_ * 0.5 : budget_); }
    // A packet with a snapshot went out. limited: more was due than fit into the budget.
    void sent(Tick tick, size_t bytes, bool limited);
    // The client confirmed the snapshot of `tick`; now: the server's tick.
    void acked(Tick tick, Tick now);
    // Once per tick, before sending.
    void update(Tick now);

    float loss() const { return loss_; }              // share of packets lost in the last window (0..1)
    uint32_t ackDelay() const { return ackDelay_; }   // ticks until the fastest snapshot of the last window was confirmed
    uint32_t baseDelay() const;                       // ...and the shortest seen lately (without a queue)
    uint32_t decreases() const { return decreases_; }

private:
    struct Sent {
        Tick tick = 0;
        uint32_t bytes = 0;
        uint32_t delay = 0;
        bool limited = false;
        bool acked = false;
    };
    void evaluate(Tick now);
    void noteDelay(uint32_t delay, Tick now);
    Tick ticks(float seconds) const;

    Limits limits_;
    double budget_ = 0.0;
    double ceiling_ = 0.0;     // the budget at the last congestion: careful around it (0: none known)
    Tick ceilingAt_ = 0;
    std::vector<Sent> window_;
    Tick windowStart_ = 0;
    // the shortest delay of this period and of the one before: a route that changed is forgotten in time
    uint32_t minNow_ = UINT32_MAX, minBefore_ = UINT32_MAX;
    Tick periodStart_ = 0;
    // A queue that was there from the start looks like a long way. So whenever a player's budget has been used up for a while,
    // half of it is sent for a moment: a queue drains and the shortest delay shows.
    bool probe_ = false;
    bool probed_ = false;
    Tick probedAt_ = 0;
    float loss_ = 0.0f;
    uint32_t ackDelay_ = 0;
    uint32_t decreases_ = 0;
};

}  // namespace me
