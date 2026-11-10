#pragma once
// How other packages hook into network worlds: a package's runtime object (me::Package) that
// also derives from NetcodeHooks hears about every server and client world created in its
// process (the editor's play mode, a game server, a game client) and can attach to them,
// e.g. me.physics gives each world a PhysicsWorld:
//
//   class PhysicsPackage final : public Package, public NetcodeHooks {
//       void onServerCreated(ServerHost& server) override { server.setPhysics(...); }
//   };
//
// Servers and clients call the hooks in package dependency order (destruction: reversed).
namespace me {

class PackageSet;
class ServerHost;
class ClientHost;

class NetcodeHooks {
public:
    virtual ~NetcodeHooks() = default;
    virtual void onServerCreated(ServerHost& /*server*/) {}
    virtual void onServerDestroyed(ServerHost& /*server*/) {}
    virtual void onClientCreated(ClientHost& /*client*/) {}
    virtual void onClientDestroyed(ClientHost& /*client*/) {}
};

// Calls the hooks of every active package (packages may be null: nothing to call).
void notifyServerCreated(const PackageSet* packages, ServerHost& server);
void notifyServerDestroyed(const PackageSet* packages, ServerHost& server);
void notifyClientCreated(const PackageSet* packages, ClientHost& client);
void notifyClientDestroyed(const PackageSet* packages, ClientHost& client);

}  // namespace me
