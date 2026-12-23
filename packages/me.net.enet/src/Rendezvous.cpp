#include "me/net/Rendezvous.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <unordered_map>

#include "Sockets.h"

#include "me/core/Log.h"
#include "me/net/SecureChannel.h"

namespace me::rendezvous {

using namespace sockets;

const char* errorText(Error error) {
    switch (error) {
        case Error::None: return "no error";
        case Error::UnknownCode: return "no game with this code (it was closed, or the code is wrong)";
        case Error::Full: return "the rendezvous service is full, try again later";
        case Error::NoRelay: return "no relay: the rendezvous service or the host does not relay";
        case Error::TooMany: return "too many requests, wait a moment";
        case Error::BadToken: return "this code belongs to another game";
    }
    return "unknown error";
}

Endpoint Endpoint::v4(uint32_t address, uint16_t port) {
    Endpoint e;
    e.ip = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, static_cast<uint8_t>(address >> 24), static_cast<uint8_t>(address >> 16),
            static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address)};
    e.port = port;
    return e;
}

bool Endpoint::isV4() const {
    static constexpr std::array<uint8_t, 12> kMapped = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
    return std::equal(kMapped.begin(), kMapped.end(), ip.begin());
}

bool Endpoint::valid() const {
    return port != 0 && std::any_of(ip.begin() + (isV4() ? 12 : 0), ip.end(), [](uint8_t b) { return b != 0; });
}

std::string toString(const Endpoint& e) {
    char text[INET6_ADDRSTRLEN] = {};
    if (e.isV4()) {
        inet_ntop(AF_INET, e.ip.data() + 12, text, sizeof(text));
        return std::string(text) + ":" + std::to_string(e.port);
    }
    inet_ntop(AF_INET6, e.ip.data(), text, sizeof(text));
    return "[" + std::string(text) + "]:" + std::to_string(e.port);
}

std::array<uint8_t, 16> addressGroup(const Endpoint& e) {
    std::array<uint8_t, 16> group = e.ip;
    if (!e.isV4()) std::fill(group.begin() + 8, group.end(), uint8_t{0});
    return group;
}

std::vector<Endpoint> Addresses::candidates() const {
    std::vector<Endpoint> out;
    for (const Endpoint& e : {public4, public6, mapped, local4, local6})
        if (e.valid() && std::find(out.begin(), out.end(), e) == out.end()) out.push_back(e);
    return out;
}

namespace {

void put16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}
void put32(uint8_t* p, uint32_t v) {
    put16(p, static_cast<uint16_t>(v >> 16));
    put16(p + 2, static_cast<uint16_t>(v));
}
uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }
uint32_t get32(const uint8_t* p) { return static_cast<uint32_t>(get16(p)) << 16 | get16(p + 2); }

constexpr size_t kAddressesAt = 40, kEndpointSize = 18;
constexpr std::array<Endpoint Addresses::*, 5> kAddressFields = {&Addresses::public4, &Addresses::public6, &Addresses::mapped, &Addresses::local4,
                                                                 &Addresses::local6};
constexpr size_t kIdentityAt = kAddressesAt + kAddressFields.size() * kEndpointSize;
static_assert(kIdentityAt + 32 + 2 == kMessageSize);

}  // namespace

bool isProtocolPacket(std::span<const uint8_t> packet) {
    return packet.size() >= kMagic.size() && std::equal(kMagic.begin(), kMagic.end(), packet.begin());
}

