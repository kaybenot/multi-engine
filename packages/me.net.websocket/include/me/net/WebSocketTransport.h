#pragma once
// Game connections over WebSocket (RFC 6455): how a game in a browser reaches a dedicated server, which cannot take
// UDP from a page (docs/design/web-builds.md, "Networking"). The server listens for browsers beside its UDP port
// (Project Settings > Network > WebSocket); both kinds of players are in the same game.
//
// A game message is one binary WebSocket message: [channel u8][bytes]. Both channels arrive in order and complete
// (TCP): an unreliable message is only dropped by the server when a slow connection has too much waiting to be sent,
// so a browser player's snapshots are not delayed behind old ones. Encryption is the same as over UDP (SecureChannel:
// key exchange, sealed messages, the server's identity key), so ws:// is safe for the game's traffic; wss:// (needed by
// pages served over https) comes from a TLS proxy in front of the server (nginx, Caddy), which passes it on as ws://.
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "me/net/SecureChannel.h"
#include "me/net/Transport.h"

namespace me {

struct WebSocketServerSettings {
    uint16_t port = 7778;
    std::string bindAddress;  // empty = all interfaces; "127.0.0.1" = this machine only
    uint32_t maxClients = 512;  // open connections (players and handshakes)
    uint32_t maxConnectionsPerAddress = 16;  // from one IP address at once (0: no limit)
    size_t maxMessageBytes = 512 * 1024;     // a bigger incoming message closes the connection
    size_t maxQueuedBytes = 8 * 1024 * 1024;  // data waiting to be sent to a slow connection before it is closed
    size_t unreliableQueueLimit = 256 * 1024;  // above this much waiting, unreliable messages to it are dropped
    // Pages a browser may connect from (the Origin header, "https://game.example.com"). Empty: any page; a native client
    // sends none and is always let in.
    std::vector<std::string> allowedOrigins;
    bool encrypt = true;  // as EnetServerSettings::encrypt (SecureChannel.h)
    std::optional<std::array<uint8_t, 32>> identitySeed;  // the server's identity (none: a new key every start)
    float handshakeSeconds = 10.0f;  // the HTTP upgrade and the key exchange must be done by then
    float idleSeconds = 30.0f;       // a connection that sends nothing (not even a pong) for this long is closed
};

struct WebSocketClientSettings {
    bool encrypt = true;                 // must match the server's setting
    std::optional<PublicKey> serverKey;  // the server's identity key: another key is refused (none: not checked)
};

// Listens for clients (not in a browser: a page cannot listen). Connection ids are assigned by the transport (1, 2, ...).
// A connection the server closes gets a Disconnected event right away, as from the other transports.
// identity: receives the server's public identity key (zeros without encryption); port: the port it listens on (settings
// port 0: one the system picked).
std::unique_ptr<ITransport> listenWebSocket(const WebSocketServerSettings& settings, std::string* error = nullptr, PublicKey* identity = nullptr,
                                            uint16_t* port = nullptr);

// Connects to "ws://host[:port][/path]" (in a browser also "wss://..."; natively only ws://). The connection to the
// server is ConnectionId 1: Connected once the upgrade (and the key exchange) succeeded, Disconnected with a reason for
// people when it failed or closed.
std::unique_ptr<ITransport> connectWebSocket(const std::string& url, const WebSocketClientSettings& settings, std::string* error = nullptr);

// The URL a client uses for a server address: "ws://..." and "wss://..." stay as they are; "host" or "host:port" becomes
// ws://host:<webSocketPort>/ (secure: wss://, which a page served over https needs; the UDP port of "host:port" is not
// the WebSocket one, so it is replaced).
std::string webSocketUrl(const std::string& address, uint16_t webSocketPort, bool secure);

}  // namespace me
