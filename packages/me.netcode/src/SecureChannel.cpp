#include "me/net/SecureChannel.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

#include <monocypher.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#elif defined(__EMSCRIPTEN__)
#include <unistd.h>  // getentropy: the browser's crypto.getRandomValues (Node.js: crypto.randomFillSync)
#elif defined(__linux__)
#include <sys/random.h>
#include <unistd.h>
#include <cerrno>
#else
#include <stdlib.h>  // arc4random_buf (macOS, BSD)
#endif

namespace me {

namespace {

constexpr char kSignContext[] = "MultiEngine net v1 server hello";
constexpr char kKeyContext[] = "MultiEngine net v1 keys";
constexpr size_t kSignedPart = SecureChannel::kServerHelloSize - 64;  // the ServerHello without its signature

void putU64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
uint64_t getU64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(p[i]) << (8 * i);
    return v;
}
void makeNonce(uint8_t nonce[24], uint64_t counter, uint8_t channel) {
    std::memset(nonce, 0, 24);
    putU64(nonce, counter);
    nonce[8] = channel;
}

// The window of an unreliable channel: true if `counter` is new (and marks it taken), false for a replay or one too old.
bool takeCounter(uint64_t& newest, uint64_t seen[4], uint64_t counter, bool commit) {
    if (counter == 0) return false;
    if (counter > newest) {
        if (!commit) return true;
        const uint64_t shift = counter - newest;
        if (shift >= 256) {
            seen[0] = seen[1] = seen[2] = seen[3] = 0;
        } else {
            for (uint64_t s = 0; s < shift; ++s) {  // shift the 256-bit set left by one, `shift` times (shift < 256)
                seen[3] = (seen[3] << 1) | (seen[2] >> 63);
                seen[2] = (seen[2] << 1) | (seen[1] >> 63);
                seen[1] = (seen[1] << 1) | (seen[0] >> 63);
                seen[0] <<= 1;
            }
        }
        seen[0] |= 1;
        newest = counter;
        return true;
    }
    const uint64_t back = newest - counter;
    if (back >= 256) return false;
    const uint64_t bit = uint64_t{1} << (back % 64);
    if (seen[back / 64] & bit) return false;
    if (commit) seen[back / 64] |= bit;
    return true;
}

}  // namespace