std::vector<uint8_t> encode(const Message& m) {
    std::vector<uint8_t> out(kMessageSize, 0);
    uint8_t* p = out.data();
    std::copy(kMagic.begin(), kMagic.end(), p);
    p[4] = kVersion;
    p[5] = static_cast<uint8_t>(m.type);
    p[6] = m.flags;
    p[7] = static_cast<uint8_t>(m.error);
    std::memcpy(p + 8, m.code.data(), std::min<size_t>(m.code.size(), 8));
    std::copy(m.token.begin(), m.token.end(), p + 16);
    put32(p + 32, static_cast<uint32_t>(m.nonce >> 32));
    put32(p + 36, static_cast<uint32_t>(m.nonce));
    for (size_t i = 0; i < kAddressFields.size(); ++i) {
        const Endpoint& e = m.addresses.*kAddressFields[i];
        uint8_t* at = p + kAddressesAt + i * kEndpointSize;
        std::copy(e.ip.begin(), e.ip.end(), at);
        put16(at + 16, e.port);
    }
    std::copy(m.identity.begin(), m.identity.end(), p + kIdentityAt);
    put16(p + kIdentityAt + 32, m.relayPort);
    return out;
}

bool decode(std::span<const uint8_t> packet, Message& out) {
    if (packet.size() != kMessageSize || !isProtocolPacket(packet) || packet[4] != kVersion) return false;
    const uint8_t* p = packet.data();
    if (p[5] < static_cast<uint8_t>(Type::Register) || p[5] > static_cast<uint8_t>(Type::Error)) return false;
    out.type = static_cast<Type>(p[5]);
    out.flags = p[6];
    out.error = static_cast<Error>(p[7]);
    out.code.clear();
    for (int i = 0; i < 8 && p[8 + i]; ++i) out.code.push_back(static_cast<char>(p[8 + i]));
    std::copy(p + 16, p + 32, out.token.begin());
    out.nonce = static_cast<uint64_t>(get32(p + 32)) << 32 | get32(p + 36);
    for (size_t i = 0; i < kAddressFields.size(); ++i) {
        Endpoint& e = out.addresses.*kAddressFields[i];
        const uint8_t* at = p + kAddressesAt + i * kEndpointSize;
        std::copy(at, at + 16, e.ip.begin());
        e.port = get16(at + 16);
    }
    std::copy(p + kIdentityAt, p + kIdentityAt + 32, out.identity.begin());
    out.relayPort = get16(p + kIdentityAt + 32);
    return true;
}

std::string normalizeCode(std::string_view typed) {
    std::string code;
    for (char c : typed) {
        if (c == ' ' || c == '-') continue;
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (kCodeAlphabet.find(c) == std::string_view::npos) return {};
        code.push_back(c);
    }
    return code.size() == kCodeLength ? code : std::string();
}

// ---------------------------------------------------------------- the service

