#pragma once
#include <memory>

#include "me/replication/ClientHost.h"
#include "me/replication/ServerHost.h"

namespace me {

// A game plugs into the engine through this interface. There are two implementations:
//  - native C++ (tests/native_demo, used by the engine tests),
//  - ManagedModule, which forwards everything to C# gameplay code (see scripting/).
//
// The same module instance serves every map instance of the server and every client of a play
// session, so it must not keep per-world state itself: listeners hold it.
class IGameModule {
public:
    virtual ~IGameModule() = default;
    virtual const char* name() const = 0;

    // Called once per session, before any world exists. Register every component and RPC.
    virtual bool registerTypes(ComponentRegistry& components, RpcRegistry& rpcs) = 0;

    // The game code of one map instance (a server process may run many).
    virtual std::unique_ptr<IServerListener> createServerListener(MapInstance& instance) = 0;
    // The game code of the whole server process (chat, parties, matchmaking); null if it has none.
    virtual std::unique_ptr<IProcessListener> createProcessListener(ServerHost& /*server*/) { return nullptr; }
    virtual std::unique_ptr<IClientListener> createClientListener(ClientHost& client, int clientIndex) = 0;

    // ---- authentication (me/replication/Auth.h); null: none (the server takes everyone)
    // Who may play on this server (ServerHost::setAuthenticator).
    virtual std::unique_ptr<IServerAuthenticator> createAuthenticator(ServerHost& /*server*/) { return nullptr; }
    // Where a client's credential comes from (ClientHost::setCredentialSource); clientIndex as in createClientListener.
    virtual std::unique_ptr<ICredentialSource> createCredentialSource(ClientHost& /*client*/, int /*clientIndex*/) { return nullptr; }
};

}  // namespace me
