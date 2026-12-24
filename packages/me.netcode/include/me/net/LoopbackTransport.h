#pragma once
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <queue>
#include <random>
#include <unordered_map>
#include <vector>

#include "me/net/Transport.h"

namespace me {

// Simulated network conditions (applied in both directions).
struct NetConditions {
    double latencyMs = 0.0;    // one-way
    double jitterMs = 0.0;     // +/- random on top of latency (can reorder unreliable packets)
    double lossPercent = 0.0;  // unreliable: dropped; reliable: delayed by a simulated resend
    double duplicatePercent = 0.0;  // unreliable: delivered twice (the copy a little later)
    double reorderPercent = 0.0;    // unreliable: held back by one more latency (arrives after later packets)
    // What the connection carries to the client (0: no limit): more waits in a queue like in a router's, up to 300 ms;
    // unreliable packets that would wait longer are dropped.
    double kilobytesPerSecond = 0.0;
};

// In-memory network: one server endpoint + any number of client endpoints, all in one
// process. It goes through exactly the same code paths as a real network (serialization,
// acks, loss handling), which is the whole point: what works in play mode works online.
//
// Time is driven explicitly with setTime() so tests and play mode are deterministic.
// The LoopbackNetwork must outlive every endpoint created from it.
//
// Thread-safe: the server and its clients may run on different threads (a local game whose server has
// its own thread, LocalServerLoop::Thread). One lock guards the whole network; it is never contended in
// the usual single-threaded use.
class LoopbackNetwork {
public:
    explicit LoopbackNetwork(uint64_t seed = 1);
    ~LoopbackNetwork();
    LoopbackNetwork(const LoopbackNetwork&) = delete;
    LoopbackNetwork& operator=(const LoopbackNetwork&) = delete;

    void setTime(double seconds) {
        std::lock_guard lock(mutex_);
        now_ = seconds;
    }
    double time() const {
        std::lock_guard lock(mutex_);
        return now_;
    }
    // Conditions of every link without its own (setLinkConditions).
    void setConditions(const NetConditions& c) {
        std::lock_guard lock(mutex_);
        conditions_ = c;
    }
    const NetConditions& conditions() const { return conditions_; }
    // One client's link (both directions): play mode's network simulator per client, scenario tests.
    void setLinkConditions(ConnectionId link, const NetConditions& c);
    void clearLinkConditions(ConnectionId link);
    const NetConditions& conditionsOf(ConnectionId link) const;

    ITransport& server();
    std::unique_ptr<ITransport> connect();

    struct Stats {
        uint64_t packetsSent = 0;
        uint64_t packetsDropped = 0;
        uint64_t packetsDuplicated = 0;
        uint64_t bytesToClients = 0;
        uint64_t bytesToServer = 0;
    };
    const Stats& stats() const { return stats_; }

private:
    class ServerEndpoint;
    class ClientEndpoint;
    friend class ServerEndpoint;
    friend class ClientEndpoint;

    struct InFlight {
        double deliverAt;
        uint64_t seq;
        ConnectionId link;
        bool toServer;
        NetEvent event;
    };
    struct Later {
        bool operator()(const InFlight& a, const InFlight& b) const {
            return a.deliverAt != b.deliverAt ? a.deliverAt > b.deliverAt : a.seq > b.seq;
        }
    };
    struct Link {
        ClientEndpoint* client = nullptr;
        bool open = true;
        double lastReliableToServer = 0.0;
        double lastReliableToClient = 0.0;
        uint64_t bytesToServer = 0, bytesToClient = 0;
        double busyUntil = 0.0;  // the queue to the client is empty then (NetConditions::kilobytesPerSecond)
        bool custom = false;  // conditions below instead of the network's
        NetConditions conditions;
    };
    bool linkStats(ConnectionId link, TransportStats& out) const;

    void transmit(ConnectionId link, bool toServer, Channel channel, std::span<const uint8_t> data);
    void transmitControl(ConnectionId link, bool toServer, NetEvent::Type type, double delay);
    void deliverDue();
    void closeFromClient(ConnectionId link);
    void closeFromServer(ConnectionId link);
    double randomDelay(const NetConditions& c);
    bool roll(double percent);

    mutable std::recursive_mutex mutex_;  // endpoints call back into the network while it holds it
    double now_ = 0.0;
    NetConditions conditions_;
    std::mt19937_64 rng_;
    uint64_t seq_ = 0;
    ConnectionId nextLink_ = 1;
    std::unordered_map<ConnectionId, Link> links_;
    std::priority_queue<InFlight, std::vector<InFlight>, Later> inFlight_;
    std::unique_ptr<ServerEndpoint> server_;
    Stats stats_;
};

}  // namespace me
