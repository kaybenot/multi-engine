#include "WebSocketProtocol.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace me::ws {

std::array<uint8_t, 20> sha1(std::span<const uint8_t> data) {
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    std::vector<uint8_t> m(data.begin(), data.end());
    const uint64_t bits = static_cast<uint64_t>(data.size()) * 8;
    m.push_back(0x80);
    while (m.size() % 64 != 56) m.push_back(0);
    for (int i = 7; i >= 0; --i) m.push_back(static_cast<uint8_t>(bits >> (i * 8)));
    const auto rol = [](uint32_t v, int s) { return (v << s) | (v >> (32 - s)); };
    for (size_t chunk = 0; chunk < m.size(); chunk += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t(m[chunk + i * 4]) << 24) | (uint32_t(m[chunk + i * 4 + 1]) << 16) | (uint32_t(m[chunk + i * 4 + 2]) << 8) |
                   uint32_t(m[chunk + i * 4 + 3]);
        for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) f = (b & c) | (~b & d), k = 0x5A827999u;
            else if (i < 40) f = b ^ c ^ d, k = 0x6ED9EBA1u;
            else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDCu;
            else f = b ^ c ^ d, k = 0xCA62C1D6u;
            const uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d, d = c, c = rol(b, 30), b = a, a = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
    }
    std::array<uint8_t, 20> out{};
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 4; ++j) out[static_cast<size_t>(i * 4 + j)] = static_cast<uint8_t>(h[i] >> (24 - j * 8));
    return out;
}

std::string base64(std::span<const uint8_t> data) {
    static constexpr char kChars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < data.size(); i += 3) {
        const uint32_t b1 = i + 1 < data.size() ? data[i + 1] : 0u, b2 = i + 2 < data.size() ? data[i + 2] : 0u;
        const uint32_t n = (uint32_t(data[i]) << 16) | (b1 << 8) | b2;
        out += kChars[(n >> 18) & 63];
        out += kChars[(n >> 12) & 63];
        out += i + 1 < data.size() ? kChars[(n >> 6) & 63] : '=';
        out += i + 2 < data.size() ? kChars[n & 63] : '=';
    }
    return out;
}

std::string acceptKey(std::string_view clientKey) {
    const std::string text = std::string(clientKey) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    const auto digest = sha1(std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
    return base64(digest);
}

void appendFrame(std::vector<uint8_t>& out, uint8_t opcode, std::span<const uint8_t> prefix, std::span<const uint8_t> data, const uint8_t* mask) {
    const uint64_t size = prefix.size() + data.size();
    out.push_back(static_cast<uint8_t>(0x80 | opcode));
    const uint8_t maskBit = mask ? 0x80 : 0;
    if (size < 126) {
        out.push_back(static_cast<uint8_t>(maskBit | size));
    } else if (size <= 0xFFFF) {
        out.push_back(maskBit | 126);
        out.push_back(static_cast<uint8_t>(size >> 8));
        out.push_back(static_cast<uint8_t>(size));
    } else {
        out.push_back(maskBit | 127);
        for (int i = 7; i >= 0; --i) out.push_back(static_cast<uint8_t>(size >> (i * 8)));
    }
    if (mask) out.insert(out.end(), mask, mask + 4);
    const size_t start = out.size();
    out.insert(out.end(), prefix.begin(), prefix.end());
    out.insert(out.end(), data.begin(), data.end());
    if (mask)
        for (size_t i = 0; i < size; ++i) out[start + i] ^= mask[i & 3];
}

void appendClose(std::vector<uint8_t>& out, uint16_t code, std::string_view reason, const uint8_t* mask) {
    const uint8_t head[2] = {static_cast<uint8_t>(code >> 8), static_cast<uint8_t>(code)};
    reason = reason.substr(0, 120);  // a control frame carries at most 125 bytes
    appendFrame(out, kClose, head, std::span(reinterpret_cast<const uint8_t*>(reason.data()), reason.size()), mask);
}

int takeHttpHead(std::vector<uint8_t>& buffer, size_t maxBytes, HttpHead& out) {
    static constexpr char kEnd[] = "\r\n\r\n";
    const auto end = std::search(buffer.begin(), buffer.end(), kEnd, kEnd + 4);
    if (end == buffer.end()) return buffer.size() > maxBytes ? -1 : 0;
    const std::string text(buffer.begin(), end);
    buffer.erase(buffer.begin(), end + 4);
    if (text.size() > maxBytes) return -1;
    out = {};
    size_t at = 0;
    bool first = true;
    while (at <= text.size()) {
        size_t eol = text.find("\r\n", at);
        if (eol == std::string::npos) eol = text.size();
        const std::string line = text.substr(at, eol - at);
        at = eol + 2;
        if (first) {
            out.start = line;
            first = false;
            continue;
        }
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string name = line.substr(0, colon), value = line.substr(colon + 1);
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
        value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
        value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
        out.headers[name] = value;
    }
    return out.start.find("HTTP/1.1") == std::string::npos ? -1 : 1;
}

bool headerHasToken(const std::string& value, std::string_view token) {
    size_t at = 0;
    while (at <= value.size()) {
        size_t comma = value.find(',', at);
        if (comma == std::string::npos) comma = value.size();
        std::string part = value.substr(at, comma - at);
        part.erase(0, part.find_first_not_of(" \t"));
        part.erase(part.find_last_not_of(" \t") + 1);
        if (part.size() == token.size() &&
            std::equal(part.begin(), part.end(), token.begin(), [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); }))
            return true;
        at = comma + 1;
    }
    return false;
}

