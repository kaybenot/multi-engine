#pragma once
#include <cstdint>
#include <deque>

#include "me/core/Types.h"

namespace me {

// How many bytes of new entities one player gets per tick when more come into view than fit into one message
// (docs/design/crowd-replication.md, section 10). A spawn is reliable, so a flood of them cannot be dropped: it fills the
// queue of a slow connection and everything after it waits. The pacer starts moderately, sends more every tick while the
// player's client confirms snapshots as fast as it always did, and stops for a while when confirmations come late: a queue
// in a router, or a client that is busy creating what it got.
//
// Counts in ticks, no clock of its own: the same traffic gives the same pace.
class SpawnPacer {
public:
    struct Limits {
        double startBytes = 4096.0;  // per tick, at the start of every flood
        double maxBytes = 0.0;       // per tick at most (0: no limit)
        uint32_t tickRate = 20;
    };
    // Up to this many bytes go in one tick after a quiet time, whatever the tick rate: a few entities coming into view
    // never wait.
    static constexpr double kBurstBytes = 4096.0;

    // A snapshot went out / the client confirmed the one of `tick`; now: the server's tick.
    void sent(Tick tick);
    void acked(Tick tick, Tick now);

    // Once per tick in which entities wait, before take(): what this tick may send.
    void begin(Tick now, const Limits& limits);
    // May another one go now? The first of a tick always may, so everything arrives in the end, also at a client that
    // confirms nothing.
    bool open() const { return !started_ || (!held_ && tokens_ > 0.0); }
    void take(size_t bytes);

    bool held() const { return held_; }          // confirmations are late: one at a time
    double bytesPerTick() const { return rate_; }

private:
    void noteDelay(uint32_t delay, Tick now);

    double rate_ = 0.0;     // bytes per tick now (0: no flood yet)
    double tokens_ = 0.0;   // what is left; below zero after an entity bigger than that
    Tick last_ = 0;         // the last tick with begin()
    bool started_ = false;  // something went in this tick
    bool held_ = false;
    bool careful_ = false;  // confirmations were late in this flood: grow slowly
    bool inTime_ = false;   // a snapshot of this flood was confirmed without delay since the last tick
    Tick start_ = 0;        // the first tick of the flood
    std::deque<Tick> unconfirmed_;  // snapshots not confirmed yet (nor any later one)
    // the shortest time to a confirmation, in ticks, of this period and the one before (a route that changed is forgotten)
    uint32_t minNow_ = UINT32_MAX, minBefore_ = UINT32_MAX;
    Tick periodStart_ = 0, periodTicks_ = 600;
};

}  // namespace me
