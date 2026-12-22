// The WebSocket client transport (WebSocketTransport.h). What the engine sees (connection 1, the key exchange, the
// reasons of a close) is ClientBase; how bytes move is either plain sockets (desktop, tests) or the browser's
// WebSocket (Emscripten's websocket.h: its callbacks come between frames on the page's thread).
#include "me/net/WebSocketTransport.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>

#include "WebSocketProtocol.h"
#include "me/core/Log.h"

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#include <emscripten/websocket.h>
#else
#include "Sockets.h"
#endif

namespace me {

std::string webSocketUrl(const std::string& address, uint16_t webSocketPort, bool secure) {
    if (address.starts_with("ws://") || address.starts_with("wss://")) return address;
    std::string host = address;
    if (const auto close = host.find(']'); host.starts_with("[") && close != std::string::npos) host.resize(close + 1);  // [IPv6]:port
    else if (const auto colon = host.rfind(':'); colon != std::string::npos && host.find(':') == colon) host.resize(colon);  // not IPv6
    if (host.find(':') != std::string::npos && !host.starts_with("[")) host = "[" + host + "]";
    return std::string(secure ? "wss://" : "ws://") + host + ":" + std::to_string(webSocketPort) + "/";
}

namespace {

class ClientBase : public ITransport {
public:
    explicit ClientBase(const WebSocketClientSettings& settings) : settings_(settings) {}

    void send(ConnectionId connection, Channel channel, std::span<const uint8_t> data) override {
        if (connection != 1 || !connected_) return;
        const uint8_t prefix[1] = {static_cast<uint8_t>(channel)};
        if (secure_) {
            const std::vector<uint8_t> sealed = secure_->seal(static_cast<uint8_t>(channel), data);
            sendMessage(prefix, sealed);
        } else {
            sendMessage(prefix, data);
        }
    }

    bool poll(NetEvent& out) override {
        if (inbox_.empty()) return false;
        out = std::move(inbox_.front());
        inbox_.pop_front();
        return true;
    }

    void disconnect(ConnectionId connection) override {
        if (connection != 1 || closed_) return;
        closeSocket(1000, "");
        closed(std::string());
    }

    bool stats(ConnectionId connection, TransportStats& out) const override {
        if (connection != 1) return false;
        out = stats_;
        return true;
    }

protected:
    // The transport's own bytes out: one engine message (prefix + data) as one binary WebSocket message.
    virtual void sendMessage(std::span<const uint8_t> prefix, std::span<const uint8_t> data) = 0;
    virtual void closeSocket(uint16_t code, const std::string& reason) = 0;

    void opened() {
        if (!settings_.encrypt) {
            connected();
            return;
        }
        secure_ = std::make_unique<SecureChannel>();
        const std::vector<uint8_t> hello = secure_->clientHello();
        if (hello.empty()) {
            fail("no secure random numbers for the encrypted handshake");
            return;
        }
        const uint8_t prefix[1] = {static_cast<uint8_t>(Channel::Reliable)};
        sendMessage(prefix, hello);
    }

    void message(std::span<const uint8_t> bytes) {
        if (closed_ || bytes.size() < ws::kChannelBytes || bytes[0] > 1) return;
        const Channel channel = static_cast<Channel>(bytes[0]);
        const std::span<const uint8_t> body = bytes.subspan(1);
        if (secure_ && !secure_->ready()) {
            if (channel != Channel::Reliable || body.empty() || body[0] != SecureChannel::kServerHello) {
                fail("the server did not answer the encrypted handshake");
                return;
            }
            std::string error;
            const SecureChannel::Verified verified = secure_->acceptServerHello(body, settings_.serverKey ? &*settings_.serverKey : nullptr, &error);
            if (verified == SecureChannel::Verified::Failed) {
                fail(error.empty() ? std::string("the server's key exchange failed") : error);
                return;
            }
            if (verified == SecureChannel::Verified::NotChecked)
                logInfo("encrypted connection; the server's key {} was not checked (no key given)", toHex(secure_->serverIdentity()));
            connected();
            return;
        }
        if (!connected_) return;
        NetEvent out;
        out.type = NetEvent::Type::Message;
        out.connection = 1;
        out.channel = channel;
        if (secure_) {
            if (!secure_->open(static_cast<uint8_t>(channel), true, body, out.data)) return;
        } else {
            out.data.assign(body.begin(), body.end());
        }
        inbox_.push_back(std::move(out));
    }

    // The connection ended (the server closed it, it broke): Disconnected with the reason for people.
    void closed(const std::string& reason) {
        if (closed_) return;
        closed_ = true;
        connected_ = false;
        NetEvent out;
        out.type = NetEvent::Type::Disconnected;
        out.connection = 1;
        out.data.assign(reason.begin(), reason.end());
        inbox_.push_back(std::move(out));
    }

    void fail(const std::string& reason) {
        if (closed_) return;
        closeSocket(1000, "");
        closed(reason);
    }

