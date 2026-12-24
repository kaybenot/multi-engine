#pragma once
// The input stream (docs/design/realtime-interactions.md, section 2.4): a client's inputs with exact times, sent
// unreliably many times over (every packet repeats what the server has not confirmed), and the server's buffer of
// them with a watermark: "I have every input of this player up to time X". Inputs are events on channels: the
// input actions marked "network" in Project Settings > Input (channel = their number), and the engine's own
// channels (kInputChannelEngine and above: the view offset of a group, ...).
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "me/net/BitStream.h"
#include "me/netcode/NetTime.h"

namespace me {

inline constexpr uint16_t kInputChannelEngine = 0xFF00;          // channels from here on belong to the engine
inline constexpr uint16_t kInputChannelViewOffset = 0xFF00;      // data: u32 group, u32 offset (us)
inline constexpr uint16_t kInputChannelPackage = 0xFF10;         // packages: 0xFF10.. (me.actions, ...)
inline constexpr int kInputEventBytes = 16;

struct InputEvent {
    uint32_t seq = 0;            // numbered by the client without gaps
    NetTime time = 0;            // the client's network time when it read its devices
    uint16_t channel = 0;
    uint8_t flags = 0;           // kInputEvent* bits (set by the server)
    uint8_t size = 0;            // bytes of data used
    uint8_t data[kInputEventBytes] = {};

    float f(int i) const {
        float v;
        std::memcpy(&v, data + i * 4, 4);
        return v;
    }
    uint32_t u(int i) const {
        uint32_t v;
        std::memcpy(&v, data + i * 4, 4);
        return v;
    }
};
inline constexpr uint8_t kInputEventClamped = 1u << 0;  // the server moved its time into the plausible range
inline constexpr uint8_t kInputEventAfterGap = 1u << 1;  // inputs before it were lost for good
inline constexpr uint8_t kInputEventRejected = 1u << 2;  // over its channel's rate, or refused by a validator: not used

// ---------------------------------------------------------------- client

// What a client recorded and the server has not confirmed. Fixed size: no allocation per frame.
class ClientInputStream {
public:
    static constexpr int kCapacity = 256;
    static constexpr int kMaxPerPacket = 32;  // older unconfirmed events than this are left to the gap detection

