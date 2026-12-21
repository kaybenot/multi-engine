#pragma once
// RFC 6455 pieces shared by the server, the native client and the tests: the upgrade's accept key (SHA-1, base64),
// HTTP heads, frames and a reader that turns received bytes into whole messages. Internal to me.net.websocket.
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace me::ws {

std::array<uint8_t, 20> sha1(std::span<const uint8_t> data);
std::string base64(std::span<const uint8_t> data);
// Sec-WebSocket-Accept for a Sec-WebSocket-Key
std::string acceptKey(std::string_view clientKey);

enum Opcode : uint8_t { kContinuation = 0, kText = 1, kBinary = 2, kClose = 8, kPing = 9, kPong = 10 };

// One frame (FIN set) with `payload` = prefix + data; mask: the client's 4 bytes (null: a server frame, unmasked).
void appendFrame(std::vector<uint8_t>& out, uint8_t opcode, std::span<const uint8_t> prefix, std::span<const uint8_t> data,
                 const uint8_t* mask = nullptr);
// A close frame with a status code and a reason (UTF-8, cut to fit a control frame).
void appendClose(std::vector<uint8_t>& out, uint16_t code, std::string_view reason, const uint8_t* mask = nullptr);

// The head of an HTTP request or response, up to the blank line.
struct HttpHead {
    std::string start;                           // "GET /path HTTP/1.1" or "HTTP/1.1 101 Switching Protocols"
    std::map<std::string, std::string> headers;  // names in lower case, values trimmed
    std::string header(const std::string& lowerName) const {
        auto it = headers.find(lowerName);
        return it == headers.end() ? std::string() : it->second;
    }
};
// Takes a head from the front of `buffer` when it is complete (removes it). 0: not complete yet, -1: not HTTP or too
// long (maxBytes), 1: `out` filled.
int takeHttpHead(std::vector<uint8_t>& buffer, size_t maxBytes, HttpHead& out);
// Does a comma-separated header value contain `token` (case-insensitive)? ("keep-alive, Upgrade" has "upgrade")
bool headerHasToken(const std::string& value, std::string_view token);

// Received bytes -> messages and control frames. Fragmented messages are joined; masked frames are unmasked.
class FrameReader {
public:
    FrameReader(bool expectMasked, size_t maxMessageBytes) : expectMasked_(expectMasked), maxMessage_(maxMessageBytes) {}

    struct Message {
        uint8_t opcode = 0;  // kText, kBinary (whole messages), kClose, kPing, kPong
        std::vector<uint8_t> payload;
    };
    void feed(std::span<const uint8_t> bytes) { buffer_.insert(buffer_.end(), bytes.begin(), bytes.end()); }
    // 1: `out` is the next message; 0: none complete yet; -1: a protocol error (error says which: close the connection).
    int next(Message& out, std::string& error);

private:
    bool expectMasked_;
    size_t maxMessage_;
    std::vector<uint8_t> buffer_;
    size_t read_ = 0;  // consumed bytes at the front of buffer_
    std::vector<uint8_t> partial_;
    uint8_t partialOpcode_ = 0;
    bool inMessage_ = false;
};

// The status code and reason of a close frame's payload (1005: none given).
uint16_t closeCode(std::span<const uint8_t> payload, std::string* reason = nullptr);

// The engine's close codes (4000-4999: for applications); the client reports them to people with closeText().
constexpr uint16_t kCloseEncryptionRequired = 4001;  // the client sent plaintext to a server that encrypts
constexpr uint16_t kCloseEncryptionOff = 4002;       // the client wants encryption, the server does not
constexpr uint16_t kCloseHandshake = 4003;           // a broken or late key exchange
constexpr uint16_t kCloseFull = 4004;                // no room for another connection (from this address)
constexpr uint16_t kCloseSlow = 4005;                // too much waiting to be sent: the connection cannot keep up
std::string closeText(uint16_t code, const std::string& reason);

// The engine's message: [channel][bytes]
inline constexpr size_t kChannelBytes = 1;

}  // namespace me::ws