    bool isClosed() const { return closed_; }
    TransportStats stats_;

private:
    void connected() {
        connected_ = true;
        NetEvent out;
        out.type = NetEvent::Type::Connected;
        out.connection = 1;
        inbox_.push_back(std::move(out));
    }

    WebSocketClientSettings settings_;
    std::unique_ptr<SecureChannel> secure_;
    std::deque<NetEvent> inbox_;
    bool connected_ = false, closed_ = false;
};

#ifdef __EMSCRIPTEN__

// ---------------------------------------------------------------- in a browser: the page's WebSocket

class BrowserClient final : public ClientBase {
public:
    explicit BrowserClient(const WebSocketClientSettings& settings) : ClientBase(settings) {}
    ~BrowserClient() override {
        if (socket_ <= 0) return;
        emscripten_websocket_set_onopen_callback(socket_, nullptr, nullptr);
        emscripten_websocket_set_onmessage_callback(socket_, nullptr, nullptr);
        emscripten_websocket_set_onclose_callback(socket_, nullptr, nullptr);
        emscripten_websocket_set_onerror_callback(socket_, nullptr, nullptr);
        if (!isClosed()) emscripten_websocket_close(socket_, 1000, "");
        emscripten_websocket_delete(socket_);
    }

    bool open(const std::string& url, std::string* error) {
        if (!emscripten_websocket_is_supported()) {
            if (error) *error = "this browser has no WebSocket";
            return false;
        }
        EmscriptenWebSocketCreateAttributes attributes;
        emscripten_websocket_init_create_attributes(&attributes);
        attributes.url = url.c_str();
        attributes.protocols = nullptr;
        attributes.createOnMainThread = EM_TRUE;
        socket_ = emscripten_websocket_new(&attributes);
        if (socket_ <= 0) {
            if (error) *error = "cannot open " + url;
            return false;
        }
        emscripten_websocket_set_onopen_callback(socket_, this, [](int, const EmscriptenWebSocketOpenEvent*, void* self) -> EM_BOOL {
            static_cast<BrowserClient*>(self)->opened();
            return EM_TRUE;
        });
        emscripten_websocket_set_onmessage_callback(socket_, this, [](int, const EmscriptenWebSocketMessageEvent* e, void* self) -> EM_BOOL {
            auto* client = static_cast<BrowserClient*>(self);
            client->stats_.bytesIn += e->numBytes;
            if (!e->isText) client->message(std::span(e->data, e->numBytes));
            return EM_TRUE;
        });
        emscripten_websocket_set_onclose_callback(socket_, this, [](int, const EmscriptenWebSocketCloseEvent* e, void* self) -> EM_BOOL {
            // (a page is not told why a connection failed: 1006 without a reason)
            static_cast<BrowserClient*>(self)->closed(ws::closeText(e->code, e->reason));
            return EM_TRUE;
        });
        emscripten_websocket_set_onerror_callback(socket_, this, [](int, const EmscriptenWebSocketErrorEvent*, void*) -> EM_BOOL { return EM_TRUE; });
        return true;
    }

private:
    void sendMessage(std::span<const uint8_t> prefix, std::span<const uint8_t> data) override {
        message_.assign(prefix.begin(), prefix.end());
        message_.insert(message_.end(), data.begin(), data.end());
        if (emscripten_websocket_send_binary(socket_, message_.data(), static_cast<uint32_t>(message_.size())) == EMSCRIPTEN_RESULT_SUCCESS)
            stats_.bytesOut += message_.size();
    }

    void closeSocket(uint16_t code, const std::string& reason) override { emscripten_websocket_close(socket_, code, reason.c_str()); }

    EMSCRIPTEN_WEBSOCKET_T socket_ = 0;
    std::vector<uint8_t> message_;
};

#else

// ---------------------------------------------------------------- native: plain sockets (ws:// only)

double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

class NativeClient final : public ClientBase {
public:
    explicit NativeClient(const WebSocketClientSettings& settings) : ClientBase(settings), reader_(false, 64u << 20) {}
    ~NativeClient() override { ws::closeSocket(socket_); }

