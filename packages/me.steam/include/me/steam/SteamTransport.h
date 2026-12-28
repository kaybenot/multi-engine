#pragma once
// Players joined over Steam's own network (ISteamNetworkingSockets, player to player): the address is a SteamID, Steam finds
// a way through routers or relays, encrypts, and proves who is on the other side. Docs: docs/design/steam-and-discord.md.
#include <memory>
#include <string>
#include <string_view>

#include "me/net/TransportProvider.h"

namespace me::steam {

inline constexpr std::string_view kScheme = "steam";

// "steam:76561197960287930" -> the SteamID64; 0: not such an address.
uint64_t steamIdOf(std::string_view address);

// A server transport for the friends of the signed-in player. Null with the reason when Steam does not run.
std::unique_ptr<ITransport> listenSteam(const TransportListenOptions& options, bool friendsOnly, std::string* error);
// A client transport to the game of a player.
std::unique_ptr<ITransport> connectSteam(uint64_t steamId, std::string* error);

}  // namespace me::steam