namespace {

double nowSeconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

bool setNonBlocking(SocketHandle s) {
#if defined(_WIN32)
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0;
#else
    const int flags = fcntl(s, F_GETFL, 0);
    return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

struct UdpSocket : Socket {
    explicit UdpSocket(bool ipv6) : Socket(::socket(ipv6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP)), v6(ipv6) {}
    bool v6;  // an IPv6 socket, which also carries IPv4 when it listens on every interface
};

// A non-blocking UDP socket bound to address:port (port 0: any free one). Every interface: IPv4 and IPv6 on one
// socket, or IPv4 alone on a machine without IPv6. Null when the port is taken.
std::unique_ptr<UdpSocket> bindUdp(const std::string& address, uint16_t port) {
    const auto bound = [&](const Endpoint& e, bool v6) -> std::unique_ptr<UdpSocket> {
        auto s = std::make_unique<UdpSocket>(v6);
        if (!s->ok()) return nullptr;
        if (v6) {
            const int only = 0;
            ::setsockopt(s->s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&only), sizeof(only));
        }
        const SocketAddress a = socketAddress(e, v6);
        if (::bind(s->s, a.get(), a.size) != 0 || !setNonBlocking(s->s)) return nullptr;
        return s;
    };
    Endpoint e;
    e.port = port;
    if (isEveryInterface(address)) {
        if (auto s = bound(e, true)) return s;
        return bound(Endpoint::v4(INADDR_ANY, port), false);
    }
    if (!parseAddress(address, e)) return nullptr;
    return bound(e, !e.isV4());
}

uint16_t boundPort(const UdpSocket& s) {
    SocketAddress a;
    if (::getsockname(s.s, a.get(), &a.size) != 0) return 0;
    return endpointOf(a).port;
}

void sendTo(const UdpSocket& s, const Endpoint& to, std::span<const uint8_t> data) {
    const SocketAddress a = socketAddress(to, s.v6);
    if (a.size) ::sendto(s.s, reinterpret_cast<const char*>(data.data()), static_cast<int>(data.size()), 0, a.get(), a.size);
}

// One datagram; false when nothing waits.
bool receiveFrom(const UdpSocket& s, std::vector<uint8_t>& buffer, Endpoint& from) {
    SocketAddress a;
    buffer.resize(2048);
    const auto n = ::recvfrom(s.s, reinterpret_cast<char*>(buffer.data()), static_cast<int>(buffer.size()), 0, a.get(), &a.size);
    if (n < 0) {
#if defined(_WIN32)
        // a datagram to a closed port came back as ICMP: Windows reports it on the next receive, skip it
        if (WSAGetLastError() == WSAECONNRESET || WSAGetLastError() == WSAEMSGSIZE) {
            buffer.clear();
            from = {};
            return true;
        }
#endif
        return false;
    }
    buffer.resize(static_cast<size_t>(n));
    from = endpointOf(a);
    return true;
}

using AddressGroup = std::array<uint8_t, 16>;
struct BytesHash {
    size_t operator()(const std::array<uint8_t, 16>& b) const { return std::hash<std::string_view>{}({reinterpret_cast<const char*>(b.data()), b.size()}); }
};

struct Bucket {
    double tokens = 0.0;
    double last = 0.0;
    // Takes `cost` when there is enough (refills at `rate` a second up to `burst`).
    bool take(double cost, double rate, double burst, double now) {
        if (last == 0.0) tokens = burst;
        tokens = std::min(burst, tokens + (now - last) * rate);
        last = now;
        if (tokens < cost) return false;
        tokens -= cost;
        return true;
    }
};

}  // namespace

struct Server::Impl {
    struct Game {
        std::string code;
        Token token{};
        Addresses addresses;
        std::array<uint8_t, 32> identity{};
        bool relay = false;
        double seen4 = 0.0, seen6 = 0.0;  // the last Register over each IP version (0: none)
        double lastSeen() const { return std::max(seen4, seen6); }
        bool comesFrom(const AddressGroup& group) const {
            return (addresses.public4.valid() && addressGroup(addresses.public4) == group) ||
                   (addresses.public6.valid() && addressGroup(addresses.public6) == group);
        }
    };
    struct Relay {
        std::unique_ptr<UdpSocket> socket;
        uint16_t port = 0;
        Token token{};
        std::string code;
        uint64_t nonce = 0;
        Endpoint host, guest;  // learned from RelayBind (a symmetric NAT gives the relay another port than the service)
        double lastActive = 0.0;
        Bucket toHost, toGuest;
    };

    [[maybe_unused]] NetInit init;  // first: Winsock outlives the sockets
    ServerOptions options;
    std::unique_ptr<UdpSocket> socket;
    uint16_t port = 0;
    std::unordered_map<std::string, Game> games;  // by code
    std::unordered_map<Token, std::string, BytesHash> codes;  // a host's token -> its game's code
    std::vector<std::unique_ptr<Relay>> relays;
    std::unordered_map<AddressGroup, Bucket, BytesHash> requests;  // per IP address (addressGroup)
    ServerStats stats;
    double lastSweep = 0.0;
    std::vector<uint8_t> buffer;

    void reply(const Endpoint& to, const Message& m) { sendTo(*socket, to, encode(m)); }

    // To a host: over both IP versions (either may have stopped working); it takes repeated messages once.
    void tellHost(const Game& game, const Message& m) {
        for (const Endpoint& to : {game.addresses.public4, game.addresses.public6})
            if (to.valid()) reply(to, m);
    }

