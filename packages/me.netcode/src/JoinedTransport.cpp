#include "me/net/JoinedTransport.h"

namespace me {

JoinedTransport::~JoinedTransport() { detach(); }

void JoinedTransport::attach(std::unique_ptr<ITransport> second) {
    detach();
    second_ = std::move(second);
}

void JoinedTransport::detach() {
    if (!second_) return;
    for (ConnectionId connection : remote_) {
        second_->disconnect(connection & ~kRemoteBit);
        NetEvent ev;
        ev.type = NetEvent::Type::Disconnected;
        ev.connection = connection;
        pending_.push_back(std::move(ev));
    }
    remote_.clear();
    second_->flush();  // a kick reason sent just before still goes out
    second_.reset();
}

void JoinedTransport::send(ConnectionId connection, Channel channel, std::span<const uint8_t> data) {
    if (!isRemote(connection)) primary_.send(connection, channel, data);
    else if (second_ && remote_.count(connection)) second_->send(connection & ~kRemoteBit, channel, data);
}

bool JoinedTransport::poll(NetEvent& out) {
    if (!pending_.empty()) {
        out = std::move(pending_.front());
        pending_.erase(pending_.begin());
        return true;
    }
    if (primary_.poll(out)) return true;
    while (second_ && second_->poll(out)) {
        if (out.connection & kRemoteBit) continue;  // ids that high never come from ENet; ignore rather than mix up
        out.connection |= kRemoteBit;
        if (out.type == NetEvent::Type::Connected) remote_.insert(out.connection);
        else if (out.type == NetEvent::Type::Disconnected && !remote_.erase(out.connection)) continue;  // reported already
        return true;
    }
    return false;
}

void JoinedTransport::disconnect(ConnectionId connection) {
    if (!isRemote(connection)) {
        primary_.disconnect(connection);
        return;
    }
    if (!second_ || !remote_.erase(connection)) return;
    second_->disconnect(connection & ~kRemoteBit);
    // Like the in-memory network: the server gets its own Disconnected, so it has a single cleanup path
    // (now, even if the second transport reports one later: that one is skipped in poll).
    NetEvent ev;
    ev.type = NetEvent::Type::Disconnected;
    ev.connection = connection;
    pending_.push_back(std::move(ev));
}

void JoinedTransport::update() {
    primary_.update();
    if (second_) second_->update();
}

void JoinedTransport::flush() {
    primary_.flush();
    if (second_) second_->flush();
}

bool JoinedTransport::stats(ConnectionId connection, TransportStats& out) const {
    if (!isRemote(connection)) return primary_.stats(connection, out);
    return second_ && remote_.count(connection) && second_->stats(connection & ~kRemoteBit, out);
}

bool JoinedTransport::reach(TransportReach& out) const { return second_ && second_->reach(out); }

}  // namespace me
