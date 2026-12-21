#pragma once
// Player authentication in the handshake (docs/design/accounts-and-auth.md).
//
// The netcode only knows the states of a connection and these interfaces; who a player is gets
// decided elsewhere (package me.auth, in C#: providers such as Steam, OpenID Connect, the engine's
// own tickets). Without an authenticator the server takes everyone, as it did before.
//
// Server: Hello(provider, credential) -> IServerAuthenticator::begin (returns at once) ->
// ServerHost::completeAuth (any thread, any time later) -> Welcome or Reject.
// Client: ClientHost asks its ICredentialSource for a credential before it connects (the game's
// code runs meanwhile, e.g. a login screen), then sends Hello with it.
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "me/core/Types.h"

namespace me {

// Who a connection belongs to, once authenticated.
struct PlayerAccount {
    std::string accountId;    // stable, prefixed by the provider: "steam:7656119...", "oidc:issuer|sub", "me:<guid>"
    std::string displayName;  // for people (may change between sessions)
    std::string provider;     // the provider that verified it ("steam", "oidc", "ticket", "dev", ...)
    std::string claimsJson;   // more facts from the provider, a JSON object of strings ("{}" if none)
};

// Machine-readable reasons of Reject (the client translates them; `reason` is the detail).
namespace reject {
inline constexpr const char* kVersion = "version";                      // protocol version mismatch
inline constexpr const char* kSchema = "schema";                        // client and server built from different code
inline constexpr const char* kServerFull = "server_full";
inline constexpr const char* kNoMap = "no_map";
inline constexpr const char* kProviderNotAccepted = "provider_not_accepted";  // details: {"accepted":[...]}
inline constexpr const char* kAuthFailed = "auth_failed";
inline constexpr const char* kAuthExpired = "auth_expired";
inline constexpr const char* kAuthUnavailable = "auth_unavailable";    // the provider's service did not answer
inline constexpr const char* kAuthTimeout = "auth_timeout";
inline constexpr const char* kAuthNotConfigured = "auth_not_configured";
inline constexpr const char* kBanned = "banned";
inline constexpr const char* kNotWhitelisted = "not_whitelisted";
inline constexpr const char* kRejected = "rejected";                    // the game's own rule
inline constexpr const char* kDuplicateLogin = "duplicate_login";
inline constexpr const char* kKicked = "kicked";
inline constexpr const char* kProtocol = "protocol";                    // malformed or too many messages (ServerSettings::limits)
inline constexpr const char* kShutdown = "shutdown";
}  // namespace reject

// What the server got in a Hello.
struct AuthRequest {
    ClientId client = kNoClient;
    std::string provider;                // "" when the client has none (a project without me.auth)
    std::vector<uint8_t> credential;     // the provider's bytes (a ticket, a JWT, ...)
};

// The verdict on an AuthRequest.
struct AuthDecision {
    bool accepted = false;
    PlayerAccount account;               // when accepted
    std::vector<uint8_t> sessionTicket;  // when accepted: lets the client reconnect without its provider (may be empty)
    std::string code;                    // when rejected: one of reject::k*
    std::string reason;                  // when rejected: for people
    std::string details;                 // when rejected: JSON for the client (e.g. {"accepted":["steam"]}), may be empty
};

// Verifies players for a ServerHost (ServerHost::setAuthenticator). Called on the server's thread.
class IServerAuthenticator {
public:
    virtual ~IServerAuthenticator() = default;
    // Starts verifying; must return at once (never block the tick). The answer goes to
    // ServerHost::completeAuth(request.client, ...), from any thread.
    virtual void begin(const AuthRequest& request) = 0;
    // The connection went away (or timed out) while being verified: a late answer is ignored anyway.
    virtual void cancel(ClientId /*client*/) {}
    // The player left (after Welcome).
    virtual void ended(ClientId /*client*/) {}
    // Admin commands handled by the authenticator (sessions, ban, unban, bans): JSON in, JSON out;
    // empty = not handled. Server thread.
    virtual std::string adminCommand(const std::string& /*json*/) { return {}; }
};

// Gives a ClientHost the credential for its Hello (ClientHost::setCredentialSource).
class ICredentialSource {
public:
    enum class State : uint8_t {
        Pending,   // working on it (a request to a service, Steam): ask again next frame
        NeedsUser, // the player has to sign in (a login screen): ask again next frame, game code runs
        Ready,     // provider + credential are set
        None,      // no authentication at all: connect with an empty provider
    };
    virtual ~ICredentialSource() = default;
    // Called every frame while the client is offline (before connecting).
    virtual State poll(std::string& provider, std::vector<uint8_t>& credential) = 0;
    // The server took the client: its account and a session ticket for reconnecting (may be empty).
    virtual void welcomed(const PlayerAccount& /*account*/, std::span<const uint8_t> /*sessionTicket*/) {}
    // The server refused the client (or kicked it later): the code is one of reject::k*.
    virtual void rejected(std::string_view /*code*/, std::string_view /*reason*/, std::string_view /*details*/) {}
};

}  // namespace me