    void replyError(const Endpoint& to, Error error, uint64_t nonce) {
        Message m;
        m.type = Type::Error;
        m.error = error;
        m.nonce = nonce;
        reply(to, m);
    }

    bool allowRequest(const Endpoint& from, double cost, double now) {
        if (options.requestsPerSecond <= 0.0f) return true;
        return requests[addressGroup(from)].take(cost, options.requestsPerSecond, options.requestBurst, now);
    }

    std::string newCode() {
        for (int attempt = 0; attempt < 64; ++attempt) {
            std::array<uint8_t, kCodeLength> random{};
            if (!secureRandom(random)) return {};
            std::string code;
            for (uint8_t r : random) code.push_back(kCodeAlphabet[r % kCodeAlphabet.size()]);
            if (!games.contains(code)) return code;
        }
        return {};
    }

    // The host picks its token, so a repeated Register (a lost answer, or the same host over IPv4 and IPv6) is the
    // same game.
    void onRegister(const Endpoint& from, const Message& m, double now) {
        if (std::all_of(m.token.begin(), m.token.end(), [](uint8_t b) { return b == 0; })) {
            ++stats.droppedPackets;
            return;
        }
        Game* game = nullptr;
        if (const auto known = codes.find(m.token); known != codes.end()) game = &games.at(known->second);
        if (!game && games.contains(m.code)) {
            replyError(from, Error::BadToken, 0);
            return;
        }
        if (!game) {  // a new game, or one the service forgot (restarted): it keeps its code when it is still free
            if (options.maxGames && games.size() >= options.maxGames) {
                replyError(from, Error::Full, 0);
                return;
            }
            const auto fromHere = std::count_if(games.begin(), games.end(), [group = addressGroup(from)](const auto& g) { return g.second.comesFrom(group); });
            if (options.maxGamesPerAddress && static_cast<uint32_t>(fromHere) >= options.maxGamesPerAddress) {
                replyError(from, Error::TooMany, 0);
                return;
            }
            Game g;
            g.code = m.code.empty() || normalizeCode(m.code) != m.code ? newCode() : m.code;
            if (g.code.empty()) {
                replyError(from, Error::Full, 0);
                return;
            }
            g.token = m.token;
            const std::string code = g.code;
            codes[m.token] = code;
            game = &(games[code] = std::move(g));
        }
        (from.isV4() ? game->seen4 : game->seen6) = now;
        const Addresses before = game->addresses;
        game->addresses = m.addresses;
        game->addresses.public4 = before.public4;
        game->addresses.public6 = before.public6;
        game->addresses.setPublic(from);
        game->identity = m.identity;
        game->relay = (m.flags & kFlagRelay) != 0;
        Message answer;
        answer.type = Type::Registered;
        answer.code = game->code;
        answer.token = game->token;
        answer.addresses.setPublic(from);
        answer.flags = options.relay && game->relay ? kFlagRelay : 0;
        reply(from, answer);
    }

    void onUnregister(const Message& m) {
        const auto it = codes.find(m.token);
        if (it == codes.end()) return;
        closeRelaysOf(it->second);
        games.erase(it->second);
        codes.erase(it);
    }

    void onJoin(const Endpoint& from, const Message& m, double now) {
        auto it = games.find(m.code);
        if (!allowRequest(from, it == games.end() ? 3.0 : 1.0, now)) return;  // guessing codes costs more
        if (it == games.end()) {
            replyError(from, Error::UnknownCode, m.nonce);
            return;
        }
        const Game& game = it->second;
        Message info;
        info.type = Type::JoinInfo;
        info.nonce = m.nonce;
        info.addresses = game.addresses;
        info.identity = game.identity;
        info.flags = options.relay && game.relay ? kFlagRelay : 0;
        reply(from, info);
        Message intro;
        intro.type = Type::Introduce;
        intro.nonce = m.nonce;
        intro.addresses.local4 = m.addresses.local4;
        intro.addresses.local6 = m.addresses.local6;
        intro.addresses.setPublic(from);
        tellHost(game, intro);
    }

