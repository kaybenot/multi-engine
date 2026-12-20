#pragma once
// Real network transport: UDP through ENet (reliable ordered channel + unreliable channel,
// fragmentation, connection timeouts). Used by the game server and the game client; the
// editor's play mode uses LoopbackNetwork instead.
#include <cstdint>
#include <memory>
#include <string>

#include "me/net/Transport.h"

namespace me {

struct EnetServerSettings {
    uint16_t port = 7777;
    uint32_t maxClients = 512;
    std::string bindAddress;  // empty = all interfaces; "127.0.0.1" = this machine only
    // Limits against a peer that floods the server (docs/design/network-security.md):
    uint32_t maxConnectionsPerAddress = 16;      // connections from one IP address at once (0: no limit)
    size_t maxMessageBytes = 512 * 1024;         // a bigger incoming message is dropped (ENet default: 32 MB)
    size_t maxWaitingBytes = 4 * 1024 * 1024;    // received data of one peer waiting to be read (ENet default: 32 MB)
};

// Listens for clients. Connection ids are assigned by the transport (1, 2, 3, ...). A connection the
// server closes (disconnect) gets a Disconnected event right away, as from LoopbackNetwork.
std::unique_ptr<ITransport> listenEnet(const EnetServerSettings& settings, std::string* error = nullptr);

// Connects to a server. The connection to the server is always ConnectionId 1. A Connected
// event arrives once the handshake succeeded, Disconnected if it failed or timed out.
std::unique_ptr<ITransport> connectEnet(const std::string& host, uint16_t port, std::string* error = nullptr);

}  // namespace me
