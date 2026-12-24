// me.net.websocket: the protocol pieces against RFC 6455's examples, then a server and native clients over real TCP on
// this machine (plaintext, encrypted, a pinned key, refusals, a big message, a kick reason, limits).
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "WebSocketProtocol.h"
#include "me/core/Log.h"
#include "me/net/WebSocketTransport.h"

using namespace me;

namespace {

int g_checks = 0, g_failed = 0;
#define CHECK(x)                                                         \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(x)) {                                                      \
            ++g_failed;                                                  \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); \
        }                                                                \
    } while (0)

std::span<const uint8_t> bytes(const std::string& s) { return std::span(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

void testProtocol() {
    std::printf("protocol\n");
    // RFC 6455 1.3: the example key and its answer
    CHECK(ws::acceptKey("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    CHECK(ws::base64(bytes("f")) == "Zg==" && ws::base64(bytes("fo")) == "Zm8=" && ws::base64(bytes("foo")) == "Zm9v");
    // RFC 6455 5.7: "Hello", unmasked and masked
    std::vector<uint8_t> frame;
    ws::appendFrame(frame, ws::kText, {}, bytes("Hello"));
    CHECK((frame == std::vector<uint8_t>{0x81, 0x05, 0x48, 0x65, 0x6c, 0x6c, 0x6f}));
    const uint8_t mask[4] = {0x37, 0xfa, 0x21, 0x3d};
    frame.clear();
    ws::appendFrame(frame, ws::kText, {}, bytes("Hello"), mask);
    CHECK((frame == std::vector<uint8_t>{0x81, 0x85, 0x37, 0xfa, 0x21, 0x3d, 0x7f, 0x9f, 0x4d, 0x51, 0x58}));
    // a masked, fragmented message ("Hel" + "lo") with a ping between the parts, fed one byte at a time
    ws::FrameReader reader(true, 1024);
    std::vector<uint8_t> stream = {0x01, 0x83, 0x37, 0xfa, 0x21, 0x3d, 0x7f, 0x9f, 0x4d};
    ws::appendFrame(stream, ws::kPing, {}, bytes("p"), mask);
    stream.insert(stream.end(), {0x80, 0x82, 0x37, 0xfa, 0x21, 0x3d, 0x5b, 0x95});
    std::vector<ws::FrameReader::Message> got;
    std::string error;
    for (uint8_t b : stream) {
        reader.feed(std::span(&b, 1));
        ws::FrameReader::Message m;
        while (reader.next(m, error) == 1) got.push_back(m);
    }
    CHECK(got.size() == 2 && got[0].opcode == ws::kPing && got[1].opcode == ws::kText &&
          std::string(got[1].payload.begin(), got[1].payload.end()) == "Hello");
    // 16- and 64-bit lengths
    for (size_t size : {200u, 70000u}) {
        std::vector<uint8_t> big(size, 7);
        frame.clear();
        ws::appendFrame(frame, ws::kBinary, {}, big, mask);
        ws::FrameReader r(true, 100000);
        r.feed(frame);
        ws::FrameReader::Message m;
        CHECK(r.next(m, error) == 1 && m.payload == big);
    }
    // refusals: unmasked from a client, too big, a reserved bit
    {
        ws::FrameReader r(true, 4);
        frame.clear();
        ws::appendFrame(frame, ws::kBinary, {}, bytes("abc"));
        r.feed(frame);
        ws::FrameReader::Message m;
        CHECK(r.next(m, error) == -1);
        ws::FrameReader small(true, 4);
        frame.clear();
        ws::appendFrame(frame, ws::kBinary, {}, bytes("abcdef"), mask);
        small.feed(frame);
        CHECK(small.next(m, error) == -1);
    }
    {   // a length near 2^64 after a part: refused, not added up past the end of the numbers
        ws::FrameReader r(true, 1024);
        const std::vector<uint8_t> bad = {0x02, 0x81, 0, 0, 0, 0, 1, 0x80, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0};
        r.feed(bad);
        ws::FrameReader::Message m;
        CHECK(r.next(m, error) == -1);
    }
    // HTTP heads
    std::string request = "GET /play HTTP/1.1\r\nHost: x\r\nUpgrade: WebSocket\r\nConnection: keep-alive, Upgrade\r\n\r\nrest";
    std::vector<uint8_t> buffer(request.begin(), request.end());
    ws::HttpHead head;
    CHECK(ws::takeHttpHead(buffer, 8192, head) == 1 && head.start == "GET /play HTTP/1.1" && head.header("host") == "x");
    CHECK(ws::headerHasToken(head.header("connection"), "upgrade") && ws::headerHasToken(head.header("upgrade"), "websocket"));
    CHECK(std::string(buffer.begin(), buffer.end()) == "rest");
    // addresses
    CHECK(webSocketUrl("game.example.com:7777", 7778, true) == "wss://game.example.com:7778/");
    CHECK(webSocketUrl("[2001:db8::5]:7777", 7778, true) == "wss://[2001:db8::5]:7778/");
    CHECK(webSocketUrl("127.0.0.1", 9000, false) == "ws://127.0.0.1:9000/");
    CHECK(webSocketUrl("wss://example.com/play", 7778, false) == "wss://example.com/play");
}

// Runs both sides until `done` or about two seconds.
template <class Done>
bool pump(ITransport& server, std::vector<ITransport*> clients, std::vector<NetEvent>& serverEvents, std::vector<std::vector<NetEvent>>& clientEvents, Done done) {
    clientEvents.resize(clients.size());
    for (int i = 0; i < 400; ++i) {
        server.update();
        for (NetEvent e; server.poll(e);) serverEvents.push_back(std::move(e));
        server.flush();
        for (size_t c = 0; c < clients.size(); ++c) {
            clients[c]->update();
            for (NetEvent e; clients[c]->poll(e);) clientEvents[c].push_back(std::move(e));
            clients[c]->flush();
        }
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

int count(const std::vector<NetEvent>& events, NetEvent::Type type) {
    int n = 0;
    for (const NetEvent& e : events) n += e.type == type;
    return n;
}

void testConnections(bool encrypt) {
    std::printf("connections (%s)\n", encrypt ? "encrypted" : "plain");
    WebSocketServerSettings settings;
    settings.port = 0;
    settings.bindAddress = "127.0.0.1";
    settings.encrypt = encrypt;
    settings.maxMessageBytes = 300000;
    std::string error;
    PublicKey identity{};
    uint16_t port = 0;
    auto server = listenWebSocket(settings, &error, &identity, &port);
    CHECK(server && port != 0);
    if (!server) {
        std::printf("  %s\n", error.c_str());
        return;
    }
    const std::string url = "ws://127.0.0.1:" + std::to_string(port) + "/";
    WebSocketClientSettings clientSettings;
    clientSettings.encrypt = encrypt;
    if (encrypt) clientSettings.serverKey = identity;
    auto a = connectWebSocket(url, clientSettings, &error);
    auto b = connectWebSocket(url, clientSettings, &error);
    CHECK(a && b);
    if (!a || !b) return;
    std::vector<NetEvent> se;
    std::vector<std::vector<NetEvent>> ce;
    CHECK(pump(*server, {a.get(), b.get()}, se, ce, [&] {
        return count(se, NetEvent::Type::Connected) == 2 && ce.size() == 2 && count(ce[0], NetEvent::Type::Connected) == 1 &&
               count(ce[1], NetEvent::Type::Connected) == 1;
    }));
    // both channels both ways, a big message among small ones: in order
    std::vector<uint8_t> big(250000);
    for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<uint8_t>(i * 31);
    a->send(1, Channel::Reliable, bytes("first"));
    a->send(1, Channel::Unreliable, big);
    a->send(1, Channel::Reliable, bytes("last"));
    ConnectionId toB = 0;
    for (const NetEvent& e : se)
        if (e.type == NetEvent::Type::Connected) toB = e.connection;  // the second one
    server->send(toB, Channel::Unreliable, bytes("to b"));
    se.clear();
    CHECK(pump(*server, {a.get(), b.get()}, se, ce, [&] { return count(se, NetEvent::Type::Message) == 3 && count(ce[1], NetEvent::Type::Message) == 1; }));
    if (se.size() == 3) {
        CHECK(std::string(se[0].data.begin(), se[0].data.end()) == "first" && se[0].channel == Channel::Reliable);
        CHECK(se[1].data == big && se[1].channel == Channel::Unreliable);
        CHECK(std::string(se[2].data.begin(), se[2].data.end()) == "last");
    }
    TransportStats stats;
    CHECK(server->stats(toB, stats) && stats.bytesIn > 0);
    // a kick: the reason sent before the disconnect arrives, then Disconnected on both sides
    server->send(toB, Channel::Reliable, bytes("kicked: test"));
    server->disconnect(toB);
    se.clear();
    for (auto& v : ce) v.clear();
    CHECK(pump(*server, {a.get(), b.get()}, se, ce, [&] { return count(ce[1], NetEvent::Type::Disconnected) == 1; }));
    CHECK(count(se, NetEvent::Type::Disconnected) == 1);  // right away, for the one the server closed
    CHECK(!ce[1].empty() && ce[1][0].type == NetEvent::Type::Message);
    // a client leaving: the server sees it go
    a->disconnect(1);
    se.clear();
    CHECK(pump(*server, {a.get()}, se, ce, [&] { return count(se, NetEvent::Type::Disconnected) == 1; }));
    if (encrypt) {
        // another key pinned: refused by the client
        WebSocketClientSettings wrong = clientSettings;
        (*wrong.serverKey)[0] ^= 1;
        auto c = connectWebSocket(url, wrong, &error);
        ce.assign(1, {});
        CHECK(c && pump(*server, {c.get()}, se, ce, [&] { return count(ce[0], NetEvent::Type::Disconnected) == 1; }));
        CHECK(count(ce[0], NetEvent::Type::Connected) == 0);
        // a plaintext client: refused by the server with the reason
        WebSocketClientSettings plain;
        plain.encrypt = false;
        auto d = connectWebSocket(url, plain, &error);
        ce.assign(1, {});
        // (a plaintext client is connected at once; its first message is refused)
        CHECK(d && pump(*server, {d.get()}, se, ce, [&] { return count(ce[0], NetEvent::Type::Connected) == 1; }));
        d->send(1, Channel::Reliable, bytes("hello"));
        CHECK(pump(*server, {d.get()}, se, ce, [&] { return count(ce[0], NetEvent::Type::Disconnected) == 1; }));
        for (const NetEvent& e : ce[0])
            if (e.type == NetEvent::Type::Disconnected) CHECK(std::string(e.data.begin(), e.data.end()).find("only encrypted") != std::string::npos);
    }
}

void testLimits() {
    std::printf("limits\n");
    WebSocketServerSettings settings;
    settings.port = 0;
    settings.bindAddress = "127.0.0.1";
    settings.encrypt = false;
    settings.maxMessageBytes = 1000;
    settings.maxConnectionsPerAddress = 2;
    settings.allowedOrigins = {"https://game.example.com"};
    std::string error;
    uint16_t port = 0;
    auto server = listenWebSocket(settings, &error, nullptr, &port);
    CHECK(server != nullptr);
    if (!server) return;
    const std::string url = "ws://127.0.0.1:" + std::to_string(port) + "/";
    WebSocketClientSettings plain;
    plain.encrypt = false;
    // (connected one after another: the third from the same address is the one turned away)
    auto a = connectWebSocket(url, plain), b = connectWebSocket(url, plain);
    std::vector<NetEvent> se;
    std::vector<std::vector<NetEvent>> ce;
    CHECK(pump(*server, {a.get(), b.get()}, se, ce, [&] { return count(ce[0], NetEvent::Type::Connected) == 1 && count(ce[1], NetEvent::Type::Connected) == 1; }));
    auto c = connectWebSocket(url, plain);
    std::vector<std::vector<NetEvent>> third;
    CHECK(pump(*server, {c.get()}, se, third, [&] { return count(third[0], NetEvent::Type::Disconnected) == 1; }));
    CHECK(count(se, NetEvent::Type::Connected) == 2 && count(third[0], NetEvent::Type::Connected) == 0);
    // a message over the limit closes the connection
    a->send(1, Channel::Reliable, std::vector<uint8_t>(5000, 1));
    se.clear();
    CHECK(pump(*server, {a.get(), b.get()}, se, ce, [&] { return count(ce[0], NetEvent::Type::Disconnected) == 1; }));
    CHECK(count(se, NetEvent::Type::Disconnected) == 1 && count(se, NetEvent::Type::Message) == 0);
}

}  // namespace

int main() {
    setLogLevel(LogLevel::Warn);
    testProtocol();
    testConnections(false);
    testConnections(true);
    testLimits();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