    // A new event at `time` (the client's network time). False: the buffer is full of unconfirmed events (the
    // oldest is dropped: the server will see a gap).
    bool record(NetTime time, uint16_t channel, const void* data, uint8_t size) {
        InputEvent& e = ring_[static_cast<size_t>(nextSeq_ % kCapacity)];
        bool overflow = false;
        if (nextSeq_ - acked_ >= kCapacity) {
            ++acked_;  // dropped unconfirmed
            overflow = true;
        }
        e = InputEvent{};
        e.seq = nextSeq_++;
        e.time = time < lastTime_ ? lastTime_ : time;
        lastTime_ = e.time;
        e.channel = channel;
        e.size = size > kInputEventBytes ? kInputEventBytes : size;
        if (data && e.size) std::memcpy(e.data, data, e.size);
        ++recorded_;
        return !overflow;
    }
    // The server has every event before `next` (InputAck).
    void acknowledge(uint32_t next) {
        if (next > acked_ && next <= nextSeq_) acked_ = next;
    }
    // One InputStream record: covered (inputs complete up to this time), then the newest unconfirmed events.
    void write(BitWriter& w, NetTime covered) const {
        if (covered < lastTime_) covered = lastTime_;
        w.writeVarInt(covered);
        uint32_t first = acked_;
        if (nextSeq_ - first > kMaxPerPacket) first = nextSeq_ - kMaxPerPacket;
        w.writeVarUInt(first);
        w.writeVarUInt(nextSeq_ - first);
        for (uint32_t s = first; s < nextSeq_; ++s) {
            const InputEvent& e = ring_[static_cast<size_t>(s % kCapacity)];
            w.writeVarUInt(static_cast<uint64_t>(covered - e.time));  // >= 0: times only grow
            w.writeVarUInt(e.channel);
            w.writeU8(e.size);
            w.writeBytes(e.data, e.size);
        }
    }
    uint32_t nextSeq() const { return nextSeq_; }
    uint32_t unacknowledged() const { return nextSeq_ - acked_; }
    uint64_t recorded() const { return recorded_; }
    NetTime lastTime() const { return lastTime_; }
    // The event `seq` while it is still in the buffer (null: confirmed long ago or not recorded).
    const InputEvent* find(uint32_t seq) const {
        if (seq >= nextSeq_ || nextSeq_ - seq > kCapacity) return nullptr;
        return &ring_[static_cast<size_t>(seq % kCapacity)];
    }
    // Every event still in the buffer with a time in [from, to], in order (predicted game code reads its step's).
    template <class F>
    void forEachInRange(NetTime from, NetTime to, F&& f) const {
        const uint32_t oldest = nextSeq_ > kCapacity ? nextSeq_ - kCapacity : 0;
        for (uint32_t s = oldest; s < nextSeq_; ++s) {
            const InputEvent& e = ring_[static_cast<size_t>(s % kCapacity)];
            if (e.time > to) break;
            if (e.time >= from) f(e);
        }
    }
    void reset() { *this = ClientInputStream{}; }

private:
    std::array<InputEvent, kCapacity> ring_{};
    uint32_t nextSeq_ = 0;  // the next event's number
    uint32_t acked_ = 0;    // every event before it is confirmed
    NetTime lastTime_ = 0;
    uint64_t recorded_ = 0;
};

// ---------------------------------------------------------------- server

// The server's limits for the times a client reports (set from the measured lag of its inputs; section 5).
struct InputTimeLimits {
    NetTime maxAge = 400 * kNetMillisecond;   // an input older than now - maxAge is moved to that time
    NetTime future = 30 * kNetMillisecond;    // an input later than now + future is moved to that time
    // events per second of one game channel at most (0: no limit), with a burst of `rateBurst`; measured on the
    // events' own times (which only grow and stay within the range above), so a client cannot get more by lying
    float ratePerSecond = 0.0f;
    float rateBurst = 8.0f;
};

// The rate of a client's clock against the server's: the time its input packets cover, against the server's time,
// over windows of a few seconds. A clock that runs faster (a speed hack) is clamped anyway (inputs never get later
// than now + future), but is reported: telemetry, and the game may act on it.
struct ClockRateCheck {
    static constexpr NetTime kWindow = 3 * kNetSecond;
    static constexpr double kTolerance = 0.03;  // the clock sync slews at most 5 % and only briefly
    double rate = 1.0;         // the last window's rate (1: as fast as the server)
    uint32_t fastWindows = 0;  // windows faster than 1 + kTolerance
    uint32_t inARow = 0;
    bool suspected = false;    // two windows in a row were fast

    void observe(NetTime now, NetTime covered) {
        if (startNow_ == kNoNetTime) {
            startNow_ = now;
            startCovered_ = covered;
            return;
        }
        if (now - startNow_ < kWindow) return;
        rate = static_cast<double>(covered - startCovered_) / static_cast<double>(now - startNow_);
        if (rate > 1.0 + kTolerance) {
            ++fastWindows;
            if (++inARow >= 2) suspected = true;
        } else {
            inARow = 0;
        }
        startNow_ = now;
        startCovered_ = covered;
    }

private:
    NetTime startNow_ = kNoNetTime, startCovered_ = 0;
};

// The inputs of one player on the server, in a ring, by number. Every packet repeats what the server has not
// confirmed, so a lost packet costs nothing; only when the client had to drop unconfirmed events (more than it may
// send) is there a gap: the events are lost for good, the watermark goes on without them, the gap is counted.
class InputBuffer {
public:
    static constexpr int kCapacity = 1024;

