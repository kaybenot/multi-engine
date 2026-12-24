// The WebSocket server transport (WebSocketTransport.h): one non-blocking listening socket and its connections, all
// served from update() / flush() on the server's thread, as ENet's host is.
#include "me/net/WebSocketTransport.h"

#ifndef __EMSCRIPTEN__
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <unordered_map>

#include "Sockets.h"
#include "WebSocketProtocol.h"
#include "me/core/Log.h"

namespace me {
namespace {

double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

constexpr size_t kMaxHeadBytes = 8192;
constexpr double kPingSeconds = 5.0;
constexpr double kClosingSeconds = 2.0;  // a closed connection's last bytes (the reason) may take this long to leave

class WebSocketServer final : public ITransport {
public:
    ~WebSocketServer() override {
        for (auto& [id, c] : conns_) ws::closeSocket(c->socket);
        for (auto& c : closing_) ws::closeSocket(c->socket);
        ws::closeSocket(listen_);
    }

    bool open(const WebSocketServerSettings& settings, std::string* error) {
        settings_ = settings;
        encrypt_ = settings.encrypt;
        if (encrypt_) {
            if (settings.identitySeed) identity_ = IdentityKey::fromSeed(*settings.identitySeed);
            else if (!IdentityKey::generate(identity_)) {
                if (error) *error = "no secure random numbers for the server's key";
                return false;
            }
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(settings.port);
        address.sin_addr.s_addr = htonl(INADDR_ANY);
        if (!settings.bindAddress.empty() && inet_pton(AF_INET, settings.bindAddress.c_str(), &address.sin_addr) != 1) {
            if (error) *error = "invalid bind address " + settings.bindAddress;
            return false;
        }
        listen_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_ == ws::kNoSocket) {
            if (error) *error = "cannot create a TCP socket";
            return false;
        }
#if !defined(_WIN32)
        int reuse = 1;  // a restarted server can listen again at once (not on Windows: there it would share the port)
        setsockopt(listen_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif
        if (::bind(listen_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 || ::listen(listen_, 64) != 0 ||
            !ws::setNonBlocking(listen_)) {
            if (error) *error = "cannot listen on TCP port " + std::to_string(settings.port) + " (already in use?)";
            return false;
        }
        if (settings.port == 0) {  // tests: the port the system picked
            sockaddr_in bound{};
            socklen_t size = sizeof(bound);
            if (getsockname(listen_, reinterpret_cast<sockaddr*>(&bound), &size) == 0) settings_.port = ntohs(bound.sin_port);
        }
        return true;
    }

    uint16_t port() const { return settings_.port; }
    const PublicKey* identity() const { return encrypt_ ? &identity_.publicKey : nullptr; }

    void send(ConnectionId connection, Channel channel, std::span<const uint8_t> data) override {
        auto it = conns_.find(connection);
        if (it == conns_.end() || !it->second->announced) return;
        Conn& c = *it->second;
        const size_t queued = c.out.size() - c.sent;
        if (channel == Channel::Unreliable && queued > settings_.unreliableQueueLimit) return;  // newer state follows
        queueMessage(c, channel, data);
        if (c.out.size() - c.sent > settings_.maxQueuedBytes) close(connection, ws::kCloseSlow, "too slow", true);
    }

    bool poll(NetEvent& out) override {
        if (inbox_.empty()) return false;
        out = std::move(inbox_.front());
        inbox_.pop_front();
        return true;
    }

    void disconnect(ConnectionId connection) override { close(connection, 1000, "", true); }

    void update() override {
        const double now = nowSeconds();
        accept(now);
        std::vector<ConnectionId> ids;
        ids.reserve(conns_.size());
        for (const auto& [id, c] : conns_) ids.push_back(id);
        for (ConnectionId id : ids) {
            auto it = conns_.find(id);
            if (it == conns_.end()) continue;
            Conn& c = *it->second;
            if (!receive(id, c, now)) continue;  // (closed)
            if (!c.upgraded || (encrypt_ && !c.announced)) {
                if (now - c.since > settings_.handshakeSeconds) close(id, ws::kCloseHandshake, "the handshake took too long", false);
                continue;
            }
            if (now - c.heard > settings_.idleSeconds) {
                close(id, 1001, "no answer", true);
                continue;
            }
            if (now - c.pingAt > kPingSeconds) {  // keeps proxies from closing a quiet connection, and measures the round trip
                c.pingAt = now;
                const double stamp = now;
                ws::appendFrame(c.out, ws::kPing, {}, std::span(reinterpret_cast<const uint8_t*>(&stamp), sizeof(stamp)));
            }
        }
    }

    void flush() override {
        const double now = nowSeconds();
        std::vector<ConnectionId> broken;
        for (auto& [id, c] : conns_)
            if (!write(*c)) broken.push_back(id);
        for (ConnectionId id : broken) dropped(id);
        for (auto it = closing_.begin(); it != closing_.end();) {
            Conn& c = **it;
            if (!write(c) || c.sent == c.out.size() || now - c.closedAt > kClosingSeconds) {
                ws::closeSocket(c.socket);
                it = closing_.erase(it);
            } else {
                ++it;
            }
        }
    }

    bool stats(ConnectionId connection, TransportStats& out) const override {
        auto it = conns_.find(connection);
        if (it == conns_.end()) return false;
        out.roundTripMs = it->second->roundTripMs;
        out.jitterMs = it->second->jitterMs;
        out.lossPercent = 0;
        out.bytesIn = it->second->bytesIn;
        out.bytesOut = it->second->bytesOut;
        return true;
    }

private:
    struct Conn {
        ws::SocketHandle socket = ws::kNoSocket;
        std::string address;
        double since = 0, heard = 0, pingAt = 0, closedAt = 0;
        bool upgraded = false, announced = false, received = false;
        std::vector<uint8_t> head;  // the HTTP request, until it is complete
        ws::FrameReader reader{true, 0};
        std::vector<uint8_t> out;
        size_t sent = 0;
        std::unique_ptr<SecureChannel> secure;
        uint64_t bytesIn = 0, bytesOut = 0;
        float roundTripMs = 0, jitterMs = 0;
    };

    void accept(double now) {
        for (;;) {
            sockaddr_in from{};
            socklen_t size = sizeof(from);
            const ws::SocketHandle s = ::accept(listen_, reinterpret_cast<sockaddr*>(&from), &size);
            if (s == ws::kNoSocket) return;
            const std::string address = ws::ipv4Text(from.sin_addr);
            size_t sameAddress = 0;
            for (const auto& [id, c] : conns_) sameAddress += c->address == address;
            if (conns_.size() >= settings_.maxClients || (settings_.maxConnectionsPerAddress && sameAddress >= settings_.maxConnectionsPerAddress) ||
                !ws::setNonBlocking(s)) {
                ws::closeSocket(s);  // before the upgrade there is no WebSocket to give a reason on
                continue;
            }
            ws::setNoDelay(s);
            auto c = std::make_unique<Conn>();
            c->socket = s;
            c->address = address;
            c->since = c->heard = c->pingAt = now;
            c->reader = ws::FrameReader(true, settings_.maxMessageBytes + ws::kChannelBytes + SecureChannel::kOverhead);
            conns_[nextId_++] = std::move(c);
        }
    }

    // Reads what arrived and handles it. False when the connection was closed.
    bool receive(ConnectionId id, Conn& c, double now) {
        uint8_t buffer[16384];
        for (;;) {
            const long got = ws::receiveSome(c.socket, buffer, sizeof(buffer));
            if (got < 0) {
                dropped(id);
                return false;
            }
            if (got == 0) break;
            c.heard = now;
            c.bytesIn += static_cast<uint64_t>(got);
            const std::span<const uint8_t> bytes(buffer, static_cast<size_t>(got));
            if (!c.upgraded) {
                c.head.insert(c.head.end(), bytes.begin(), bytes.end());
                ws::HttpHead head;
                const int r = ws::takeHttpHead(c.head, kMaxHeadBytes, head);
                if (r < 0) {
                    refuseHttp(id, c, "400 Bad Request");
                    return false;
                }
                if (r == 0) continue;
                if (!upgrade(id, c, head)) return false;
                if (!c.head.empty()) c.reader.feed(c.head);  // a client that did not wait for the answer
                c.head.clear();
            } else {
                c.reader.feed(bytes);
            }
            ws::FrameReader::Message m;
            std::string error;
            for (int r; (r = c.reader.next(m, error)) != 0;) {
                if (r < 0) {
                    close(id, 1002, error, c.announced);
                    return false;
                }
                if (!frame(id, c, m, now)) return false;
            }
        }
        return true;
    }

    bool upgrade(ConnectionId id, Conn& c, const ws::HttpHead& head) {
        const std::string key = head.header("sec-websocket-key");
        if (!head.start.starts_with("GET ") || !ws::headerHasToken(head.header("upgrade"), "websocket") ||
            !ws::headerHasToken(head.header("connection"), "upgrade") || key.empty() || head.header("sec-websocket-version") != "13") {
            refuseHttp(id, c, "426 Upgrade Required");
            return false;
        }
        const std::string origin = head.header("origin");
        if (!origin.empty() && !settings_.allowedOrigins.empty() &&
            std::find(settings_.allowedOrigins.begin(), settings_.allowedOrigins.end(), origin) == settings_.allowedOrigins.end()) {
            logInfo("websocket: a page from {} is not allowed (Project Settings > Network > WebSocket > Allowed pages)", origin);
            refuseHttp(id, c, "403 Forbidden");
            return false;
        }
        const std::string answer = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
                                   ws::acceptKey(key) + "\r\n\r\n";
        c.out.insert(c.out.end(), answer.begin(), answer.end());
        c.upgraded = true;
        if (encrypt_) c.secure = std::make_unique<SecureChannel>();
        else announce(id, c);  // without encryption the connection is there at once
        return true;
    }

    // One message or control frame. False when the connection was closed.
    bool frame(ConnectionId id, Conn& c, ws::FrameReader::Message& m, double now) {
        switch (m.opcode) {
            case ws::kPing:
                ws::appendFrame(c.out, ws::kPong, {}, m.payload);
                if (c.out.size() - c.sent > settings_.maxQueuedBytes) {  // pings without end from someone who does not read the answers
                    close(id, ws::kCloseSlow, "too slow", c.announced);
                    return false;
                }
                return true;
            case ws::kPong:
                if (m.payload.size() == sizeof(double)) {
                    double stamp = 0;
                    std::memcpy(&stamp, m.payload.data(), sizeof(stamp));
                    const float rtt = static_cast<float>((now - stamp) * 1000.0);
                    if (rtt >= 0 && rtt < 60000) {
                        c.jitterMs = c.roundTripMs > 0 ? c.jitterMs * 0.75f + std::abs(rtt - c.roundTripMs) * 0.25f : 0;
                        c.roundTripMs = c.roundTripMs > 0 ? c.roundTripMs * 0.875f + rtt * 0.125f : rtt;
                    }
                }
                return true;
            case ws::kClose: {
                close(id, 1000, "", c.announced);  // the answer: the client left
                return false;
            }
            case ws::kText: close(id, 1003, "binary messages only", c.announced); return false;
            default: break;
        }
        if (m.payload.size() < ws::kChannelBytes || m.payload[0] > 1) {
            close(id, 1002, "not an engine message", c.announced);
            return false;
        }
        const Channel channel = static_cast<Channel>(m.payload[0]);
        const std::span<const uint8_t> body(m.payload.data() + 1, m.payload.size() - 1);
        if (!c.announced) {
            // The first message of an encrypted connection is the client's half of the key exchange.
            if (channel != Channel::Reliable || body.empty() || body[0] != SecureChannel::kClientHello) {
                close(id, ws::kCloseEncryptionRequired, "encryption required", false);
                return false;
            }
            const std::vector<uint8_t> answer = c.secure->acceptClientHello(body, identity_);
            if (answer.empty()) {
                close(id, ws::kCloseHandshake, "bad key exchange", false);
                return false;
            }
            const uint8_t prefix[1] = {static_cast<uint8_t>(Channel::Reliable)};
            ws::appendFrame(c.out, ws::kBinary, prefix, answer);
            announce(id, c);
            return true;
        }
        if (!encrypt_ && !c.received) {
            c.received = true;
            if (!body.empty() && body[0] == SecureChannel::kClientHello) {  // a client that wants encryption
                close(id, ws::kCloseEncryptionOff, "encryption off", true);
                return false;
            }
        }
        NetEvent out;
        out.type = NetEvent::Type::Message;
        out.connection = id;
        out.channel = channel;
        if (c.secure) {
            // TCP keeps both channels in order: the counters must follow each other exactly
            if (!c.secure->open(static_cast<uint8_t>(channel), true, body, out.data)) return true;  // forged or damaged: dropped
        } else {
            out.data.assign(body.begin(), body.end());
        }
        inbox_.push_back(std::move(out));
        return true;
    }

    void queueMessage(Conn& c, Channel channel, std::span<const uint8_t> data) {
        const uint8_t prefix[1] = {static_cast<uint8_t>(channel)};
        if (c.secure) ws::appendFrame(c.out, ws::kBinary, prefix, c.secure->seal(static_cast<uint8_t>(channel), data));
        else ws::appendFrame(c.out, ws::kBinary, prefix, data);
    }

    // Writes what is waiting. False when the connection is broken.
    bool write(Conn& c) {
        while (c.sent < c.out.size()) {
            const long n = ws::sendSome(c.socket, c.out.data() + c.sent, c.out.size() - c.sent);
            if (n < 0) return false;
            if (n == 0) break;
            c.sent += static_cast<size_t>(n);
            c.bytesOut += static_cast<uint64_t>(n);
        }
        if (c.sent == c.out.size()) {
            c.out.clear();
            c.sent = 0;
        } else if (c.sent > 65536) {
            c.out.erase(c.out.begin(), c.out.begin() + static_cast<std::ptrdiff_t>(c.sent));
            c.sent = 0;
        }
        return true;
    }

    void announce(ConnectionId id, Conn& c) {
        c.announced = true;
        NetEvent out;
        out.type = NetEvent::Type::Connected;
        out.connection = id;
        inbox_.push_back(std::move(out));
    }

    void disconnected(ConnectionId id, bool announced) {
        if (!announced) return;  // one the server never saw needs no event
        NetEvent out;
        out.type = NetEvent::Type::Disconnected;
        out.connection = id;
        inbox_.push_back(std::move(out));
    }

    // A closed or broken socket: gone at once.
    void dropped(ConnectionId id) {
        auto it = conns_.find(id);
        if (it == conns_.end()) return;
        const bool announced = it->second->announced;
        ws::closeSocket(it->second->socket);
        conns_.erase(it);
        disconnected(id, announced);
    }

    // Closes with a code and a reason; the socket stays a moment so that they (and a kick reason sent before) arrive.
    void close(ConnectionId id, uint16_t code, const std::string& reason, bool announced) {
        auto it = conns_.find(id);
        if (it == conns_.end()) return;
        std::unique_ptr<Conn> c = std::move(it->second);
        conns_.erase(it);
        if (c->upgraded) ws::appendClose(c->out, code, reason);
        c->closedAt = nowSeconds();
        closing_.push_back(std::move(c));
        disconnected(id, announced);
    }

    void refuseHttp(ConnectionId id, Conn& c, const char* status) {
        const std::string answer = std::string("HTTP/1.1 ") + status + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        c.out.insert(c.out.end(), answer.begin(), answer.end());
        close(id, 0, "", false);
    }

    ws::NetInit net_;
    WebSocketServerSettings settings_;
    ws::SocketHandle listen_ = ws::kNoSocket;
    bool encrypt_ = true;
    IdentityKey identity_;
    ConnectionId nextId_ = 1;
    std::map<ConnectionId, std::unique_ptr<Conn>> conns_;
    std::vector<std::unique_ptr<Conn>> closing_;
    std::deque<NetEvent> inbox_;
};

}  // namespace

std::unique_ptr<ITransport> listenWebSocket(const WebSocketServerSettings& settings, std::string* error, PublicKey* identity, uint16_t* port) {
    auto server = std::make_unique<WebSocketServer>();
    if (!server->open(settings, error)) return nullptr;
    if (identity) *identity = server->identity() ? *server->identity() : PublicKey{};
    if (port) *port = server->port();
    logInfo("websocket: listening for browsers on TCP port {}", server->port());
    return server;
}

}  // namespace me

#else

namespace me {
std::unique_ptr<ITransport> listenWebSocket(const WebSocketServerSettings&, std::string* error, PublicKey*, uint16_t*) {
    if (error) *error = "a page in a browser cannot listen for connections";
    return nullptr;
}
}  // namespace me

#endif
