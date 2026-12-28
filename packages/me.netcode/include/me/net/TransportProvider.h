#pragma once
// Another way for players to reach each other than an address on the internet: the network of a platform the player is
// signed in to (Steam: package me.steam). A package's runtime object derives from ITransportProvider and the game client
// finds it (PackageSet::each); me.netcode knows no platform. Docs: docs/design/steam-and-discord.md.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "me/net/Transport.h"

namespace me {

// What a provider's listening transport has to keep to.
struct TransportListenOptions {
    uint32_t maxConnections = UINT32_MAX;  // at once, handshakes included
    size_t maxMessageBytes = 512 * 1024;   // a longer message from a player ends their connection
};

class ITransportProvider {
public:
    virtual ~ITransportProvider() = default;
    // Addresses "<scheme>:<rest>" are its own ("steam" for "steam:76561197960287930").
    virtual std::string_view scheme() const = 0;
    // Joins a player at such an address. Null with the reason in `error` (the platform is not running, a broken address).
    virtual std::unique_ptr<ITransport> connect(const std::string& address, std::string* error) = 0;
    // Host co-op: takes friends over the platform's network, beside UDP. Its reach() gives platformAddress. Null when the
    // platform is not there: `error` stays empty when that is nothing worth a warning (the player does not use it).
    virtual std::unique_ptr<ITransport> listen(const TransportListenOptions& options, std::string* error) = 0;
};

// The provider an address belongs to, or null (host:port, ws://, code:).
ITransportProvider* transportProviderFor(const std::vector<ITransportProvider*>& providers, std::string_view address);

// Several server transports as one (friends over UDP and over Steam in the same game): connections get ids of its own, and
// reach() joins what the parts know. Parts that are null are left out; null when none is left.
std::unique_ptr<ITransport> mergeServerTransports(std::vector<std::unique_ptr<ITransport>> parts);

}  // namespace me
