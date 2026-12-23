#pragma once
// NAT traversal for host co-op (docs/design/network-security.md, section 6): a rendezvous service introduces a player
// who hosts a game to friends who join it with a short code, so both sides can punch a hole through their routers
// (UDP hole punching), and relays the game's packets when no direct path works (symmetric or carrier-grade NAT).
//
// One small UDP service does all of it. It sees each side's public address (what a STUN server would say), passes
// the addresses between the host and a guest, and, for a guest who cannot reach the host, forwards packets through a
// port of its own (like TURN). The game's side runs on the game's own ENet socket (EnetTransport.cpp: listenEnet with
// EnetServerSettings::rendezvous, joinEnet), so the router mapping the service saw is the one the game uses. The
// game's packets stay encrypted end to end (SecureChannel): the relay only forwards them.
//
// The service is the program MultiEngineRendezvous (runtime/rendezvous); RendezvousServer is all of it, for tests too.
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace me::rendezvous {

inline constexpr uint16_t kDefaultPort = 7790;

// Every packet of the protocol starts with these four bytes. An ENet packet never does: 0xFFFF as ENet's first two
// bytes would be peer id 0xFFF (only a connection request has it) with session bits and the compressed flag, which
// a connection request never has. So the protocol shares the game's socket with ENet.
inline constexpr std::array<uint8_t, 4> kMagic = {0xFF, 0xFF, 'M', 'R'};
inline constexpr uint8_t kVersion = 2;  // 2: IPv6 addresses; the service and the games must have the same

enum class Type : uint8_t {
    Register = 1,  // host -> service (every few seconds: also keeps the router's mapping): the host's own token, code (once known), key, mapped and local addresses
    Registered,    // service -> host: code, token, the host's public address
    Unregister,    // host -> service: token (the game was closed)
    Join,          // guest -> service: code, nonce, local addresses (repeated until a path is found)
    JoinInfo,      // service -> guest: nonce, the host's addresses, its key, relay flag
    Introduce,     // service -> host: nonce, the guest's addresses
    Punch,         // host <-> guest, directly: nonce
    PunchAck,      // the answer to a Punch: nonce (a path in both directions works)
    RelayRequest,  // guest -> service: code, nonce
    RelayOffer,    // service -> guest and host: nonce, relay port, relay token
    RelayBind,     // guest / host -> the relay port: relay token, role
    RelayBound,    // relay port -> guest / host: relay token, role
    Error,         // service -> guest / host: nonce, error
};

enum class Error : uint8_t {
    None = 0,
    UnknownCode,  // no game with this code (closed, or a typo)
    Full,         // the service has no room for another game / relay
    NoRelay,      // the service or the host does not relay
    TooMany,      // too many requests from this address
    BadToken,     // a host refreshing a code that is not its own
};
const char* errorText(Error error);

// flags
inline constexpr uint8_t kFlagRelay = 1;  // Register: guests may come through the relay; JoinInfo: the relay is available
inline constexpr uint8_t kFlagHost = 2;   // RelayBind / RelayBound: the host's side (else the guest's)

// An IPv4 or IPv6 address and a port.
struct Endpoint {
    std::array<uint8_t, 16> ip{};  // network byte order; IPv4 as ::ffff:a.b.c.d (what a dual-stack socket reports); zeros: none
    uint16_t port = 0;
    static Endpoint v4(uint32_t address, uint16_t port);  // host byte order
    bool isV4() const;
    bool valid() const;  // has an address and a port
    bool operator==(const Endpoint&) const = default;
};
std::string toString(const Endpoint& e);  // "203.0.113.5:7777", "[2001:db8::5]:7777"

// What one player's address limits count by: an IPv4 address, or the /64 network of an IPv6 address (a home gets at
// least a whole /64, so single IPv6 addresses cost an attacker nothing).
std::array<uint8_t, 16> addressGroup(const Endpoint& e);

// Every address a host or a guest may be reached at. The other side tries all of them and takes the first that answers.
struct Addresses {
    Endpoint public4, public6;  // what the service saw (behind the router's NAT for IPv4)
    Endpoint mapped;            // the port the host's router forwards (PortMapping.h)
    Endpoint local4, local6;    // the machine's own: the same LAN; IPv6 usually has no NAT, so local6 works from anywhere
    void setPublic(const Endpoint& seen) { (seen.isV4() ? public4 : public6) = seen; }
    std::vector<Endpoint> candidates() const;  // the valid ones, each once
    bool operator==(const Addresses&) const = default;
};

using Token = std::array<uint8_t, 16>;

// Every message has the same fixed layout (164 bytes): an answer is never bigger than the request, so the service
// cannot be used to amplify a flood.
struct Message {
    Type type = Type::Register;
    uint8_t flags = 0;
    Error error = Error::None;
    std::string code;  // up to 8 characters
    Token token{};
    uint64_t nonce = 0;  // one join attempt of a guest
    Addresses addresses;
    std::array<uint8_t, 32> identity{};  // the host's public identity key (SecureChannel.h; zeros: not encrypted)
    uint16_t relayPort = 0;
};
inline constexpr size_t kMessageSize = 164;

std::vector<uint8_t> encode(const Message& m);
bool decode(std::span<const uint8_t> packet, Message& out);  // false: not a message of this protocol (or another version)
bool isProtocolPacket(std::span<const uint8_t> packet);

// Join codes: 6 characters without look-alikes (no 0/O, 1/I/L). normalizeCode makes what a player typed comparable:
// upper case, spaces and dashes gone; "" when it cannot be a code.
inline constexpr std::string_view kCodeAlphabet = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
inline constexpr size_t kCodeLength = 6;
std::string normalizeCode(std::string_view typed);

struct ServerOptions {
    uint16_t port = kDefaultPort;
    std::string bindAddress;  // empty: every interface, IPv4 and IPv6
    bool relay = true;        // forward packets for guests who cannot reach a host directly
    // The relay's ports, one per guest (open them in the firewall); 0, 0: any free port.
    uint16_t relayPortFirst = 0, relayPortLast = 0;
    // Limits against abuse, all up to whoever runs the service (MultiEngineRendezvous has an option for each). 0: none.
    uint32_t maxGames = 4096;
    uint32_t maxGamesPerAddress = 8;   // hosts behind one public IP address (IPv6: one /64 network)
    uint32_t maxRelays = 1024;
    uint32_t maxRelaysPerGame = 32;    // friends of one host who need the relay
    uint32_t relayBytesPerSecond = 512 * 1024;  // each direction of one relay; more is dropped
    float requestsPerSecond = 10.0f;            // Join / RelayRequest from one IP address (a wrong code counts 3)
    float requestBurst = 20.0f;
    double gameTimeout = 45.0;    // s without Register: the game is gone
    double relayIdleTimeout = 30.0;  // s without a packet: the relay port is closed
};

struct ServerStats {
    size_t games = 0;
    size_t relays = 0;
    uint64_t relayedPackets = 0;
    uint64_t relayedBytes = 0;
    uint64_t droppedPackets = 0;  // over a relay's rate, unknown senders, malformed
};

class Server {
public:
    Server();
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    bool start(const ServerOptions& options, std::string* error = nullptr);
    // Answers everything waiting on the sockets, forwards relayed packets, forgets games and relays that went quiet.
    // Never blocks.
    void update();
    // Waits until a packet arrives on any socket, at most `ms`.
    void wait(int ms);
    uint16_t port() const;  // the port it listens on (start with port 0: a free one)
    ServerStats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace me::rendezvous
