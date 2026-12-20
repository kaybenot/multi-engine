#include "me/net/EnetTransport.h"

#include <algorithm>
#include <deque>
#include <mutex>
#include <unordered_map>

#include <enet/enet.h>

#include "me/core/Log.h"

namespace me {

namespace {

constexpr uint8_t kReliableChannel = 0;
constexpr uint8_t kUnreliableChannel = 1;
constexpr size_t kChannelCount = 2;

// enet_initialize / enet_deinitialize are process-wide; reference-count them.
std::mutex g_initMutex;
int g_initCount = 0;

bool acquireEnet() {
    std::lock_guard lock(g_initMutex);
    if (g_initCount == 0 && enet_initialize() != 0) return false;
    ++g_initCount;
    return true;
}

void releaseEnet() {
    std::lock_guard lock(g_initMutex);
    if (--g_initCount == 0) enet_deinitialize();
}

ENetPacket* makePacket(Channel channel, std::span<const uint8_t> data) {
    const enet_uint32 flags = channel == Channel::Reliable ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNRELIABLE_FRAGMENT;
    return enet_packet_create(data.data(), data.size(), flags);
}

NetEvent messageEvent(ConnectionId connection, const ENetEvent& ev) {
    NetEvent out;
    out.type = NetEvent::Type::Message;
    out.connection = connection;
    out.channel = ev.channelID == kReliableChannel ? Channel::Reliable : Channel::Unreliable;
    out.data.assign(ev.packet->data, ev.packet->data + ev.packet->dataLength);
    return out;
}

void configurePeer(ENetPeer* peer) {
    // Detect dead connections within a few seconds instead of ENet's default ~30 s.
    enet_peer_timeout(peer, 0, 3000, 8000);
}

// ---------------------------------------------------------------- server

class EnetServer final : public ITransport {
public:
    ~EnetServer() override {
        if (host_) {
            for (auto& [id, peer] : peers_) enet_peer_disconnect_now(peer, 0);
            enet_host_flush(host_);
            enet_host_destroy(host_);
        }
        releaseEnet();
    }

    bool open(const EnetServerSettings& settings, std::string* error) {
        ENetAddress address{};
        address.host = ENET_HOST_ANY;
        address.port = settings.port;
        if (!settings.bindAddress.empty() && enet_address_set_host_ip(&address, settings.bindAddress.c_str()) != 0) {
            if (error) *error = "invalid bind address " + settings.bindAddress;
            return false;
        }
        host_ = enet_host_create(&address, settings.maxClients, kChannelCount, 0, 0);
        if (!host_) {
            if (error) *error = "cannot listen on UDP port " + std::to_string(settings.port) + " (already in use?)";
            return false;
        }
        // ENet's defaults let one peer make the server hold 32 MB per message and 32 MB of unread data, and
        // take every slot from one address.
        host_->maximumPacketSize = std::max<size_t>(settings.maxMessageBytes, 1024);
        host_->maximumWaitingData = std::max<size_t>(settings.maxWaitingBytes, host_->maximumPacketSize);
        if (settings.maxConnectionsPerAddress > 0) host_->duplicatePeers = settings.maxConnectionsPerAddress;
        return true;
    }

    void send(ConnectionId connection, Channel channel, std::span<const uint8_t> data) override {
        auto it = peers_.find(connection);
        if (it == peers_.end()) return;
        enet_peer_send(it->second, channel == Channel::Reliable ? kReliableChannel : kUnreliableChannel, makePacket(channel, data));
    }

    void update() override {
        ENetEvent ev;
        while (enet_host_service(host_, &ev, 0) > 0) {
            switch (ev.type) {
                case ENET_EVENT_TYPE_CONNECT: {
                    ConnectionId id = nextId_++;
                    ev.peer->data = reinterpret_cast<void*>(static_cast<uintptr_t>(id));
                    configurePeer(ev.peer);
                    peers_[id] = ev.peer;
                    NetEvent out;
                    out.type = NetEvent::Type::Connected;
                    out.connection = id;
                    inbox_.push_back(std::move(out));
                    break;
                }
                case ENET_EVENT_TYPE_RECEIVE: {
                    ConnectionId id = idOf(ev.peer);
                    if (id) inbox_.push_back(messageEvent(id, ev));
                    enet_packet_destroy(ev.packet);
                    break;
                }
                case ENET_EVENT_TYPE_DISCONNECT: {
                    ConnectionId id = idOf(ev.peer);
                    ev.peer->data = nullptr;
                    if (id && peers_.erase(id)) {
                        NetEvent out;
                        out.type = NetEvent::Type::Disconnected;
                        out.connection = id;
                        inbox_.push_back(std::move(out));
                    }
                    break;
                }
                default: break;
            }
        }
    }

    bool poll(NetEvent& out) override {
        if (inbox_.empty()) return false;
        out = std::move(inbox_.front());
        inbox_.pop_front();
        return true;
    }