    struct Stats {
        uint64_t received = 0;     // events stored
        uint64_t duplicates = 0;   // events that arrived again (redundancy)
        uint64_t gaps = 0;         // times events were lost for good
        uint64_t lostEvents = 0;   // events lost in those gaps
        uint64_t clamped = 0;      // events whose time was moved into the plausible range
        uint64_t packets = 0;
        uint64_t stalePackets = 0;  // older than one already applied (reordered): only their events count
        uint64_t rateLimited = 0;   // over their channel's rate: not used
        uint64_t rejected = 0;      // refused by the game's validators
        NetTime maxAhead = 0;       // the furthest a packet claimed to be ahead of the server (before clamping)
    };

    // Reads one InputStream record. now: the server's time; limits: how far the client's times may be from it.
    // False: malformed (the reader failed).
    bool read(BitReader& r, NetTime now, const InputTimeLimits& limits) {
        const NetTime covered = saneNetTime(r.readVarInt(), now);
        const uint32_t first = static_cast<uint32_t>(r.readVarUInt());
        const uint32_t count = static_cast<uint32_t>(r.readVarUInt());
        if (!r.ok() || count > 64) {
            r.fail();
            return false;
        }
        ++stats_.packets;
        limits_ = limits;
        clock_.observe(now, covered);
        if (covered - now > stats_.maxAhead) stats_.maxAhead = covered - now;
        const NetTime lo = now - limits.maxAge, hi = now + limits.future;
        if (first > next_) {  // the client dropped events it could not send any more: a gap
            stats_.gaps += 1;
            stats_.lostEvents += first - next_;
            gapPending_ = true;
            next_ = first;
            advance();  // events after the gap may already be here (an older packet arrived late)
        }
        for (uint32_t i = 0; i < count; ++i) {
            const NetTime back = static_cast<NetTime>(std::min<uint64_t>(r.readVarUInt(), 3600 * kNetSecond));
            const uint16_t channel = static_cast<uint16_t>(r.readVarUInt());
            const uint8_t size = r.readU8();
            if (!r.ok() || size > kInputEventBytes) {
                r.fail();
                return false;
            }
            uint8_t data[kInputEventBytes] = {};
            r.readBytes(data, size);
            if (!r.ok()) return false;
            const uint32_t seq = first + i;
            if (seq < next_) {
                ++stats_.duplicates;
                continue;
            }
            if (seq >= next_ + kCapacity) continue;  // too far ahead (a broken client)
            Slot& slot = ring_[static_cast<size_t>(seq % kCapacity)];
            if (slot.present && slot.event.seq == seq) {
                ++stats_.duplicates;
                continue;
            }
            slot.present = true;
            InputEvent& e = slot.event;
            e = InputEvent{};
            e.seq = seq;
            e.time = covered - back;
            e.channel = channel;
            e.size = size;
            std::memcpy(e.data, data, size);
            if (e.time < lo || e.time > hi) {
                e.time = e.time < lo ? lo : hi;
                e.flags |= kInputEventClamped;
                ++stats_.clamped;
            }
            ++stats_.received;
        }
        advance();
        // The watermark: the packet's time, when everything it lists (and all before) is here.
        if (next_ >= first + count) {
            NetTime c = covered < lo ? lo : (covered > hi ? hi : covered);
            if (lastEventTime_ != kNoNetTime && c < lastEventTime_) c = lastEventTime_;
            if (watermark_ == kNoNetTime || c > watermark_) watermark_ = c;
            else ++stats_.stalePackets;
        }
        return true;
    }

    // Every input up to this time is here (or lost for good in a gap). kNoNetTime before the first packet.
    NetTime watermark() const { return watermark_; }
    // Every event before this number is here (the InputAck).
    uint32_t next() const { return next_; }
    bool started() const { return watermark_ != kNoNetTime; }
    const Stats& stats() const { return stats_; }
    const ClockRateCheck& clockRate() const { return clock_; }

