#pragma once
// Real network transport: UDP through ENet (reliable ordered channel + unreliable channel,
// fragmentation, connection timeouts). Used by the game server and the game client; the
// editor's play mode uses LoopbackNetwork instead.
#include <cstdint>
#include <array>
#include <memory>
#include <optional>
#include <string>

#include "me/net/PortMapping.h"
#include "me/net/SecureChannel.h"
#include "me/net/Transport.h"

namespace me {

struct EnetServerSettings {
    uint16_t port = 7777;
    uint32_t maxClients = 512;  // connections at once (UINT32_MAX: as many as ENet takes, 4095)
    std::string bindAddress;  // empty = all interfaces, IPv4 and IPv6; "127.0.0.1" / "::1" = this machine only
    // Limits against a peer that floods the server (docs/design/network-security.md):
    uint32_t maxConnectionsPerAddress = 16;      // connections from one IP address at once (IPv6: one /64 network; 0: no limit)
    size_t maxMessageBytes = 512 * 1024;         // a bigger incoming message is dropped (ENet default: 32 MB)
    size_t maxWaitingBytes = 4 * 1024 * 1024;    // received data of one peer waiting to be read (ENet default: 32 MB)
    // Encryption (SecureChannel.h): every connection starts with a key exchange and every packet is sealed. A client
    // that sends plaintext is refused, and so is a client that wants encryption from a server without it.
    bool encrypt = true;
    // The seed of the server's identity key (it signs the key exchange; clients that were given its public key check
    // it). None: a new key every start (encrypted, but clients cannot verify the server).
    std::optional<std::array<uint8_t, 32>> identitySeed;
    // Host co-op over the internet (Rendezvous.h): "host[:port]" of a rendezvous service. The server registers there,
    // gets a join code (reach()) and punches through its router toward every friend who joins with the code. Empty:
    // none (friends need the address: a LAN, port mapping, port forwarding).
    std::string rendezvous;
    bool relay = true;  // friends whose router does not let a direct path through may come through the service's relay
};

struct EnetClientSettings {
    bool encrypt = true;                  // must match the server's setting
    std::optional<PublicKey> serverKey;   // the server's identity key: another key is refused (none: not checked)
};

// Listens for clients. Connection ids are assigned by the transport (1, 2, 3, ...). A connection the
// server closes (disconnect) gets a Disconnected event right away, as from LoopbackNetwork.
// identity: receives the server's public identity key (zeros without encryption).
std::unique_ptr<ITransport> listenEnet(const EnetServerSettings& settings, std::string* error = nullptr, PublicKey* identity = nullptr);

// Connects to a server: a host name, an IPv4 or an IPv6 address. A name with several addresses is tried in the system's
// order, the next one after a quarter of a second without an answer. The connection to the server is always ConnectionId 1. A Connected
// event arrives once the handshake (and the key exchange) succeeded, Disconnected if it failed or timed out; a
// Disconnected's data may hold the reason for people (UTF-8: a wrong server key, an encryption mismatch).
std::unique_ptr<ITransport> connectEnet(const std::string& host, uint16_t port, std::string* error = nullptr);
std::unique_ptr<ITransport> connectEnet(const std::string& host, uint16_t port, const EnetClientSettings& settings, std::string* error = nullptr);

// Joins a host co-op game by its code (EnetServerSettings::rendezvous): asks the rendezvous service for the host's
// addresses, punches a path through both routers and connects over it, or through the service's relay when no
// direct path works. The transport works like connectEnet's (connection 1; Disconnected with a reason when it fails).
// Without a server key in `settings` the host's key comes from the service.
struct EnetJoinSettings {
    std::string rendezvous;  // "host[:port]" of the service (the same as the host's)
    std::string code;        // what the host's player sees ("K7QM2X"; case, spaces and dashes do not matter)
    bool punch = true;       // try a direct path first (false: the relay at once)
    bool relay = true;       // fall back to the relay
    double punchSeconds = 2.5;  // how long to try a direct path
};
std::unique_ptr<ITransport> joinEnet(const EnetJoinSettings& join, const EnetClientSettings& settings, std::string* error = nullptr);

// A server transport that also asks the router to forward its port (PortMapping.h) while it exists: host co-op. The
// result is logged when it is known (the address friends can use).
std::unique_ptr<ITransport> withPortMapping(std::unique_ptr<ITransport> transport, PortMappingOptions options);

}  // namespace me
