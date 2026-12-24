#include "me/net/LoopbackTransport.h"

#include <algorithm>

namespace me {

// ---------------------------------------------------------------- endpoints

class LoopbackNetwork::ServerEndpoint final : public ITransport {
public:
    explicit ServerEndpoint(LoopbackNetwork& net) : net_(net) {}

    void send(ConnectionId c, Channel ch, std::span<const uint8_t> data) override {
        net_.transmit(c, /*toServer*/ false, ch, data);
    }
    bool poll(NetEvent& out) override {
        std::lock_guard lock(net_.mutex_);
        net_.deliverDue();
        if (inbox_.empty()) return false;
        out = std::move(inbox_.front());
        inbox_.pop_front();
        return true;
    }
    void disconnect(ConnectionId c) override { net_.closeFromServer(c); }
    bool stats(ConnectionId c, TransportStats& out) const override {
        if (!net_.linkStats(c, out)) return false;
        std::swap(out.bytesIn, out.bytesOut);  // the server's side of the link
        return true;
    }

    std::deque<NetEvent> inbox_;

private:
    LoopbackNetwork& net_;
};

class LoopbackNetwork::ClientEndpoint final : public ITransport {
public:
    ClientEndpoint(LoopbackNetwork& net, ConnectionId link) : net_(net), link_(link) {}
    ~ClientEndpoint() override { net_.closeFromClient(link_); }

    void send(ConnectionId, Channel ch, std::span<const uint8_t> data) override {
        net_.transmit(link_, /*toServer*/ true, ch, data);
    }
    bool poll(NetEvent& out) override {
        std::lock_guard lock(net_.mutex_);
        net_.deliverDue();
        if (inbox_.empty()) return false;
        out = std::move(inbox_.front());
        inbox_.pop_front();
        return true;
    }
    void disconnect(ConnectionId) override { net_.closeFromClient(link_); }
    bool stats(ConnectionId, TransportStats& out) const override { return net_.linkStats(link_, out); }

