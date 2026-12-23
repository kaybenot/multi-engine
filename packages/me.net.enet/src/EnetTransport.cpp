#include "me/net/EnetTransport.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>

#include <enet6/enet.h>

#include "Sockets.h"

#include "me/core/Log.h"
#include "me/net/Rendezvous.h"
#include "me/net/SecureChannel.h"
#include "me/netcode/NetworkSettings.h"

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

// ENet drops unreliable packets on purpose while round trips are longer than usual. They vary with the frames of both
// programs, so on a healthy connection that lost up to a fifth of them. Snapshots have a budget of their own:
// everything handed over is sent. Only for a connected peer: the handshake compares these values on both sides.
void sendEverything(ENetPeer* peer) {
    peer->packetThrottleDeceleration = 0;
    peer->packetThrottle = ENET_PEER_PACKET_THROTTLE_SCALE;
}

std::string closeReason(enet_uint32 code) {
    switch (code) {
        case kCloseEncryptionRequired: return "the server accepts only encrypted connections (Project Settings > Network > Security)";
        case kCloseEncryptionOff: return "the server does not encrypt connections and this client requires it (Project Settings > Network > Security)";
        case kCloseHandshake: return "the encrypted handshake failed";
        default: return {};
    }
}

// ---------------------------------------------------------------- the rendezvous protocol on the game's socket

namespace rv = rendezvous;

// ENet's addresses and ours. A dual-stack socket (ENET_ADDRESS_TYPE_ANY) speaks IPv6 only, IPv4 as ::ffff:a.b.c.d.
rv::Endpoint endpointOf(const ENetAddress& a) {
    if (a.type == ENET_ADDRESS_TYPE_IPV4)
        return rv::Endpoint::v4(uint32_t{a.host.v4[0]} << 24 | uint32_t{a.host.v4[1]} << 16 | uint32_t{a.host.v4[2]} << 8 | a.host.v4[3], a.port);
    rv::Endpoint e;
    for (size_t i = 0; i < 8; ++i) {
        e.ip[i * 2] = static_cast<uint8_t>(a.host.v6[i] >> 8);
        e.ip[i * 2 + 1] = static_cast<uint8_t>(a.host.v6[i]);
    }
    e.port = a.port;
    return e;
}

ENetAddress enetAddress(const rv::Endpoint& e, bool v6Socket) {
    ENetAddress a{};
    a.type = v6Socket ? ENET_ADDRESS_TYPE_IPV6 : ENET_ADDRESS_TYPE_IPV4;
    a.port = e.port;
    if (v6Socket) {
        for (size_t i = 0; i < 8; ++i) a.host.v6[i] = static_cast<enet_uint16>(e.ip[i * 2] << 8 | e.ip[i * 2 + 1]);
    } else {
        std::copy(e.ip.begin() + 12, e.ip.end(), a.host.v4);
    }
    return a;
}

// An ENet host and the kind of its socket.
struct GameSocket {
    ENetHost* host = nullptr;
    bool v6 = false;  // IPv6, and IPv4 too when it is bound to every interface

    // address "" (and "0.0.0.0", "::", "*"): every interface, IPv4 and IPv6 on one socket, or IPv4 alone on a machine
    // without IPv6. Port 0: any free one.
    bool open(const std::string& address, uint16_t port, size_t peers) {
        rv::Endpoint e;
        e.port = port;
        if (!sockets::isEveryInterface(address)) return sockets::parseAddress(address, e) && create(e, !e.isV4(), false, peers);
        return create(e, true, true, peers) || create(rv::Endpoint::v4(0, port), false, false, peers);
    }
    bool canSendTo(const rv::Endpoint& to) const { return v6 || to.isV4(); }
    void send(const rv::Endpoint& to, const rv::Message& m) const {
        if (!canSendTo(to)) return;
        const std::vector<uint8_t> bytes = rv::encode(m);
        const ENetAddress address = enetAddress(to, v6);
        ENetBuffer buffer;
        buffer.data = const_cast<uint8_t*>(bytes.data());
        buffer.dataLength = bytes.size();
        enet_socket_send(host->socket, &address, &buffer, 1);
    }
    ENetPeer* connect(const rv::Endpoint& to) const {
        if (!canSendTo(to)) return nullptr;
        const ENetAddress address = enetAddress(to, v6);
        ENetPeer* peer = enet_host_connect(host, &address, kChannelCount, 0);
        if (peer) configurePeer(peer);
        return peer;
    }
    uint16_t port() const {
        ENetAddress bound{};
        return enet_socket_get_address(host->socket, &bound) == 0 ? bound.port : 0;
    }

private:
    bool create(const rv::Endpoint& e, bool ipv6, bool both, size_t peers) {
        const ENetAddress address = enetAddress(e, ipv6);
        host = enet_host_create(both ? ENET_ADDRESS_TYPE_ANY : address.type, &address, peers, kChannelCount, 0, 0);
        v6 = ipv6;
        return host != nullptr;
    }
};

