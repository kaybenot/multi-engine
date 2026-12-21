#pragma once
#include <memory>
#include <unordered_set>
#include <vector>

#include "me/net/Transport.h"

namespace me {

// A server transport made of two: a primary one that is always there (the in-memory network of a
// local game) and a second one that may come and go while the server runs (ENet: the local game opened
// to friends, host co-op). The server reads one transport and never knows which side a connection
// came from; the connection ids of the second transport get kRemoteBit so the two never clash.
//
// Detaching the second transport disconnects its connections: the server gets a Disconnected event
// for each of them on its next poll, like for any connection that went away. A connection the server
// closes itself (disconnect) gets one too, as from the in-memory network.
class JoinedTransport final : public ITransport {
public:
    static constexpr ConnectionId kRemoteBit = 0x80000000u;

    explicit JoinedTransport(ITransport& primary) : primary_(primary) {}
    ~JoinedTransport() override;
    JoinedTransport(const JoinedTransport&) = delete;
    JoinedTransport& operator=(const JoinedTransport&) = delete;

    // The second transport (a server transport: many connections, ids below kRemoteBit). Replaces the
    // one attached before (detach() first).
    void attach(std::unique_ptr<ITransport> second);
    // Disconnects every connection of the second transport, pushes their data out and destroys it.
    void detach();
    bool attached() const { return second_ != nullptr; }
    static bool isRemote(ConnectionId connection) { return (connection & kRemoteBit) != 0; }
    size_t remoteConnections() const { return remote_.size(); }

    // ITransport
    void send(ConnectionId connection, Channel channel, std::span<const uint8_t> data) override;
    bool poll(NetEvent& out) override;
    void disconnect(ConnectionId connection) override;
    void update() override;
    void flush() override;
    bool stats(ConnectionId connection, TransportStats& out) const override;
    bool reach(TransportReach& out) const override;  // the second transport's (in memory: nobody reaches it)

private:
    ITransport& primary_;
    std::unique_ptr<ITransport> second_;
    std::unordered_set<ConnectionId> remote_;  // open connections of the second transport (with kRemoteBit)
    std::vector<NetEvent> pending_;            // Disconnected events of a detached transport
};

}  // namespace me