    void onRelayRequest(const Endpoint& from, const Message& m, double now) {
        if (!allowRequest(from, 1.0, now)) return;
        auto it = games.find(m.code);
        if (it == games.end()) {
            replyError(from, Error::UnknownCode, m.nonce);
            return;
        }
        Game& game = it->second;
        if (!options.relay || !game.relay) {
            replyError(from, Error::NoRelay, m.nonce);
            return;
        }
        Relay* relay = nullptr;
        for (auto& r : relays)
            if (r->code == m.code && r->nonce == m.nonce) relay = r.get();  // asked again, or over the other IP version
        if (!relay) {
            const auto ofGame = std::count_if(relays.begin(), relays.end(), [&](const auto& r) { return r->code == m.code; });
            if ((options.maxRelays && relays.size() >= options.maxRelays) ||
                (options.maxRelaysPerGame && static_cast<uint32_t>(ofGame) >= options.maxRelaysPerGame)) {
                replyError(from, Error::Full, m.nonce);
                return;
            }
            auto r = std::make_unique<Relay>();
            r->socket = openRelaySocket();
            if (!r->socket || !secureRandom(r->token)) {
                replyError(from, Error::Full, m.nonce);
                return;
            }
            r->port = boundPort(*r->socket);
            r->code = m.code;
            r->nonce = m.nonce;
            r->lastActive = now;
            relay = r.get();
            relays.push_back(std::move(r));
            logInfo("rendezvous: relay on port {} for game {} ({} -> {})", relay->port, game.code, toString(from),
                    toString(game.addresses.public4.valid() ? game.addresses.public4 : game.addresses.public6));
        }
        Message offer;
        offer.type = Type::RelayOffer;
        offer.nonce = m.nonce;
        offer.relayPort = relay->port;
        offer.token = relay->token;
        reply(from, offer);
        offer.flags = kFlagHost;
        tellHost(game, offer);
    }

    std::unique_ptr<UdpSocket> openRelaySocket() {
        if (options.relayPortFirst == 0) return bindUdp(options.bindAddress, 0);
        for (uint32_t p = options.relayPortFirst; p <= options.relayPortLast; ++p) {
            const bool used = std::any_of(relays.begin(), relays.end(), [&](const auto& r) { return r->port == p; });
            if (used) continue;
            if (auto s = bindUdp(options.bindAddress, static_cast<uint16_t>(p))) return s;
        }
        return nullptr;
    }

    void closeRelaysOf(const std::string& code) {
        std::erase_if(relays, [&](const auto& r) { return r->code == code; });
    }

    void onMain(const Endpoint& from, std::span<const uint8_t> packet, double now) {
        Message m;
        if (!decode(packet, m)) {
            ++stats.droppedPackets;
            return;
        }
        switch (m.type) {
            case Type::Register: onRegister(from, m, now); break;
            case Type::Unregister: onUnregister(m); break;
            case Type::Join: onJoin(from, m, now); break;
            case Type::RelayRequest: onRelayRequest(from, m, now); break;
            default: ++stats.droppedPackets; break;  // only the service's own requests come here
        }
    }