// Packets of the rendezvous protocol arrive on the ENet socket (the router's mapping the service saw must be the
// game's). ENet hands every datagram to its intercept callback first; the callback has no user pointer, so the
// object that services the host sets itself here for the time of enet_host_service.
class RawHandler {
public:
    virtual ~RawHandler() = default;
    virtual void onRaw(const rv::Endpoint& from, std::span<const uint8_t> packet) = 0;
    virtual bool acceptsConnection(const rv::Endpoint&) { return true; }  // a new connection asks for a place
};
thread_local RawHandler* t_raw = nullptr;

int ENET_CALLBACK interceptRaw(ENetHost* host, ENetEvent*) {
    const std::span<const uint8_t> packet(host->receivedData, host->receivedDataLength);
    if (!t_raw) return 0;
    const rv::Endpoint from = endpointOf(host->receivedAddress);
    if (rv::isProtocolPacket(packet)) {
        t_raw->onRaw(from, packet);
        return 1;
    }
    // ENet's own: a packet without a peer id is a connection request
    const bool connects = packet.size() >= 2 && ((packet[0] << 8 | packet[1]) & ENET_PROTOCOL_MAXIMUM_PEER_ID) == ENET_PROTOCOL_MAXIMUM_PEER_ID;
    return connects && !t_raw->acceptsConnection(from) ? 1 : 0;
}

struct RawScope {
    RawHandler* previous;
    explicit RawScope(RawHandler* handler) : previous(t_raw) { t_raw = handler; }
    ~RawScope() { t_raw = previous; }
};

// The addresses of a rendezvous service "host[:port]", at most one of each IP version: both are used, so the service
// sees the host's IPv4 and IPv6 address. Empty: the name is unknown.
std::vector<rv::Endpoint> resolveService(const std::string& text, const GameSocket& socket, std::string* error) {
    std::string name;
    uint16_t port = rv::kDefaultPort;
    parseHostPort(text, name, port);
    std::vector<rv::Endpoint> out;
    for (const rv::Endpoint& e : sockets::resolve(name, port))
        if (socket.canSendTo(e) && std::none_of(out.begin(), out.end(), [&](const rv::Endpoint& o) { return o.isV4() == e.isV4(); })) out.push_back(e);
    if (out.empty() && error) *error = "unknown rendezvous service " + text;
    return out;
}

bool contains(const std::vector<rv::Endpoint>& list, const rv::Endpoint& e) { return std::find(list.begin(), list.end(), e) != list.end(); }
void addCandidate(std::vector<rv::Endpoint>& list, const rv::Endpoint& e) {
    if (e.valid() && list.size() < 8 && !contains(list, e)) list.push_back(e);
}

