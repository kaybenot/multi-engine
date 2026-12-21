#pragma once
// Encryption of a connection (docs/design/network-security.md, stage 2): a key exchange when the connection starts,
// then every packet sealed. Used by the transports around their packets (me.net.enet, me.net.websocket); it knows nothing
// about them, so it can be tested on its own. Part of me.netcode, so every transport has it.
//
//   client -> server  ClientHello  [0xE1][version][ephemeral X25519 key 32][random 32]
//   server -> client  ServerHello  [0xE2][version][ephemeral X25519 key 32][random 32][identity Ed25519 key 32][signature 64]
//   either            Data         [0xE3][counter u64 LE][tag 16][ciphertext]
//
// The signature (EdDSA, the server's long-term identity key) covers both hellos, so a client that knows the server's
// key (pinned) cannot be talked to by anyone else; one that does not know it still gets an encrypted connection, only
// not a verified one. Keys: BLAKE2b keyed with the X25519 secret over both hellos, one key per direction.
// Packets: XChaCha20-Poly1305, the nonce is the packet's counter and channel; a reliable channel must deliver them
// in order, an unreliable one may lose and reorder them within a window of 256 (replays are dropped).
// First bytes 0xE1..0xE3 never start a plaintext message of the engine (message types are below 0x40).
#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace me {

using PublicKey = std::array<uint8_t, 32>;

// Fills `out` from the operating system's secure random source. False if it failed (nothing should go on then).
bool secureRandom(std::span<uint8_t> out);
// Lower-case hex, and back (false: not 2 * out.size() hex digits).
std::string toHex(std::span<const uint8_t> bytes);
bool fromHex(std::string_view hex, std::span<uint8_t> out);

// A server's long-term key pair (EdDSA over Curve25519 with BLAKE2b, Monocypher). The seed is what to keep secret.
struct IdentityKey {
    std::array<uint8_t, 32> seed{};
    std::array<uint8_t, 64> secret{};
    PublicKey publicKey{};

    static IdentityKey fromSeed(const std::array<uint8_t, 32>& seed);
    static bool generate(IdentityKey& out);
    // The key kept in `secretFile` (the seed in hex), or a new one written there (readable by this user only, where the
    // system allows) with its public key in `publicFile` for people to give clients. created: it was new.
    static bool loadOrCreate(const std::filesystem::path& secretFile, const std::filesystem::path& publicFile, IdentityKey& out,
                             bool* created = nullptr, std::string* error = nullptr);
    ~IdentityKey();
};

class SecureChannel {
public:
    static constexpr uint8_t kVersion = 1;
    static constexpr uint8_t kClientHello = 0xE1;
    static constexpr uint8_t kServerHello = 0xE2;
    static constexpr uint8_t kData = 0xE3;
    static constexpr size_t kOverhead = 1 + 8 + 16;  // bytes a sealed packet adds
    static constexpr size_t kClientHelloSize = 2 + 32 + 32;
    static constexpr size_t kServerHelloSize = 2 + 32 + 32 + 32 + 64;

    SecureChannel() = default;
    ~SecureChannel();
    SecureChannel(const SecureChannel&) = delete;
    SecureChannel& operator=(const SecureChannel&) = delete;

    static bool isHandshake(std::span<const uint8_t> packet) { return !packet.empty() && (packet[0] == kClientHello || packet[0] == kServerHello); }
    static bool isSealed(std::span<const uint8_t> packet) { return !packet.empty() && packet[0] == kData; }

    // Client: the first packet to send (empty: no secure random numbers).
    std::vector<uint8_t> clientHello();
    // Server: answers a ClientHello, signed with `identity`. Empty: not a valid ClientHello (or another version).
    std::vector<uint8_t> acceptClientHello(std::span<const uint8_t> hello, const IdentityKey& identity);

    enum class Verified : uint8_t { Yes, NotChecked, Failed };
    // Client: takes the server's answer. pinned: the server's identity key the client was given (null: not known;
    // the connection is encrypted but the server is not verified). Failed: a bad answer, a bad signature or another key.
    Verified acceptServerHello(std::span<const uint8_t> hello, const PublicKey* pinned, std::string* error = nullptr);

    bool ready() const { return ready_; }
    const PublicKey& serverIdentity() const { return serverIdentity_; }  // client, after acceptServerHello

    // A packet for `channel` (the transport's channel number: the nonce and the replay check are per channel).
    std::vector<uint8_t> seal(uint8_t channel, std::span<const uint8_t> plain);
    // False: not a sealed packet of this connection (forged, damaged, replayed, too old, or before ready()).
    // reliable: the channel delivers in order (a counter must follow the previous one exactly).
    bool open(uint8_t channel, bool reliable, std::span<const uint8_t> packet, std::vector<uint8_t>& plain);

    static constexpr size_t kChannels = 4;

private:
    void deriveKeys(const uint8_t shared[32], std::span<const uint8_t> clientHello, std::span<const uint8_t> serverHelloSigned,
                    bool client);

    bool ready_ = false;
    std::array<uint8_t, 32> ephemeralSecret_{};
    std::vector<uint8_t> sentHello_;  // the client's ClientHello (the transcript)
    std::array<uint8_t, 32> sendKey_{}, receiveKey_{};
    PublicKey serverIdentity_{};
    uint64_t sendCounter_[kChannels]{};
    struct Window {
        uint64_t newest = 0;   // the highest counter taken (counters start at 1)
        uint64_t seen[4]{};    // bit i: newest - i was taken (256 bits)
    };
    Window receive_[kChannels];
};

}  // namespace me