bool secureRandom(std::span<uint8_t> out) {
    if (out.empty()) return true;
#if defined(_WIN32)
    return BCryptGenRandom(nullptr, out.data(), static_cast<ULONG>(out.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#elif defined(__EMSCRIPTEN__)
    for (size_t done = 0; done < out.size(); done += 256)  // getentropy gives at most 256 bytes a call
        if (getentropy(out.data() + done, std::min<size_t>(256, out.size() - done)) != 0) return false;
    return true;
#elif defined(__linux__)
    size_t done = 0;
    while (done < out.size()) {
        const ssize_t n = getrandom(out.data() + done, out.size() - done, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
#else
    arc4random_buf(out.data(), out.size());
    return true;
#endif
}

std::string toHex(std::span<const uint8_t> bytes) {
    static const char* digits = "0123456789abcdef";
    std::string s;
    s.reserve(bytes.size() * 2);
    for (uint8_t b : bytes) {
        s.push_back(digits[b >> 4]);
        s.push_back(digits[b & 15]);
    }
    return s;
}

bool fromHex(std::string_view hex, std::span<uint8_t> out) {
    if (hex.size() != out.size() * 2) return false;
    auto value = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < out.size(); ++i) {
        const int hi = value(hex[2 * i]), lo = value(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>(hi * 16 + lo);
    }
    return true;
}

// ---------------------------------------------------------------- identity

IdentityKey IdentityKey::fromSeed(const std::array<uint8_t, 32>& seed) {
    IdentityKey k;
    k.seed = seed;
    std::array<uint8_t, 32> scratch = seed;  // crypto_eddsa_key_pair wipes the seed it is given
    crypto_eddsa_key_pair(k.secret.data(), k.publicKey.data(), scratch.data());
    return k;
}

bool IdentityKey::generate(IdentityKey& out) {
    std::array<uint8_t, 32> seed{};
    if (!secureRandom(seed)) return false;
    out = fromSeed(seed);
    crypto_wipe(seed.data(), seed.size());
    return true;
}

bool IdentityKey::loadOrCreate(const std::filesystem::path& secretFile, const std::filesystem::path& publicFile, IdentityKey& out,
                               bool* created, std::string* error) {
    namespace fs = std::filesystem;
    if (created) *created = false;
    std::error_code ec;
    if (fs::exists(secretFile, ec)) {
        std::ifstream in(secretFile, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), {});
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
        std::array<uint8_t, 32> seed{};
        const bool ok = fromHex(text, seed);
        crypto_wipe(text.data(), text.size());
        if (!ok) {
            if (error) *error = secretFile.filename().string() + ": not a key (64 hex digits)";
            return false;
        }
        out = fromSeed(seed);
        crypto_wipe(seed.data(), seed.size());
    } else {
        if (!generate(out)) {
            if (error) *error = "no secure random numbers for a new key";
            return false;
        }
        std::string hex = toHex(out.seed);
        {
            std::ofstream file(secretFile, std::ios::binary | std::ios::trunc);
            file << hex << "\n";
            if (!file) {
                crypto_wipe(hex.data(), hex.size());
                if (error) *error = "cannot write " + secretFile.string();
                return false;
            }
        }
        crypto_wipe(hex.data(), hex.size());
        fs::permissions(secretFile, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
        if (created) *created = true;
    }
    if (!publicFile.empty()) std::ofstream(publicFile, std::ios::binary | std::ios::trunc) << toHex(out.publicKey) << "\n";
    return true;
}

IdentityKey::~IdentityKey() {
    crypto_wipe(seed.data(), seed.size());
    crypto_wipe(secret.data(), secret.size());
}

// ---------------------------------------------------------------- channel

SecureChannel::~SecureChannel() {
    crypto_wipe(ephemeralSecret_.data(), ephemeralSecret_.size());
    crypto_wipe(sendKey_.data(), sendKey_.size());
    crypto_wipe(receiveKey_.data(), receiveKey_.size());
}

std::vector<uint8_t> SecureChannel::clientHello() {
    std::vector<uint8_t> hello(kClientHelloSize);
    hello[0] = kClientHello;
    hello[1] = kVersion;
    if (!secureRandom(ephemeralSecret_) || !secureRandom(std::span<uint8_t>(hello.data() + 34, 32))) return {};
    crypto_x25519_public_key(hello.data() + 2, ephemeralSecret_.data());
    sentHello_ = hello;
    return hello;
}

std::vector<uint8_t> SecureChannel::acceptClientHello(std::span<const uint8_t> hello, const IdentityKey& identity) {
    if (ready_ || hello.size() != kClientHelloSize || hello[0] != kClientHello || hello[1] != kVersion) return {};
    std::vector<uint8_t> answer(kServerHelloSize);
    answer[0] = kServerHello;
    answer[1] = kVersion;
    std::array<uint8_t, 32> secret{};
    if (!secureRandom(secret) || !secureRandom(std::span<uint8_t>(answer.data() + 34, 32))) return {};
    crypto_x25519_public_key(answer.data() + 2, secret.data());
    std::memcpy(answer.data() + 66, identity.publicKey.data(), 32);
    // signature over the context, the client's hello and this answer up to here
    std::vector<uint8_t> signedBytes(kSignContext, kSignContext + sizeof(kSignContext));
    signedBytes.insert(signedBytes.end(), hello.begin(), hello.end());
    signedBytes.insert(signedBytes.end(), answer.begin(), answer.begin() + kSignedPart);
    crypto_eddsa_sign(answer.data() + kSignedPart, identity.secret.data(), signedBytes.data(), signedBytes.size());

    uint8_t shared[32];
    crypto_x25519(shared, secret.data(), hello.data() + 2);
    crypto_wipe(secret.data(), secret.size());
    deriveKeys(shared, hello, std::span<const uint8_t>(answer.data(), kSignedPart), false);
    crypto_wipe(shared, sizeof(shared));
    return answer;
}

SecureChannel::Verified SecureChannel::acceptServerHello(std::span<const uint8_t> hello, const PublicKey* pinned, std::string* error) {
    auto fail = [&](const char* why) {
        if (error) *error = why;
        return Verified::Failed;
    };
    if (ready_ || sentHello_.empty()) return fail("an unexpected handshake answer");
    if (hello.size() != kServerHelloSize || hello[0] != kServerHello) return fail("a malformed handshake answer");
    if (hello[1] != kVersion) return fail("the server uses another version of the encryption");
    std::memcpy(serverIdentity_.data(), hello.data() + 66, 32);
    std::vector<uint8_t> signedBytes(kSignContext, kSignContext + sizeof(kSignContext));
    signedBytes.insert(signedBytes.end(), sentHello_.begin(), sentHello_.end());
    signedBytes.insert(signedBytes.end(), hello.begin(), hello.begin() + kSignedPart);
    if (crypto_eddsa_check(hello.data() + kSignedPart, serverIdentity_.data(), signedBytes.data(), signedBytes.size()) != 0)
        return fail("the server's handshake signature is not valid");
    if (pinned && crypto_verify32(pinned->data(), serverIdentity_.data()) != 0)
        return fail("the server's key is not the one this client was given (another server, or someone in between)");
    uint8_t shared[32];
    crypto_x25519(shared, ephemeralSecret_.data(), hello.data() + 2);
    crypto_wipe(ephemeralSecret_.data(), ephemeralSecret_.size());
    // An all-zero secret: the server sent a low-order point (no real key exchange).
    uint8_t zero[32] = {};
    if (crypto_verify32(shared, zero) == 0) return fail("a malformed handshake answer");
    deriveKeys(shared, sentHello_, std::span<const uint8_t>(hello.data(), kSignedPart), true);
    crypto_wipe(shared, sizeof(shared));
    return pinned ? Verified::Yes : Verified::NotChecked;
}

void SecureChannel::deriveKeys(const uint8_t shared[32], std::span<const uint8_t> clientHello, std::span<const uint8_t> serverHello,
                               bool client) {
    crypto_blake2b_ctx ctx;
    crypto_blake2b_keyed_init(&ctx, 64, shared, 32);
    crypto_blake2b_update(&ctx, reinterpret_cast<const uint8_t*>(kKeyContext), sizeof(kKeyContext));
    crypto_blake2b_update(&ctx, clientHello.data(), clientHello.size());
    crypto_blake2b_update(&ctx, serverHello.data(), serverHello.size());
    uint8_t keys[64];
    crypto_blake2b_final(&ctx, keys);
    // the first half: client -> server, the second: server -> client
    std::memcpy(client ? sendKey_.data() : receiveKey_.data(), keys, 32);
    std::memcpy(client ? receiveKey_.data() : sendKey_.data(), keys + 32, 32);
    crypto_wipe(keys, sizeof(keys));
    ready_ = true;
}

std::vector<uint8_t> SecureChannel::seal(uint8_t channel, std::span<const uint8_t> plain) {
    if (!ready_ || channel >= kChannels) return {};
    std::vector<uint8_t> out(kOverhead + plain.size());
    const uint64_t counter = ++sendCounter_[channel];
    out[0] = kData;
    putU64(out.data() + 1, counter);
    uint8_t nonce[24];
    makeNonce(nonce, counter, channel);
    const uint8_t ad[2] = {kData, channel};
    crypto_aead_lock(out.data() + kOverhead, out.data() + 9, sendKey_.data(), nonce, ad, sizeof(ad), plain.data(), plain.size());
    return out;
}

bool SecureChannel::open(uint8_t channel, bool reliable, std::span<const uint8_t> packet, std::vector<uint8_t>& plain) {
    if (!ready_ || channel >= kChannels || packet.size() < kOverhead || packet[0] != kData) return false;
    const uint64_t counter = getU64(packet.data() + 1);
    Window& w = receive_[channel];
    if (reliable ? counter != w.newest + 1 : !takeCounter(w.newest, w.seen, counter, false)) return false;
    uint8_t nonce[24];
    makeNonce(nonce, counter, channel);
    const uint8_t ad[2] = {kData, channel};
    plain.resize(packet.size() - kOverhead);
    if (crypto_aead_unlock(plain.data(), packet.data() + 9, receiveKey_.data(), nonce, ad, sizeof(ad), packet.data() + kOverhead,
                           plain.size()) != 0) {
        plain.clear();
        return false;
    }
    if (reliable) {
        w.newest = counter;
    } else {
        takeCounter(w.newest, w.seen, counter, true);
    }
    return true;
}

}  // namespace me