    void disconnect(ConnectionId connection) override {
        auto it = peers_.find(connection);
        if (it == peers_.end()) return;
        enet_peer_disconnect_later(it->second, 0);  // after queued (reliable) data, e.g. a kick reason
        it->second->data = nullptr;                 // ENet's own DISCONNECT for it (later) is ignored
        peers_.erase(it);
        // Like the in-memory network: the server gets a Disconnected for a connection it closed itself, so it
        // has one cleanup path (without it a refused connection kept its place and counted toward maxClients).
        NetEvent out;
        out.type = NetEvent::Type::Disconnected;
        out.connection = connection;
        inbox_.push_back(std::move(out));
    }

    void flush() override { enet_host_flush(host_); }

private:
    bool stats(ConnectionId connection, TransportStats& out) const override {
        auto it = peers_.find(connection);
        if (it == peers_.end()) return false;
        const ENetPeer* peer = it->second;
        out.roundTripMs = static_cast<float>(peer->roundTripTime);
        out.jitterMs = static_cast<float>(peer->roundTripTimeVariance);
        out.lossPercent = 100.0f * static_cast<float>(peer->packetLoss) / static_cast<float>(ENET_PEER_PACKET_LOSS_SCALE);
        return true;
    }

    static ConnectionId idOf(ENetPeer* peer) {
        return static_cast<ConnectionId>(reinterpret_cast<uintptr_t>(peer->data));
    }

    ENetHost* host_ = nullptr;
    ConnectionId nextId_ = 1;
    std::unordered_map<ConnectionId, ENetPeer*> peers_;
    std::deque<NetEvent> inbox_;
};

// ---------------------------------------------------------------- client

class EnetClient final : public ITransport {
public:
    ~EnetClient() override {
        if (host_) {
            if (peer_) {
                enet_peer_disconnect_now(peer_, 0);
                enet_host_flush(host_);
            }
            enet_host_destroy(host_);
        }
        releaseEnet();
    }

    bool open(const std::string& hostName, uint16_t port, std::string* error) {
        host_ = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
        if (!host_) {
            if (error) *error = "cannot create UDP socket";
            return false;
        }
        ENetAddress address{};
        address.port = port;
        if (enet_address_set_host(&address, hostName.c_str()) != 0) {
            if (error) *error = "unknown host " + hostName;
            return false;
        }
        peer_ = enet_host_connect(host_, &address, kChannelCount, 0);
        if (!peer_) {
            if (error) *error = "cannot connect to " + hostName;
            return false;
        }
        configurePeer(peer_);
        return true;
    }

    void send(ConnectionId, Channel channel, std::span<const uint8_t> data) override {
        if (!peer_ || !connected_) return;
        enet_peer_send(peer_, channel == Channel::Reliable ? kReliableChannel : kUnreliableChannel, makePacket(channel, data));
    }

    void update() override {
        ENetEvent ev;
        while (host_ && enet_host_service(host_, &ev, 0) > 0) {
            NetEvent out;
            out.connection = 1;
            switch (ev.type) {
                case ENET_EVENT_TYPE_CONNECT:
                    connected_ = true;
                    out.type = NetEvent::Type::Connected;
                    inbox_.push_back(std::move(out));
                    break;
                case ENET_EVENT_TYPE_RECEIVE:
                    inbox_.push_back(messageEvent(1, ev));
                    enet_packet_destroy(ev.packet);
                    break;
                case ENET_EVENT_TYPE_DISCONNECT:  // also: connection attempt failed / timed out
                    connected_ = false;
                    peer_ = nullptr;
                    out.type = NetEvent::Type::Disconnected;
                    inbox_.push_back(std::move(out));
                    break;
                default: break;
            }
        }
    }

    bool poll(NetEvent& out) override {
        if (inbox_.empty()) return false;
        out = std::move(inbox_.front());
        inbox_.pop_front();
        return true;
    }

    void disconnect(ConnectionId) override {
        if (peer_) enet_peer_disconnect_later(peer_, 0);
    }

    void flush() override {
        if (host_) enet_host_flush(host_);
    }

    bool stats(ConnectionId, TransportStats& out) const override {
        if (!host_ || !peer_ || !connected_) return false;
        out.roundTripMs = static_cast<float>(peer_->roundTripTime);
        out.jitterMs = static_cast<float>(peer_->roundTripTimeVariance);
        out.lossPercent = 100.0f * static_cast<float>(peer_->packetLoss) / static_cast<float>(ENET_PEER_PACKET_LOSS_SCALE);
        out.bytesIn = host_->totalReceivedData;
        out.bytesOut = host_->totalSentData;
        return true;
    }

private:
    ENetHost* host_ = nullptr;
    ENetPeer* peer_ = nullptr;
    bool connected_ = false;
    std::deque<NetEvent> inbox_;
};

}  // namespace

std::unique_ptr<ITransport> listenEnet(const EnetServerSettings& settings, std::string* error) {
    if (!acquireEnet()) {
        if (error) *error = "enet_initialize failed";
        return nullptr;
    }
    auto server = std::make_unique<EnetServer>();  // releases ENet in its destructor
    if (!server->open(settings, error)) return nullptr;
    return server;
}

std::unique_ptr<ITransport> connectEnet(const std::string& host, uint16_t port, std::string* error) {
    if (!acquireEnet()) {
        if (error) *error = "enet_initialize failed";
        return nullptr;
    }
    auto client = std::make_unique<EnetClient>();
    if (!client->open(host, port, error)) return nullptr;
    return client;
}

}  // namespace me
