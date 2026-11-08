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
};

// Listens for clients. Connection ids are assigned by the transport (1, 2, 3, ...).
std::unique_ptr<ITransport> listenEnet(const EnetServerSettings& settings, std::string* error = nullptr);

// Connects to a server. The connection to the server is always ConnectionId 1. A Connected
// event arrives once the handshake succeeded, Disconnected if it failed or timed out.
std::unique_ptr<ITransport> connectEnet(const std::string& host, uint16_t port, std::string* error = nullptr);

}  // namespace me