// This machine's own addresses with the game's port: what a friend on the same network uses, and for IPv6, which has
// no NAT, usually a friend anywhere. Asked for again now and then: systems change their IPv6 address every day or so.
void setLocalAddresses(rv::Addresses& out, const GameSocket& socket, const std::vector<rv::Endpoint>& services) {
    static const rv::Endpoint kSomewhere4 = rv::Endpoint::v4(0xC0000201, 9);  // 192.0.2.1 and 2001:db8::1 (documentation addresses):
    static const rv::Endpoint kSomewhere6 = [] {                             // only the route is looked up, nothing is sent
        rv::Endpoint e;
        e.ip = {0x20, 0x01, 0x0D, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
        e.port = 9;
        return e;
    }();
    const auto local = [&](bool v4) {
        rv::Endpoint to = v4 ? kSomewhere4 : kSomewhere6;
        for (const rv::Endpoint& s : services)
            if (s.isV4() == v4) to = s;
        if (!socket.canSendTo(to)) return rv::Endpoint{};
        rv::Endpoint e = sockets::localAddressToward(to);
        if (e != rv::Endpoint{}) e.port = socket.port();
        return e;
    };
    out.local4 = local(true);
    out.local6 = local(false);
}

// The host's side: keeps the game registered (which also keeps the router's mapping open), punches toward every
// guest the service introduces and binds the relay ports it offers.
class RendezvousHost final : public RawHandler {
public:
    bool start(const GameSocket& socket, const std::string& service, bool relay, const PublicKey* identity, std::string* error) {
        socket_ = socket;
        services_ = resolveService(service, socket, error);
        if (services_.empty()) return false;
        if (!secureRandom(token_)) {
            if (error) *error = "no secure random numbers";
            return false;
        }
        serviceText_ = service;
        relay_ = relay;
        if (identity) identity_ = *identity;
        started_ = clockSeconds();
        return true;
    }

    ~RendezvousHost() override {
        rv::Message bye;
        bye.type = rv::Type::Unregister;
        bye.token = token_;
        for (const rv::Endpoint& service : services_) socket_.send(service, bye);  // or the code stays taken until the service's timeout
    }

    void update() {
        const double now = clockSeconds();
        if (now >= nextRegister_) {
            rv::Message m;
            m.type = rv::Type::Register;
            m.code = code_;
            m.token = token_;
            setLocalAddresses(m.addresses, socket_, services_);
            m.addresses.mapped = mapped_;
            m.identity = identity_;
            m.flags = relay_ ? rv::kFlagRelay : 0;
            for (const rv::Endpoint& service : services_) socket_.send(service, m);
            nextRegister_ = now + (code_.empty() ? 1.0 : 10.0);  // registered: a refresh well inside the service's timeout
        }
        if (code_.empty() && !warned_ && now - started_ > 5.0) {
            warned_ = true;
            logWarn("rendezvous: no answer from {} yet (friends cannot join with a code until it answers)", serviceText_);
        }
        for (Punch& p : punches_) {
            if (now > p.until || now < p.next) continue;
            p.next = now + 0.1;
            rv::Message m;
            m.type = rv::Type::Punch;
            m.nonce = p.nonce;
            for (const rv::Endpoint& to : p.targets) socket_.send(to, m);
        }
        std::erase_if(punches_, [&](const Punch& p) { return now > p.until + 10.0; });  // PunchAcks a little longer
        for (Bind& b : binds_) {
            if (b.bound || now > b.until || now < b.next) continue;
            b.next = now + 0.25;
            rv::Message m;
            m.type = rv::Type::RelayBind;
            m.token = b.token;
            m.flags = rv::kFlagHost;
            socket_.send(b.relay, m);
        }
        std::erase_if(binds_, [&](const Bind& b) { return !b.bound && now > b.until; });
    }

    // The address the router forwards to this game (port mapping): friends may reach it when the router gives every
    // destination another port (symmetric NAT).
    void setMapped(const rv::Endpoint& mapped) {
        if (mapped == mapped_) return;
        mapped_ = mapped;
        nextRegister_ = 0.0;
    }

    bool isRelay(const rv::Endpoint& from) const {
        return std::any_of(binds_.begin(), binds_.end(), [&](const Bind& b) { return b.relay == from; });
    }

    void onRaw(const rv::Endpoint& from, std::span<const uint8_t> packet) override {
        rv::Message m;
        if (!rv::decode(packet, m)) return;
        const double now = clockSeconds();
        const bool fromService = contains(services_, from);
        switch (m.type) {
            case rv::Type::Registered:
                if (!fromService) return;
                if (m.token != token_) return;
                for (const rv::Endpoint& seen : {m.addresses.public4, m.addresses.public6}) {
                    if (!seen.valid()) continue;
                    if (code_ != m.code || !contains(public_.candidates(), seen))
                        logInfo("rendezvous: friends can join with the code {} (this game is {} on the internet{})", m.code, rv::toString(seen),
                                m.flags & rv::kFlagRelay ? ", relay available" : "");
                    public_.setPublic(seen);
                }
                code_ = m.code;
                break;
            case rv::Type::Introduce:
                if (!fromService) return;
                {
                    // once per IP version the guest asks over, and again while it looks for a path
                    auto p = std::find_if(punches_.begin(), punches_.end(), [&](const Punch& o) { return o.nonce == m.nonce; });
                    if (p == punches_.end()) p = punches_.insert(punches_.end(), Punch{m.nonce, {}, 0.0, now});
                    for (const rv::Endpoint& e : m.addresses.candidates()) addCandidate(p->targets, e);
                    p->until = now + 3.0;
                }
                break;
            case rv::Type::Punch:
                for (const Punch& p : punches_)
                    if (p.nonce == m.nonce) {
                        rv::Message ack;
                        ack.type = rv::Type::PunchAck;
                        ack.nonce = m.nonce;
                        socket_.send(from, ack);
                        return;
                    }
                break;
            case rv::Type::RelayOffer:
                if (!fromService || !relay_) return;
                for (const Bind& b : binds_)
                    if (b.token == m.token) return;
                binds_.push_back({m.token, {from.ip, m.relayPort}, now + 5.0, now, false});
                break;
            case rv::Type::RelayBound:
                for (Bind& b : binds_)
                    if (b.token == m.token && b.relay == from) b.bound = true;
                break;
            case rv::Type::Error:
                if (!fromService) return;
                if (m.error == rv::Error::BadToken) {  // the service gave the code to another game: start over
                    code_.clear();
                    if (!secureRandom(token_)) return;
                }
                logWarn("rendezvous: {}", rv::errorText(m.error));
                break;
            default: break;
        }
    }

    const std::string& code() const { return code_; }
    rv::Endpoint publicAddress() const { return public_.public4.valid() ? public_.public4 : public_.public6; }

private:
    struct Punch {
        uint64_t nonce = 0;
        std::vector<rv::Endpoint> targets;
        double until = 0.0, next = 0.0;
    };
    struct Bind {
        rv::Token token{};
        rv::Endpoint relay;
        double until = 0.0, next = 0.0;
        bool bound = false;
    };

    GameSocket socket_;
    std::vector<rv::Endpoint> services_;  // the service over IPv4 and IPv6
    rv::Endpoint mapped_;
    rv::Addresses public_;  // public4, public6
    std::string serviceText_;
    bool relay_ = true;
    std::array<uint8_t, 32> identity_{};
    std::string code_;
    rv::Token token_{};
    double nextRegister_ = 0.0, started_ = 0.0;
    bool warned_ = false;
    std::vector<Punch> punches_;
    std::vector<Bind> binds_;
};

// ---------------------------------------------------------------- server

class EnetServer final : public ITransport, private RawHandler {
public:
    ~EnetServer() override {
        rendezvous_.reset();  // the service forgets the code (before the socket closes)
        if (host_) {
            for (auto& [id, peer] : peers_) enet_peer_disconnect_now(peer.peer, 0);
            enet_host_flush(host_);
            enet_host_destroy(host_);
        }
        releaseEnet();
    }

    bool open(const EnetServerSettings& settings, std::string* error) {
        rv::Endpoint bind;
        if (!sockets::isEveryInterface(settings.bindAddress) && !sockets::parseAddress(settings.bindAddress, bind)) {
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
        size_t peers = std::max<uint32_t>(1, settings.maxClients);
        if (peers > ENET_PROTOCOL_MAXIMUM_PEER_ID) {  // a connection has a 12-bit number in ENet's packets
            peers = ENET_PROTOCOL_MAXIMUM_PEER_ID;
            if (settings.maxClients != UINT32_MAX)
                logWarn("UDP port {}: {} connections asked for, one ENet port takes at most {}", settings.port, settings.maxClients, peers);
        }
        if (!socket_.open(settings.bindAddress, settings.port, peers)) {
            if (error) *error = "cannot listen on UDP port " + std::to_string(settings.port) + " (already in use?)";
            return false;
        }
        host_ = socket_.host;
        // ENet's defaults let one peer make the server hold 32 MB per message and 32 MB of unread data, and
        // take every slot from one address.
        host_->maximumPacketSize = std::max<size_t>(settings.maxMessageBytes, 1024);
        host_->maximumWaitingData = std::max<size_t>(settings.maxWaitingBytes, host_->maximumPacketSize);
        maxPerAddress_ = settings.maxConnectionsPerAddress;
        host_->intercept = interceptRaw;
        if (!settings.rendezvous.empty()) {
            rendezvous_ = std::make_unique<RendezvousHost>();
            if (!rendezvous_->start(socket_, settings.rendezvous, settings.relay, encrypt_ ? &identity_.publicKey : nullptr, error)) return false;
        }
        return true;
    }

    bool reach(TransportReach& out) const override {
        if (!rendezvous_) return false;
        out.joinCode = rendezvous_->code();
        if (rendezvous_->publicAddress().valid()) out.publicAddress = rv::toString(rendezvous_->publicAddress());
        return true;
    }

    void setMapped(const rv::Endpoint& mapped) {
        if (rendezvous_) rendezvous_->setMapped(mapped);
    }

    const PublicKey* identity() const { return encrypt_ ? &identity_.publicKey : nullptr; }

    void send(ConnectionId connection, Channel channel, std::span<const uint8_t> data) override {
        auto it = peers_.find(connection);
        if (it == peers_.end() || !it->second.announced) return;
        sendOn(it->second.peer, it->second.secure.get(), channel, data);
    }

    void update() override {
        if (rendezvous_) rendezvous_->update();
        RawScope scope(this);
        ENetEvent ev;
        while (enet_host_service(host_, &ev, 0) > 0) {
            switch (ev.type) {
                case ENET_EVENT_TYPE_CONNECT: {
                    ConnectionId id = nextId_++;
                    ev.peer->data = reinterpret_cast<void*>(static_cast<uintptr_t>(id));
                    configurePeer(ev.peer);
                    sendEverything(ev.peer);
                    Peer& p = peers_[id];
                    p.peer = ev.peer;
                    p.since = clockSeconds();
                    if (rendezvous_) {
                        const rv::Endpoint from = endpointOf(ev.peer->address);
                        logInfo("a friend connects from {}{}", rv::toString(from), rendezvous_->isRelay(from) ? " through the relay" : " directly");
                    }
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
                case ENET_EVENT_TYPE_DISCONNECT_TIMEOUT:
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
    void onRaw(const rv::Endpoint& from, std::span<const uint8_t> packet) override {
        if (rendezvous_) rendezvous_->onRaw(from, packet);
    }

    // ENet's own limit (duplicatePeers) compares whole addresses; ours takes an IPv6 /64 as one (addressGroup).
    bool acceptsConnection(const rv::Endpoint& from) override {
        if (maxPerAddress_ == 0) return true;
        const auto group = rv::addressGroup(from);
        size_t connections = 0;
        for (size_t i = 0; i < host_->peerCount; ++i) {
            const ENetPeer& peer = host_->peers[i];
            if (peer.state != ENET_PEER_STATE_DISCONNECTED && rv::addressGroup(endpointOf(peer.address)) == group) ++connections;
        }
        return connections < maxPerAddress_;
    }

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

    GameSocket socket_;
    ENetHost* host_ = nullptr;  // socket_'s
    uint32_t maxPerAddress_ = 0;
    std::unique_ptr<RendezvousHost> rendezvous_;
    bool encrypt_ = true;
    IdentityKey identity_;
    ConnectionId nextId_ = 1;
    std::unordered_map<ConnectionId, Peer> peers_;
    std::deque<NetEvent> inbox_;
};

// ---------------------------------------------------------------- client

class EnetClient final : public ITransport, private RawHandler {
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
        // Every address of the name, in the system's order, without those this machine has no route to (an IPv6
        // address on a connection without IPv6): they are tried one after another (tryNextAddress).
        addresses_ = sockets::resolve(hostName, port);
        if (addresses_.empty()) {
            if (error) *error = "unknown host " + hostName;
            return false;
        }
        if (const auto reachable = std::stable_partition(addresses_.begin(), addresses_.end(), sockets::hasRoute); reachable != addresses_.begin())
            addresses_.erase(reachable, addresses_.end());  // no route to any (offline): try them anyway
        if (addresses_.size() > kMaxAddresses) addresses_.resize(kMaxAddresses);
        if (!openSocket(addresses_.size(), error)) return false;
        std::erase_if(addresses_, [&](const rv::Endpoint& e) { return !socket_.canSendTo(e); });
        tryNextAddress();
        if (attempts_.empty()) {
            if (error) *error = "cannot connect to " + hostName;
            return false;
        }
        return true;
    }

    // Joins by a code through a rendezvous service: the connection starts once a path to the host is found (update).
    bool openJoin(const EnetJoinSettings& join, const EnetClientSettings& settings, std::string* error) {
        encrypt_ = settings.encrypt;
        if (settings.serverKey) {
            pinned_ = *settings.serverKey;
            hasPinned_ = true;
        }
        join_ = join;
        code_ = rv::normalizeCode(join.code);
        if (code_.empty()) {
            if (error) *error = "\"" + join.code + "\" is not a game code (" + std::to_string(rv::kCodeLength) + " letters and digits)";
            return false;
        }
        if (!openSocket(1, error)) return false;
        services_ = resolveService(join.rendezvous, socket_, error);
        if (services_.empty()) return false;
        host_->intercept = interceptRaw;
        setLocalAddresses(local_, socket_, services_);
        if (!secureRandom(std::span(reinterpret_cast<uint8_t*>(&nonce_), sizeof(nonce_)))) {
            if (error) *error = "no secure random numbers";
            return false;
        }
        stage(Stage::Asking);
        return true;
    }

    void send(ConnectionId, Channel channel, std::span<const uint8_t> data) override {
        if (!peer_ || !connected_) return;
        sendOn(peer_, secure_.get(), channel, data);
    }

    void update() override {
        if (stage_ != Stage::None) joinStep();
        if (!attempts_.empty() && clockSeconds() >= nextAttempt_) tryNextAddress();
        RawScope scope(this);
        ENetEvent ev;
        while (host_ && enet_host_service(host_, &ev, 0) > 0) {
            switch (ev.type) {
                case ENET_EVENT_TYPE_CONNECT:
                    stage_ = Stage::None;
                    sendEverything(ev.peer);
                    if (!attempts_.empty()) {  // the first address that answered; the others are given up
                        peer_ = ev.peer;
                        for (ENetPeer* other : attempts_)
                            if (other != peer_) enet_peer_reset(other);
                        attempts_.clear();
                    }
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
                case ENET_EVENT_TYPE_DISCONNECT_TIMEOUT:
                case ENET_EVENT_TYPE_DISCONNECT: {  // also: connection attempt failed / timed out
                    if (std::erase(attempts_, ev.peer) > 0) {  // no answer from one address
                        tryNextAddress();
                        if (!attempts_.empty()) break;
                    }
                    if (stage_ == Stage::Connecting && ev.data == 0 && !viaRelay_ && relayOffered_ && join_.relay) {
                        // the punched path let the handshake through in neither direction after all: the relay
                        logInfo("join {}: no answer on the direct path, trying the relay", code_);
                        peer_ = nullptr;
                        stage(Stage::RelayAsking);
                        break;
                    }
                    stage_ = Stage::None;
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
        for (ENetPeer* attempt : attempts_) enet_peer_reset(attempt);
        attempts_.clear();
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
    enum class Stage : uint8_t { None, Asking, Punching, RelayAsking, RelayBinding, Connecting };

    static constexpr size_t kMaxAddresses = 8;
    static constexpr double kNextAddressSeconds = 0.25;  // RFC 8305: a dead IPv6 path costs a quarter of a second, not a timeout

    bool openSocket(size_t peers, std::string* error) {
        if (!socket_.open("", 0, peers)) {
            if (error) *error = "cannot create UDP socket";
            return false;
        }
        host_ = socket_.host;
        return true;
    }

    // Starts connecting to the next address of the server's name, beside the ones that have not answered yet.
    void tryNextAddress() {
        nextAttempt_ = clockSeconds() + kNextAddressSeconds;
        while (nextAddress_ < addresses_.size())
            if (ENetPeer* peer = socket_.connect(addresses_[nextAddress_++])) {
                attempts_.push_back(peer);
                return;
            }
    }

    void stage(Stage next) {
        stage_ = next;
        stageStarted_ = clockSeconds();
        nextSend_ = 0.0;
    }

    void sendToService(rv::Type type) {
        rv::Message m;
        m.type = type;
        m.code = code_;
        m.nonce = nonce_;
        m.addresses = local_;
        for (const rv::Endpoint& service : services_) socket_.send(service, m);
    }

    void connectTo(const rv::Endpoint& to, bool relay) {
        viaRelay_ = relay;
        peer_ = socket_.connect(to);
        if (!peer_) {
            joinFailed("cannot connect to " + rv::toString(to));
            return;
        }
        logInfo("join {}: connecting to {}{}", code_, rv::toString(to), relay ? " through the relay" : " directly");
        stage(Stage::Connecting);
    }

    void joinFailed(const std::string& reason) {
        stage_ = Stage::None;
        logError("join {}: {}", code_, reason);
        lost(reason);
    }

    // Retries of the current stage (UDP: any packet may be lost) and its deadline.
    void joinStep() {
        const double now = clockSeconds();
        const double spent = now - stageStarted_;
        const bool resend = now >= nextSend_;
        switch (stage_) {
            case Stage::Asking:
                if (spent > 5.0) return joinFailed("no answer from the rendezvous service " + join_.rendezvous);
                if (resend) {
                    sendToService(rv::Type::Join);
                    nextSend_ = now + 0.5;
                }
                break;
            case Stage::Punching:
                if (spent > join_.punchSeconds) {
                    if (relayOffered_ && join_.relay) {
                        logInfo("join {}: no direct path to the host (a strict router on one side), trying the relay", code_);
                        return stage(Stage::RelayAsking);
                    }
                    return joinFailed("cannot reach the host: a router on the way does not let a direct connection through, and no relay is available");
                }
                if (resend) {
                    rv::Message m;
                    m.type = rv::Type::Punch;
                    m.nonce = nonce_;
                    for (const rv::Endpoint& to : candidates_) socket_.send(to, m);
                    nextSend_ = now + 0.1;
                    // the introduction may have been lost on its way to the host, over one IP version or both
                    if (now >= nextJoin_) {
                        sendToService(rv::Type::Join);
                        nextJoin_ = now + 0.5;
                    }
                }
                break;
            case Stage::RelayAsking:
                if (spent > 4.0) return joinFailed("the rendezvous service did not open a relay");
                if (resend) {
                    sendToService(rv::Type::RelayRequest);
                    nextSend_ = now + 0.5;
                }
                break;
            case Stage::RelayBinding:
                if (spent > 4.0) return joinFailed("no answer from the relay port " + std::to_string(relay_.port) + " (a firewall in front of the service?)");
                if (resend) {
                    rv::Message m;
                    m.type = rv::Type::RelayBind;
                    m.token = relayToken_;
                    socket_.send(relay_, m);
                    nextSend_ = now + 0.25;
                }
                break;
            default: break;
        }
    }

    void onRaw(const rv::Endpoint& from, std::span<const uint8_t> packet) override {
        rv::Message m;
        if (!rv::decode(packet, m)) return;
        const double now = clockSeconds();
        const bool fromService = contains(services_, from);
        switch (m.type) {
            case rv::Type::JoinInfo:
                if (!fromService || m.nonce != nonce_ || (stage_ != Stage::Asking && stage_ != Stage::Punching)) return;
                for (const rv::Endpoint& e : m.addresses.candidates()) addCandidate(candidates_, e);
                if (stage_ == Stage::Punching) return;  // the answer over the other IP version, or to a repeated Join
                relayOffered_ = (m.flags & rv::kFlagRelay) != 0;
                if (!hasPinned_ && std::any_of(m.identity.begin(), m.identity.end(), [](uint8_t b) { return b != 0; })) {
                    pinned_ = m.identity;  // the host's key as the service saw it: the connection checks it
                    hasPinned_ = true;
                }
                for (const rv::Endpoint& e : {m.addresses.public4, m.addresses.public6})
                    if (e.valid()) logInfo("join {}: the host is {} on the internet", code_, rv::toString(e));
                nextJoin_ = now + 0.5;
                if (join_.punch) stage(Stage::Punching);
                else if (relayOffered_ && join_.relay) stage(Stage::RelayAsking);
                else joinFailed("the rendezvous service has no relay for this game");
                break;
            case rv::Type::Punch:  // the host's punch got through: answer, so the host knows the way back works too
                if (m.nonce != nonce_ || stage_ != Stage::Punching) return;
                {
                    rv::Message ack;
                    ack.type = rv::Type::PunchAck;
                    ack.nonce = nonce_;
                    socket_.send(from, ack);
                    // An address the service did not know: the host's router gave this path another port (symmetric
                    // NAT). Punching there makes the host answer, so the path is found.
                    addCandidate(candidates_, from);
                }
                break;
            case rv::Type::PunchAck:  // both directions work on this path
                if (m.nonce != nonce_ || stage_ != Stage::Punching) return;
                connectTo(from, false);
                break;
            case rv::Type::RelayOffer:
                if (!fromService || m.nonce != nonce_ || stage_ != Stage::RelayAsking) return;
                relay_ = {from.ip, m.relayPort};
                relayToken_ = m.token;
                stage(Stage::RelayBinding);
                break;
            case rv::Type::RelayBound:
                if (from != relay_ || m.token != relayToken_ || stage_ != Stage::RelayBinding) return;
                connectTo(from, true);
                break;
            case rv::Type::Error:
                if (!fromService || m.nonce != nonce_ || stage_ == Stage::None || stage_ == Stage::Connecting) return;
                joinFailed(rv::errorText(m.error));
                break;
            default: break;
        }
    }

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

    GameSocket socket_;
    ENetHost* host_ = nullptr;  // socket_'s
    ENetPeer* peer_ = nullptr;
    bool connected_ = false;
    // connecting to a name with several addresses (open)
    std::vector<rv::Endpoint> addresses_;
    size_t nextAddress_ = 0;
    double nextAttempt_ = 0.0;
    std::vector<ENetPeer*> attempts_;
    // joining by a code (openJoin)
    EnetJoinSettings join_;
    std::string code_;
    std::vector<rv::Endpoint> services_;  // the service over IPv4 and IPv6
    rv::Addresses local_;                 // local4, local6
    uint64_t nonce_ = 0;
    Stage stage_ = Stage::None;
    double stageStarted_ = 0.0, nextSend_ = 0.0, nextJoin_ = 0.0;
    std::vector<rv::Endpoint> candidates_;
    bool relayOffered_ = false, viaRelay_ = false;
    rv::Endpoint relay_;
    rv::Token relayToken_{};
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
            rv::Endpoint mapped;
            if (r.ok && sockets::parseAddress(r.externalAddress, mapped)) {
                mapped.port = r.externalPort;
                if (auto* server = dynamic_cast<EnetServer*>(inner_.get())) server->setMapped(mapped);
            }
            if (r.ok)
                logInfo("port mapping ({}): friends can join at {}:{}", r.method, r.externalAddress.empty() ? "<this router's address>" : r.externalAddress,
                        r.externalPort);
            else
                logWarn("port mapping failed, friends outside this network need port {} forwarded (UDP): {}", port_, r.error);
        }
    }
    void flush() override { inner_->flush(); }
    bool stats(ConnectionId c, TransportStats& out) const override { return inner_->stats(c, out); }
    bool reach(TransportReach& out) const override {
        const bool inner = inner_->reach(out);
        if (!mapping_->done()) return inner;
        const PortMappingResult r = mapping_->result();
        if (!r.ok || r.externalAddress.empty()) return inner;
        out.publicAddress = r.externalAddress + ":" + std::to_string(r.externalPort);  // forwarded: friends connect to it directly
        return true;
    }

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

std::unique_ptr<ITransport> joinEnet(const EnetJoinSettings& join, const EnetClientSettings& settings, std::string* error) {
    if (!acquireEnet()) {
        if (error) *error = "enet_initialize failed";
        return nullptr;
    }
    auto client = std::make_unique<EnetClient>();
    if (!client->openJoin(join, settings, error)) return nullptr;
    return client;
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