    // A game channel's own rate (events per second, 0: no limit; burst: how many at once); otherwise the limits'.
    void setChannelRate(uint16_t channel, float perSecond, float burst) {
        if (channel >= kInputChannelEngine) return;
        Bucket& b = buckets_[channel & (kBuckets - 1)];
        b.custom = true;
        b.rate = perSecond;
        b.burst = burst;
    }
    // Refuses an event already handed out in takeNew (a validator said no): ranges and judges no longer see it.
    bool reject(uint32_t seq) {
        if (seq >= next_ || (next_ > kCapacity && seq < next_ - kCapacity)) return false;
        Slot& slot = ring_[static_cast<size_t>(seq % kCapacity)];
        if (!slot.present || slot.event.seq != seq || (slot.event.flags & kInputEventRejected)) return false;
        slot.event.flags |= kInputEventRejected;
        ++stats_.rejected;
        return true;
    }

    // Events that became complete since the last call to takeNew (in order): what game code reads every tick.
    // Valid until the next read().
    const std::vector<InputEvent>& takeNew() {
        fresh_.swap(freshOut_);
        fresh_.clear();
        return freshOut_;
    }
    // Every event still kept with a time in [from, to], in order (times only grow with the number).
    template <class F>
    void forEachInRange(NetTime from, NetTime to, F&& f) const {
        const uint32_t oldest = next_ > kCapacity ? next_ - kCapacity : 0;
        for (uint32_t s = oldest; s < next_; ++s) {
            const Slot& slot = ring_[static_cast<size_t>(s % kCapacity)];
            if (!slot.present || slot.event.seq != s) continue;
            if (slot.event.time > to) break;
            if (slot.event.time >= from && !(slot.event.flags & kInputEventRejected)) f(slot.event);
        }
    }

private:
    struct Slot {
        bool present = false;
        InputEvent event;
    };
    // Moves next_ over every event that is here; each one becomes "new" for game code.
    void advance() {
        for (;;) {
            Slot& slot = ring_[static_cast<size_t>(next_ % kCapacity)];
            if (!slot.present || slot.event.seq != next_) break;
            // times only grow: an event may not be earlier than the one before it
            if (lastEventTime_ != kNoNetTime && slot.event.time < lastEventTime_) slot.event.time = lastEventTime_;
            lastEventTime_ = slot.event.time;
            if (gapPending_) {
                slot.event.flags |= kInputEventAfterGap;
                gapPending_ = false;
            }
            ++next_;
            if (!withinRate(slot.event)) {
                slot.event.flags |= kInputEventRejected;
                ++stats_.rateLimited;
                continue;
            }
            fresh_.push_back(slot.event);
        }
    }
    // A token bucket per game channel on the events' times (a channel shares its bucket with channels 64 apart).
    struct Bucket {
        bool custom = false;
        float rate = 0.0f, burst = 0.0f;
        double tokens = -1.0;  // < 0: full
        NetTime last = 0;
    };
    static constexpr uint32_t kBuckets = 64;
    bool withinRate(const InputEvent& e) {
        if (e.channel >= kInputChannelEngine) return true;
        Bucket& b = buckets_[e.channel & (kBuckets - 1)];
        const float rate = b.custom ? b.rate : limits_.ratePerSecond;
        if (rate <= 0.0f) return true;
        const double burst = std::max(1.0, static_cast<double>(b.custom ? b.burst : limits_.rateBurst));
        if (b.tokens < 0.0) b.tokens = burst;
        else b.tokens = std::min(burst, b.tokens + static_cast<double>(e.time - b.last) * 1e-6 * rate);
        b.last = e.time;
        if (b.tokens < 1.0) return false;
        b.tokens -= 1.0;
        return true;
    }

    std::array<Slot, kCapacity> ring_{};
    uint32_t next_ = 0;  // every event before it is here
    bool gapPending_ = false;
    NetTime watermark_ = kNoNetTime;
    NetTime lastEventTime_ = kNoNetTime;
    std::vector<InputEvent> fresh_, freshOut_;
    Stats stats_;
    InputTimeLimits limits_;
    ClockRateCheck clock_;
    std::array<Bucket, kBuckets> buckets_{};
};

}  // namespace me