    std::deque<NetEvent> inbox_;

private:
    LoopbackNetwork& net_;
    ConnectionId link_;
};

// ---------------------------------------------------------------- network

LoopbackNetwork::LoopbackNetwork(uint64_t seed) : rng_(seed), server_(std::make_unique<ServerEndpoint>(*this)) {}

LoopbackNetwork::~LoopbackNetwork() {
    std::lock_guard lock(mutex_);
    // Endpoints that are still alive must not call back into a dead network.
    for (auto& [id, link] : links_) link.client = nullptr;
}

ITransport& LoopbackNetwork::server() { return *server_; }

std::unique_ptr<ITransport> LoopbackNetwork::connect() {
    std::lock_guard lock(mutex_);
    ConnectionId id = nextLink_++;
    auto endpoint = std::make_unique<ClientEndpoint>(*this, id);
    Link link;
    link.client = endpoint.get();
    links_[id] = link;
    // Server learns about the connection after one trip, the client after a full round trip.
    double oneWay = conditions_.latencyMs / 1000.0;
    transmitControl(id, true, NetEvent::Type::Connected, oneWay);
    transmitControl(id, false, NetEvent::Type::Connected, oneWay * 2);
    return endpoint;
}

double LoopbackNetwork::randomDelay(const NetConditions& c) {
    std::uniform_real_distribution<double> jitter(-1.0, 1.0);
    double ms = c.latencyMs + c.jitterMs * jitter(rng_);
    return std::max(0.0, ms) / 1000.0;
}

void LoopbackNetwork::setLinkConditions(ConnectionId linkId, const NetConditions& c) {
    std::lock_guard lock(mutex_);
    auto it = links_.find(linkId);
    if (it == links_.end()) return;
    it->second.custom = true;
    it->second.conditions = c;
}

void LoopbackNetwork::clearLinkConditions(ConnectionId linkId) {
    std::lock_guard lock(mutex_);
    auto it = links_.find(linkId);
    if (it != links_.end()) it->second.custom = false;
}

const NetConditions& LoopbackNetwork::conditionsOf(ConnectionId linkId) const {
    std::lock_guard lock(mutex_);
    auto it = links_.find(linkId);
    return it != links_.end() && it->second.custom ? it->second.conditions : conditions_;
}

bool LoopbackNetwork::roll(double percent) {
    if (percent <= 0.0) return false;
    std::uniform_real_distribution<double> d(0.0, 100.0);
    return d(rng_) < percent;
}

void LoopbackNetwork::transmit(ConnectionId linkId, bool toServer, Channel channel, std::span<const uint8_t> data) {
    std::lock_guard lock(mutex_);
    auto it = links_.find(linkId);
    if (it == links_.end() || !it->second.open) return;
    Link& link = it->second;
    const NetConditions& cond = link.custom ? link.conditions : conditions_;

    ++stats_.packetsSent;
    (toServer ? stats_.bytesToServer : stats_.bytesToClients) += data.size();
    (toServer ? link.bytesToServer : link.bytesToClient) += data.size();

    double queued = 0.0;  // waiting for the bandwidth of the connection
    if (!toServer && cond.kilobytesPerSecond > 0.0) {
        constexpr double kQueueSeconds = 0.3;
        const double start = std::max(now_, link.busyUntil);
        if (channel == Channel::Unreliable && start - now_ > kQueueSeconds) {
            ++stats_.packetsDropped;
            return;
        }
        link.busyUntil = start + static_cast<double>(data.size()) / (cond.kilobytesPerSecond * 1024.0);
        queued = link.busyUntil - now_;
    }

    double deliverAt;
    if (channel == Channel::Unreliable) {
        if (roll(cond.lossPercent)) {
            ++stats_.packetsDropped;
            return;
        }
        deliverAt = now_ + queued + randomDelay(cond);  // independent delays => may reorder
        if (roll(cond.reorderPercent)) deliverAt += std::max(0.001, cond.latencyMs / 1000.0);
        if (roll(cond.duplicatePercent)) {
            NetEvent copy;
            copy.type = NetEvent::Type::Message;
            copy.connection = toServer ? linkId : 1;
            copy.channel = channel;
            copy.data.assign(data.begin(), data.end());
            ++stats_.packetsDuplicated;
            inFlight_.push(InFlight{now_ + queued + randomDelay(cond) + 0.001, seq_++, linkId, toServer, std::move(copy)});
        }
    } else {
        double t = now_ + queued + randomDelay(cond);
        // A "lost" reliable packet arrives later, after a simulated resend (~1 RTT + timeout); at most 64 resends
        // (100 % loss: the link is cut for a while, the packet comes once it is back... or after them).
        for (int resend = 0; resend < 64 && roll(cond.lossPercent); ++resend) t += 2.0 * cond.latencyMs / 1000.0 + 0.03;
        double& last = toServer ? link.lastReliableToServer : link.lastReliableToClient;
        deliverAt = std::max(t, last);  // reliable stays in order
        last = deliverAt;
    }

    NetEvent ev;
    ev.type = NetEvent::Type::Message;
    ev.connection = toServer ? linkId : 1;  // the client only ever sees "connection 1" (the server)
    ev.channel = channel;
    ev.data.assign(data.begin(), data.end());
    inFlight_.push(InFlight{deliverAt, seq_++, linkId, toServer, std::move(ev)});
}

bool LoopbackNetwork::linkStats(ConnectionId linkId, TransportStats& out) const {
    std::lock_guard lock(mutex_);
    auto it = links_.find(linkId);
    if (it == links_.end() || !it->second.open) return false;
    // the simulated conditions are what a real network would measure
    const NetConditions& c = it->second.custom ? it->second.conditions : conditions_;
    out.roundTripMs = static_cast<float>(c.latencyMs * 2.0);
    out.jitterMs = static_cast<float>(c.jitterMs);
    out.lossPercent = static_cast<float>(c.lossPercent);
    out.bytesIn = it->second.bytesToClient;
    out.bytesOut = it->second.bytesToServer;
    return true;
}

void LoopbackNetwork::transmitControl(ConnectionId linkId, bool toServer, NetEvent::Type type, double delay) {
    std::lock_guard lock(mutex_);
    auto it = links_.find(linkId);
    if (it == links_.end()) return;
    double& last = toServer ? it->second.lastReliableToServer : it->second.lastReliableToClient;
    double deliverAt = std::max(now_ + delay, last);
    last = deliverAt;
    NetEvent ev;
    ev.type = type;
    ev.connection = toServer ? linkId : 1;
    inFlight_.push(InFlight{deliverAt, seq_++, linkId, toServer, std::move(ev)});
}

void LoopbackNetwork::deliverDue() {
    std::lock_guard lock(mutex_);
    while (!inFlight_.empty() && inFlight_.top().deliverAt <= now_) {
        InFlight packet = std::move(const_cast<InFlight&>(inFlight_.top()));
        inFlight_.pop();
        auto it = links_.find(packet.link);
        if (it == links_.end()) continue;
        Link& link = it->second;
        if (packet.toServer) {
            if (!link.open && packet.event.type != NetEvent::Type::Disconnected) continue;
            bool last = packet.event.type == NetEvent::Type::Disconnected;
            server_->inbox_.push_back(std::move(packet.event));
            if (last) links_.erase(it);
        } else {
            if (link.client) link.client->inbox_.push_back(std::move(packet.event));
        }
    }
}

void LoopbackNetwork::closeFromClient(ConnectionId linkId) {
    std::lock_guard lock(mutex_);
    auto it = links_.find(linkId);
    if (it == links_.end() || !it->second.open) return;
    // Stop accepting new traffic; the server is told after the usual delay (in order).
    transmitControl(linkId, true, NetEvent::Type::Disconnected, conditionsOf(linkId).latencyMs / 1000.0);
    it->second.open = false;
    it->second.client = nullptr;
}

void LoopbackNetwork::closeFromServer(ConnectionId linkId) {
    std::lock_guard lock(mutex_);
    auto it = links_.find(linkId);
    if (it == links_.end()) return;
    if (it->second.client) {
        transmitControl(linkId, false, NetEvent::Type::Disconnected, conditionsOf(linkId).latencyMs / 1000.0);
    }
    it->second.open = false;
    // The server gets its own Disconnected right away, so it has a single cleanup path.
    NetEvent ev;
    ev.type = NetEvent::Type::Disconnected;
    ev.connection = linkId;
    server_->inbox_.push_back(std::move(ev));
}

}  // namespace me