int FrameReader::next(Message& out, std::string& error) {
    for (;;) {
        const size_t available = buffer_.size() - read_;
        const uint8_t* p = buffer_.data() + read_;
        if (available < 2) break;
        const bool fin = (p[0] & 0x80) != 0;
        const uint8_t opcode = p[0] & 0x0F;
        if (p[0] & 0x70) {
            error = "reserved bits set (no extensions were agreed)";
            return -1;
        }
        const bool masked = (p[1] & 0x80) != 0;
        if (masked != expectMasked_) {
            error = expectMasked_ ? "an unmasked frame from a client" : "a masked frame from the server";
            return -1;
        }
        uint64_t size = p[1] & 0x7F;
        size_t head = 2;
        if (size == 126) {
            if (available < 4) break;
            size = (uint64_t(p[2]) << 8) | p[3];
            head = 4;
        } else if (size == 127) {
            if (available < 10) break;
            size = 0;
            for (int i = 0; i < 8; ++i) size = (size << 8) | p[2 + i];
            head = 10;
        }
        const bool control = (opcode & 0x08) != 0;
        if (control && (size > 125 || !fin)) {
            error = "a control frame that is too long or fragmented";
            return -1;
        }
        // (compared without adding: the length is the sender's, up to 2^64 - 1)
        if (!control && (size > maxMessage_ || partial_.size() > maxMessage_ - size)) {
            error = "a message bigger than " + std::to_string(maxMessage_) + " bytes";
            return -1;
        }
        if (masked) head += 4;
        if (available < head + size) break;
        const uint8_t* mask = masked ? p + head - 4 : nullptr;
        std::vector<uint8_t> payload(p + head, p + head + size);
        if (mask)
            for (size_t i = 0; i < payload.size(); ++i) payload[i] ^= mask[i & 3];
        read_ += head + static_cast<size_t>(size);
        if (read_ > 65536 && read_ * 2 > buffer_.size()) {  // keep the buffer from growing without end
            buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(read_));
            read_ = 0;
        }
        if (control) {
            out.opcode = opcode;
            out.payload = std::move(payload);
            return 1;
        }
        if (opcode == kContinuation) {
            if (!inMessage_) {
                error = "a continuation frame without a message";
                return -1;
            }
        } else if (opcode == kText || opcode == kBinary) {
            if (inMessage_) {
                error = "a new message inside a fragmented one";
                return -1;
            }
            inMessage_ = true;
            partialOpcode_ = opcode;
            partial_.clear();
        } else {
            error = "an unknown opcode " + std::to_string(opcode);
            return -1;
        }
        partial_.insert(partial_.end(), payload.begin(), payload.end());
        if (fin) {
            inMessage_ = false;
            out.opcode = partialOpcode_;
            out.payload = std::move(partial_);
            partial_.clear();
            return 1;
        }
    }
    if (read_ == buffer_.size()) {
        buffer_.clear();
        read_ = 0;
    }
    return 0;
}

uint16_t closeCode(std::span<const uint8_t> payload, std::string* reason) {
    if (payload.size() < 2) return 1005;
    if (reason) reason->assign(payload.begin() + 2, payload.end());
    return static_cast<uint16_t>((payload[0] << 8) | payload[1]);
}

std::string closeText(uint16_t code, const std::string& reason) {
    switch (code) {
        case kCloseEncryptionRequired: return "the server accepts only encrypted connections (Project Settings > Network > Security)";
        case kCloseEncryptionOff: return "the server does not encrypt connections and this client requires it (Project Settings > Network > Security)";
        case kCloseHandshake: return "the encrypted handshake failed";
        case kCloseFull: return "the server is full";
        case kCloseSlow: return "the connection was too slow for the server";
        case 1000:
        case 1001:
        case 1005: return reason;
        case 1006: return reason.empty() ? std::string("the connection was lost") : reason;
        default: return reason.empty() ? "closed (" + std::to_string(code) + ")" : reason;
    }
}

}  // namespace me::ws
