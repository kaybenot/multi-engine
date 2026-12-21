#include "me/net/EnetTransport.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>

#include <enet/enet.h>

#include "me/core/Log.h"
#include "me/net/SecureChannel.h"

namespace me {

namespace {

constexpr uint8_t kReliableChannel = 0;
constexpr uint8_t kUnreliableChannel = 1;
constexpr size_t kChannelCount = 2;

// Why the server closed a connection, in ENet's disconnect data (the client turns it into a reason).
constexpr enet_uint32 kCloseEncryptionRequired = 0x4D450001;  // the client sent plaintext to a server that encrypts
constexpr enet_uint32 kCloseEncryptionOff = 0x4D450002;       // the client wants encryption, the server does not
constexpr enet_uint32 kCloseHandshake = 0x4D450003;           // a broken or late key exchange
constexpr double kHandshakeSeconds = 5.0;                     // the key exchange must be done by then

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

double clockSeconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

uint8_t enetChannel(Channel channel) { return channel == Channel::Reliable ? kReliableChannel : kUnreliableChannel; }

ENetPacket* makePacket(Channel channel, std::span<const uint8_t> data) {
    const enet_uint32 flags = channel == Channel::Reliable ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNRELIABLE_FRAGMENT;
    return enet_packet_create(data.data(), data.size(), flags);
}

// Sends `data` on a channel, sealed when the connection is encrypted.
void sendOn(ENetPeer* peer, SecureChannel* secure, Channel channel, std::span<const uint8_t> data) {
    if (secure) {
        const std::vector<uint8_t> sealed = secure->seal(enetChannel(channel), data);
        if (!sealed.empty()) enet_peer_send(peer, enetChannel(channel), makePacket(channel, sealed));
        return;
    }
    enet_peer_send(peer, enetChannel(channel), makePacket(channel, data));
}

// A received packet as a Message event: opened when the connection is encrypted. False: dropped (forged, damaged, replayed).
bool messageEvent(ConnectionId connection, const ENetEvent& ev, SecureChannel* secure, NetEvent& out) {
    out.type = NetEvent::Type::Message;
    out.connection = connection;
    out.channel = ev.channelID == kReliableChannel ? Channel::Reliable : Channel::Unreliable;
    const std::span<const uint8_t> bytes(ev.packet->data, ev.packet->dataLength);
    if (secure) return secure->open(ev.channelID, ev.channelID == kReliableChannel, bytes, out.data);
    out.data.assign(bytes.begin(), bytes.end());
    return true;
}

void configurePeer(ENetPeer* peer) {
    // Detect dead connections within a few seconds instead of ENet's default ~30 s.
    enet_peer_timeout(peer, 0, 3000, 8000);
}

std::string closeReason(enet_uint32 code) {
    switch (code) {
        case kCloseEncryptionRequired: return "the server accepts only encrypted connections (Project Settings > Network > Security)";
        case kCloseEncryptionOff: return "the server does not encrypt connections and this client requires it (Project Settings > Network > Security)";
        case kCloseHandshake: return "the encrypted handshake failed";
        default: return {};
    }
}

// ---------------------------------------------------------------- server

class EnetServer final : public ITransport {
public:
    ~EnetServer() override {
        if (host_) {
            for (auto& [id, peer] : peers_) enet_peer_disconnect_now(peer.peer, 0);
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
        encrypt_ = settings.encrypt;
        if (encrypt_) {
            if (settings.identitySeed) identity_ = IdentityKey::fromSeed(*settings.identitySeed);
            else if (!IdentityKey::generate(identity_)) {
                if (error) *error = "no secure random numbers for the server's key";
                return false;
            }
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

    const PublicKey* identity() const { return encrypt_ ? &identity_.publicKey : nullptr; }

    void send(ConnectionId connection, Channel channel, std::span<const uint8_t> data) override {
        auto it = peers_.find(connection);
        if (it == peers_.end() || !it->second.announced) return;
        sendOn(it->second.peer, it->second.secure.get(), channel, data);
    }

    void update() override {
        ENetEvent ev;
        while (enet_host_service(host_, &ev, 0) > 0) {
            switch (ev.type) {
                case ENET_EVENT_TYPE_CONNECT: {
                    ConnectionId id = nextId_++;
                    ev.peer->data = reinterpret_cast<void*>(static_cast<uintptr_t>(id));
                    configurePeer(ev.peer);
                    Peer& p = peers_[id];
                    p.peer = ev.peer;
                    p.since = clockSeconds();
                    if (encrypt_) p.secure = std::make_unique<SecureChannel>();
                    else announce(id, p);  // without encryption the connection is there at once
                    break;
                }
                case ENET_EVENT_TYPE_RECEIVE: {
                    ConnectionId id = idOf(ev.peer);
                    auto it = id ? peers_.find(id) : peers_.end();
                    if (it != peers_.end()) receive(id, it->second, ev);
                    enet_packet_destroy(ev.packet);
                    break;
                }
                case ENET_EVENT_TYPE_DISCONNECT: {
                    ConnectionId id = idOf(ev.peer);
                    ev.peer->data = nullptr;
                    auto it = id ? peers_.find(id) : peers_.end();
                    if (it != peers_.end()) {
                        const bool announced = it->second.announced;
                        peers_.erase(it);
                        if (announced) {  // one the server never saw needs no event
                            NetEvent out;
                            out.type = NetEvent::Type::Disconnected;
                            out.connection = id;
                            inbox_.push_back(std::move(out));
                        }
                    }
                    break;
                }
                default: break;
            }
        }
        if (encrypt_) expireHandshakes();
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
        const bool announced = it->second.announced;
        enet_peer_disconnect_later(it->second.peer, 0);  // after queued (reliable) data, e.g. a kick reason
        it->second.peer->data = nullptr;                 // ENet's own DISCONNECT for it (later) is ignored
        peers_.erase(it);
        if (!announced) return;
        // Like the in-memory network: the server gets a Disconnected for a connection it closed itself, so it
        // has one cleanup path (without it a refused connection kept its place and counted toward maxClients).
        NetEvent out;
        out.type = NetEvent::Type::Disconnected;
        out.connection = connection;
        inbox_.push_back(std::move(out));
    }

    void flush() override { enet_host_flush(host_); }

private:
    struct Peer {
        ENetPeer* peer = nullptr;
        std::unique_ptr<SecureChannel> secure;  // encrypted connections
        bool announced = false;                 // Connected was reported (after the key exchange)
        bool received = false;                  // a packet came (without encryption: the first is checked)
        double since = 0.0;
    };

    void announce(ConnectionId id, Peer& p) {
        p.announced = true;
        NetEvent out;
        out.type = NetEvent::Type::Connected;
        out.connection = id;
        inbox_.push_back(std::move(out));
    }

    void refuse(ConnectionId id, Peer& p, enet_uint32 code) {
        enet_peer_disconnect(p.peer, code);
        p.peer->data = nullptr;
        peers_.erase(id);  // never announced: the server does not know it
    }

    void receive(ConnectionId id, Peer& p, const ENetEvent& ev) {
        const std::span<const uint8_t> bytes(ev.packet->data, ev.packet->dataLength);
        if (!p.announced) {
            if (!encrypt_) return;
            // The first packet of an encrypted connection is the client's half of the key exchange.
            if (ev.channelID != kReliableChannel || bytes.empty() || bytes[0] != SecureChannel::kClientHello) {
                refuse(id, p, kCloseEncryptionRequired);
                return;
            }
            const std::vector<uint8_t> answer = p.secure->acceptClientHello(bytes, identity_);
            if (answer.empty()) {
                refuse(id, p, kCloseHandshake);
                return;
            }
            enet_peer_send(p.peer, kReliableChannel, makePacket(Channel::Reliable, answer));
            announce(id, p);
            return;
        }
        if (!encrypt_ && !p.received) {
            p.received = true;
            if (!bytes.empty() && bytes[0] == SecureChannel::kClientHello) {
                // A client that wants encryption: it learns why it cannot play here; the server sees it leave.
                enet_peer_disconnect(p.peer, kCloseEncryptionOff);
                p.peer->data = nullptr;
                peers_.erase(id);
                NetEvent out;
                out.type = NetEvent::Type::Disconnected;
                out.connection = id;
                inbox_.push_back(std::move(out));
                return;
            }
        }
        NetEvent out;
        if (messageEvent(id, ev, p.secure.get(), out)) inbox_.push_back(std::move(out));
    }

    void expireHandshakes() {
        const double now = clockSeconds();
        std::vector<ConnectionId> late;
        for (const auto& [id, p] : peers_)
            if (!p.announced && now - p.since > kHandshakeSeconds) late.push_back(id);
        for (ConnectionId id : late) refuse(id, peers_[id], kCloseHandshake);
    }

    static ConnectionId idOf(ENetPeer* peer) {
        return static_cast<ConnectionId>(reinterpret_cast<uintptr_t>(peer->data));
    }

    bool stats(ConnectionId connection, TransportStats& out) const override {
        auto it = peers_.find(connection);
        if (it == peers_.end()) return false;
        const ENetPeer* peer = it->second.peer;
        out.roundTripMs = static_cast<float>(peer->roundTripTime);
        out.jitterMs = static_cast<float>(peer->roundTripTimeVariance);
        out.lossPercent = 100.0f * static_cast<float>(peer->packetLoss) / static_cast<float>(ENET_PEER_PACKET_LOSS_SCALE);
        return true;
    }

    ENetHost* host_ = nullptr;
    bool encrypt_ = true;
    IdentityKey identity_;
    ConnectionId nextId_ = 1;
    std::unordered_map<ConnectionId, Peer> peers_;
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

    bool open(const std::string& hostName, uint16_t port, const EnetClientSettings& settings, std::string* error) {
        encrypt_ = settings.encrypt;
        if (settings.serverKey) {
            pinned_ = *settings.serverKey;
            hasPinned_ = true;
        }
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
        sendOn(peer_, secure_.get(), channel, data);
    }

    void update() override {
        ENetEvent ev;
        while (host_ && enet_host_service(host_, &ev, 0) > 0) {
            switch (ev.type) {
                case ENET_EVENT_TYPE_CONNECT:
                    if (!encrypt_) {
                        connected();
                        break;
                    }
                    secure_ = std::make_unique<SecureChannel>();
                    if (const std::vector<uint8_t> hello = secure_->clientHello(); !hello.empty()) {
                        enet_peer_send(peer_, kReliableChannel, makePacket(Channel::Reliable, hello));
                    } else {
                        fail("no secure random numbers for the encrypted handshake");
                    }
                    break;
                case ENET_EVENT_TYPE_RECEIVE:
                    receive(ev);
                    enet_packet_destroy(ev.packet);
                    break;
                case ENET_EVENT_TYPE_DISCONNECT: {  // also: connection attempt failed / timed out
                    std::string reason = closeReason(ev.data);
                    if (!reason.empty()) logError("disconnected: {}", reason);
                    lost(std::move(reason));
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
    void connected() {
        connected_ = true;
        NetEvent out;
        out.type = NetEvent::Type::Connected;
        out.connection = 1;
        inbox_.push_back(std::move(out));
    }

    // The connection is gone (reason: for people, may be empty).
    void lost(std::string reason) {
        connected_ = false;
        peer_ = nullptr;
        secure_.reset();
        NetEvent out;
        out.type = NetEvent::Type::Disconnected;
        out.connection = 1;
        out.data.assign(reason.begin(), reason.end());
        inbox_.push_back(std::move(out));
    }

    void fail(const std::string& reason) {
        logError("connection refused: {}", reason);
        if (peer_) enet_peer_disconnect_now(peer_, 0);  // no DISCONNECT event follows a disconnect_now
        lost(reason);
    }

    void receive(const ENetEvent& ev) {
        const std::span<const uint8_t> bytes(ev.packet->data, ev.packet->dataLength);
        if (encrypt_ && !connected_) {
            if (!secure_ || ev.channelID != kReliableChannel || bytes.empty() || bytes[0] != SecureChannel::kServerHello) {
                fail("the server does not encrypt connections and this client requires it (Project Settings > Network > Security)");
                return;
            }
            std::string error;
            const SecureChannel::Verified verified = secure_->acceptServerHello(bytes, hasPinned_ ? &pinned_ : nullptr, &error);
            if (verified == SecureChannel::Verified::Failed) {
                fail(error);
                return;
            }
            if (verified == SecureChannel::Verified::NotChecked)
                logInfo("encrypted connection; the server's key {} was not checked (no key given)", toHex(secure_->serverIdentity()));
            connected();
            return;
        }
        if (!connected_) return;
        NetEvent out;
        out.connection = 1;
        if (messageEvent(1, ev, secure_.get(), out)) inbox_.push_back(std::move(out));
    }

    ENetHost* host_ = nullptr;
    ENetPeer* peer_ = nullptr;
    bool connected_ = false;
    bool encrypt_ = true;
    bool hasPinned_ = false;
    PublicKey pinned_{};
    std::unique_ptr<SecureChannel> secure_;
    std::deque<NetEvent> inbox_;
};

// ---------------------------------------------------------------- with a port mapping

class MappedTransport final : public ITransport {
public:
    MappedTransport(std::unique_ptr<ITransport> inner, PortMappingOptions options)
        : inner_(std::move(inner)), port_(options.port), mapping_(std::make_unique<PortMapping>(std::move(options))) {}
    ~MappedTransport() override {
        mapping_.reset();  // removes the mapping first (the router forgets this machine)
        inner_.reset();
    }
    void send(ConnectionId c, Channel ch, std::span<const uint8_t> data) override { inner_->send(c, ch, data); }
    bool poll(NetEvent& out) override { return inner_->poll(out); }
    void disconnect(ConnectionId c) override { inner_->disconnect(c); }
    void update() override {
        inner_->update();
        if (!reported_ && mapping_->done()) {
            reported_ = true;
            const PortMappingResult r = mapping_->result();
            if (r.ok)
                logInfo("port mapping ({}): friends can join at {}:{}", r.method, r.externalAddress.empty() ? "<this router's address>" : r.externalAddress,
                        r.externalPort);
            else
                logWarn("port mapping failed, friends outside this network need port {} forwarded (UDP): {}", port_, r.error);
        }
    }
    void flush() override { inner_->flush(); }
    bool stats(ConnectionId c, TransportStats& out) const override { return inner_->stats(c, out); }

private:
    std::unique_ptr<ITransport> inner_;
    uint16_t port_ = 0;
    std::unique_ptr<PortMapping> mapping_;
    bool reported_ = false;
};

}  // namespace

std::unique_ptr<ITransport> withPortMapping(std::unique_ptr<ITransport> transport, PortMappingOptions options) {
    if (!transport) return nullptr;
    return std::make_unique<MappedTransport>(std::move(transport), std::move(options));
}

std::unique_ptr<ITransport> listenEnet(const EnetServerSettings& settings, std::string* error, PublicKey* identity) {
    if (!acquireEnet()) {
        if (error) *error = "enet_initialize failed";
        return nullptr;
    }
    auto server = std::make_unique<EnetServer>();  // releases ENet in its destructor
    if (!server->open(settings, error)) return nullptr;
    if (identity) {
        if (const PublicKey* key = server->identity()) *identity = *key;
        else identity->fill(0);
    }
    return server;
}

std::unique_ptr<ITransport> connectEnet(const std::string& host, uint16_t port, std::string* error) {
    return connectEnet(host, port, EnetClientSettings{}, error);
}

std::unique_ptr<ITransport> connectEnet(const std::string& host, uint16_t port, const EnetClientSettings& settings, std::string* error) {
    if (!acquireEnet()) {
        if (error) *error = "enet_initialize failed";
        return nullptr;
    }
    auto client = std::make_unique<EnetClient>();
    if (!client->open(host, port, settings, error)) return nullptr;
    return client;
}

}  // namespace me
