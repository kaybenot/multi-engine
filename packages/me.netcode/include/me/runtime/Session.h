#pragma once
// Where a game client plays (docs/design/singleplayer.md): nowhere yet (a menu), in a local game
// (the client runs the server in its own process) or on a server over the network. The game's code
// decides (C#: Session.StartLocal / Connect / Leave); the program that runs the clients carries it out:
// the game client (GameSession) and the editor's play mode (PlaySession).
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "me/net/Transport.h"
#include "me/replication/Auth.h"

namespace me {

class ClientHost;

enum class SessionMode : uint8_t {
    None,    // offline: the game's code runs without a server (a menu, a login screen)
    Local,   // a local game: the server runs in this process
    Remote,  // connected (or connecting) to a server over the network
};
const char* sessionModeName(SessionMode mode);  // "None", "Local", "Remote"

// A local game to start: the map players start in (empty: the default map) and the saved game to
// continue (a slot name; empty: a new game).
struct LocalGame {
    std::string map;
    std::string save;
};

// What a client's game code may ask for. Requests are carried out between frames (never while
// the client's code runs); the answer only says whether the request was taken.
class ISessionControl {
public:
    virtual ~ISessionControl() = default;
    virtual SessionMode mode(const ClientHost& client) const = 0;
    virtual bool canStartLocal() const = 0;  // the game has a local server (gameType singleplayer / both)
    virtual bool canConnect() const = 0;     // the game can play over the network (multiplayer / both, host co-op)
    // The game may open a local game to friends (gameType both, or singleplayer with Player > Host co-op).
    virtual bool canOpenToNetwork() const { return false; }
    virtual bool startLocal(ClientHost& client, const LocalGame& game, std::string* error) = 0;
    virtual bool connect(ClientHost& client, const std::string& address, std::string* error) = 0;
    virtual void leave(ClientHost& client) = 0;
    // Host co-op: the local game this client runs takes players over the network too (port 0: the
    // project's Network port) until closeToNetwork or the game ends. Carried out at once (the answer
    // says whether the port could be opened). Only a game client in a local game of a game that allows it
    // (canOpenToNetwork); play mode already runs several clients.
    virtual bool openToNetwork(ClientHost& client, uint16_t port, std::string* error) {
        (void)client;
        (void)port;
        if (error) *error = "this program cannot open a game to the network";
        return false;
    }
    virtual void closeToNetwork(ClientHost& client) { (void)client; }
    virtual bool openToNetworkActive(const ClientHost& client) const {
        (void)client;
        return false;
    }
    // Host co-op: how friends on the internet reach this client's game opened to the network (its public address from
    // the router or the rendezvous service, the join code). False: not open, or nothing known yet.
    virtual bool networkReach(const ClientHost& client, TransportReach& out) const {
        (void)client;
        (void)out;
        return false;
    }
    // The player closes the game (a menu's Quit). The game client ends after this frame; the editor's
    // play mode only notes it.
    virtual void quit() {}
};

// The session control of this process (the game client's or the editor's play mode); null when
// nothing runs clients. Set by whoever runs them, cleared before they go.
void setSessionControl(ISessionControl* control);
ISessionControl* sessionControl();

// Keeps an offline client offline (a menu) while open() is false, then asks `inner` (package
// me.auth: the player signs in) or lets the client connect without a credential (inner null).
std::unique_ptr<ICredentialSource> gatedCredentials(std::function<bool()> open, std::unique_ptr<ICredentialSource> inner);

}  // namespace me