    void onRelay(Relay& r, const Endpoint& from, std::span<const uint8_t> packet, double now) {
        Message m;
        if (isProtocolPacket(packet)) {
            if (decode(packet, m) && m.type == Type::RelayBind && m.token == r.token) {
                ((m.flags & kFlagHost) ? r.host : r.guest) = from;
                r.lastActive = now;
                Message bound;
                bound.type = Type::RelayBound;
                bound.token = r.token;
                bound.flags = m.flags & kFlagHost;
                sendTo(*r.socket, from, encode(bound));
            } else {
                ++stats.droppedPackets;
            }
            return;
        }
        const bool fromHost = from == r.host && r.host.valid();
        const bool fromGuest = from == r.guest && r.guest.valid();
        const Endpoint& to = fromHost ? r.guest : r.host;
        Bucket& bucket = fromHost ? r.toGuest : r.toHost;
        const double rate = options.relayBytesPerSecond;
        if ((!fromHost && !fromGuest) || !to.valid() || (rate > 0.0 && !bucket.take(static_cast<double>(packet.size()), rate, rate, now))) {
            ++stats.droppedPackets;
            return;
        }
        sendTo(*r.socket, to, packet);
        r.lastActive = now;
        ++stats.relayedPackets;
        stats.relayedBytes += packet.size();
    }

    void sweep(double now) {
        if (now - lastSweep < 1.0) return;
        lastSweep = now;
        for (auto it = games.begin(); it != games.end();) {
            Game& game = it->second;
            if (now - game.lastSeen() > options.gameTimeout) {
                closeRelaysOf(it->first);
                codes.erase(game.token);
                it = games.erase(it);
            } else {
                // one IP version went quiet (another network, a changed address): guests need not try it
                if (now - game.seen4 > options.gameTimeout) game.addresses.public4 = {};
                if (now - game.seen6 > options.gameTimeout) game.addresses.public6 = {};
                ++it;
            }
        }
        std::erase_if(relays, [&](const auto& r) {
            const bool idle = now - r->lastActive > options.relayIdleTimeout;
            if (idle) logInfo("rendezvous: relay on port {} closed (idle)", r->port);
            return idle;
        });
        std::erase_if(requests, [&](const auto& b) { return now - b.second.last > 60.0; });
    }
};

Server::Server() : impl_(std::make_unique<Impl>()) {}
Server::~Server() = default;

bool Server::start(const ServerOptions& options, std::string* error) {
    impl_->options = options;
    if (options.relayPortFirst > options.relayPortLast) {
        if (error) *error = "the relay's first port is above its last";
        return false;
    }
    impl_->socket = bindUdp(options.bindAddress, options.port);
    if (!impl_->socket) {
        if (error) *error = "cannot listen on UDP port " + std::to_string(options.port) + " (in use, or a wrong bind address)";
        return false;
    }
    impl_->port = boundPort(*impl_->socket);
    return true;
}

void Server::update() {
    Impl& s = *impl_;
    if (!s.socket) return;
    const double now = nowSeconds();
    Endpoint from;
    for (int i = 0; i < 4096 && receiveFrom(*s.socket, s.buffer, from); ++i)
        if (from.valid()) s.onMain(from, s.buffer, now);
    for (size_t r = 0; r < s.relays.size(); ++r) {
        Impl::Relay& relay = *s.relays[r];
        for (int i = 0; i < 4096 && receiveFrom(*relay.socket, s.buffer, from); ++i)
            if (from.valid()) s.onRelay(relay, from, s.buffer, now);
    }
    s.sweep(now);
}

void Server::wait(int ms) {
    Impl& s = *impl_;
    if (!s.socket) return;
#if defined(_WIN32)
    std::vector<WSAPOLLFD> fds;
    fds.push_back({s.socket->s, POLLRDNORM, 0});
    for (const auto& r : s.relays) fds.push_back({r->socket->s, POLLRDNORM, 0});
    WSAPoll(fds.data(), static_cast<ULONG>(fds.size()), ms);
#else
    std::vector<pollfd> fds;
    fds.push_back({s.socket->s, POLLIN, 0});
    for (const auto& r : s.relays) fds.push_back({r->socket->s, POLLIN, 0});
    ::poll(fds.data(), fds.size(), ms);
#endif
}

uint16_t Server::port() const { return impl_->port; }

ServerStats Server::stats() const {
    ServerStats out = impl_->stats;
    out.games = impl_->games.size();
    out.relays = impl_->relays.size();
    return out;
}

}  // namespace me::rendezvous