    bool open(const std::string& url, std::string* error) {
        if (!url.starts_with("ws://")) {
            if (error) *error = "only ws:// addresses outside a browser (wss:// needs the browser's TLS): " + url;
            return false;
        }
        std::string rest = url.substr(5);
        std::string path = "/";
        if (const auto slash = rest.find('/'); slash != std::string::npos) path = rest.substr(slash), rest.resize(slash);
        uint16_t port = 80;
        host_ = rest;
        if (const auto colon = rest.rfind(':'); colon != std::string::npos) {
            host_ = rest.substr(0, colon);
            port = static_cast<uint16_t>(std::atoi(rest.c_str() + colon + 1));
        }
        sockaddr_in address{};
        if (!ws::resolveIPv4(host_, port, address)) {
            if (error) *error = "cannot resolve " + host_;
            return false;
        }
        socket_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (socket_ == ws::kNoSocket || !ws::setNonBlocking(socket_)) {
            if (error) *error = "cannot create a TCP socket";
            return false;
        }
        ws::setNoDelay(socket_);
        if (::connect(socket_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 && !ws::wouldBlock()) {
            if (error) *error = "cannot connect to " + url;
            return false;
        }
        uint8_t nonce[16];
        if (!secureRandom(nonce) || !secureRandom(std::span(reinterpret_cast<uint8_t*>(&maskState_), sizeof(maskState_)))) {
            if (error) *error = "no secure random numbers";
            return false;
        }
        maskState_ |= 1;  // (xorshift never leaves 0)
        key_ = ws::base64(nonce);
        const std::string request = "GET " + path + " HTTP/1.1\r\nHost: " + host_ + ":" + std::to_string(port) +
                                    "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + key_ + "\r\nSec-WebSocket-Version: 13\r\n\r\n";
        out_.assign(request.begin(), request.end());  // goes out once the socket is connected
        since_ = nowSeconds();
        return true;
    }

    void update() override {
        if (isClosed()) return;
        uint8_t buffer[16384];
        for (;;) {
            const long got = ws::receiveSome(socket_, buffer, sizeof(buffer));
            if (got < 0) {
                closed(upgraded_ ? "the connection was lost" : "cannot connect to the server");
                return;
            }
            if (got == 0) break;
            stats_.bytesIn += static_cast<uint64_t>(got);
            if (!upgraded_) {
                head_.insert(head_.end(), buffer, buffer + got);
                ws::HttpHead head;
                const int r = ws::takeHttpHead(head_, 8192, head);
                if (r == 0) continue;
                if (r < 0 || head.start.find(" 101 ") == std::string::npos || head.header("sec-websocket-accept") != ws::acceptKey(key_)) {
                    fail(r < 0 ? std::string("not a WebSocket server") : "the server refused the connection (" + head.start + ")");
                    return;
                }
                upgraded_ = true;
                reader_.feed(head_);
                head_.clear();
                opened();
            } else {
                reader_.feed(std::span<const uint8_t>(buffer, static_cast<size_t>(got)));
            }
            ws::FrameReader::Message m;
            std::string error;
            for (int r; !isClosed() && (r = reader_.next(m, error)) != 0;) {
                if (r < 0) {
                    fail("a broken message from the server: " + error);
                    return;
                }
                if (m.opcode == ws::kPing) ws::appendFrame(out_, ws::kPong, {}, m.payload, nextMask());
                else if (m.opcode == ws::kClose) {
                    std::string reason;
                    const uint16_t code = ws::closeCode(m.payload, &reason);
                    ws::appendClose(out_, 1000, "", nextMask());
                    flush();
                    closed(ws::closeText(code, reason));
                    return;
                } else if (m.opcode == ws::kBinary) {
                    message(m.payload);
                }
            }
        }
        if (!upgraded_ && nowSeconds() - since_ > 10.0) fail("the server did not answer");
    }

    void flush() override {
        while (sent_ < out_.size()) {
            const long n = ws::sendSome(socket_, out_.data() + sent_, out_.size() - sent_);
            if (n <= 0) break;  // (a broken connection shows in update)
            sent_ += static_cast<size_t>(n);
            stats_.bytesOut += static_cast<uint64_t>(n);
        }
        if (sent_ == out_.size()) out_.clear(), sent_ = 0;
    }

private:
    void sendMessage(std::span<const uint8_t> prefix, std::span<const uint8_t> data) override { ws::appendFrame(out_, ws::kBinary, prefix, data, nextMask()); }

    void closeSocket(uint16_t code, const std::string& reason) override {
        if (upgraded_) ws::appendClose(out_, code, reason, nextMask());
        flush();
    }

    // A new mask for every frame (RFC 6455 5.3): xorshift from a secure seed (masks only keep proxies from mistaking
    // frames for HTTP; they are not secret)
    const uint8_t* nextMask() {
        maskState_ ^= maskState_ << 13;
        maskState_ ^= maskState_ >> 7;
        maskState_ ^= maskState_ << 17;
        std::memcpy(mask_, &maskState_, 4);
        return mask_;
    }

    ws::NetInit net_;
    ws::SocketHandle socket_ = ws::kNoSocket;
    std::string host_, key_;
    uint8_t mask_[4] = {};
    uint64_t maskState_ = 0;
    bool upgraded_ = false;
    double since_ = 0;
    std::vector<uint8_t> head_, out_;
    size_t sent_ = 0;
    ws::FrameReader reader_;
};

#endif

}  // namespace

std::unique_ptr<ITransport> connectWebSocket(const std::string& url, const WebSocketClientSettings& settings, std::string* error) {
#ifdef __EMSCRIPTEN__
    auto client = std::make_unique<BrowserClient>(settings);
#else
    auto client = std::make_unique<NativeClient>(settings);
#endif
    if (!client->open(url, error)) return nullptr;
    logInfo("websocket: connecting to {}", url);
    return client;
}

}  // namespace me
