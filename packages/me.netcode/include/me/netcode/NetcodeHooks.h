#pragma once
// How other packages hook into network worlds: a package's runtime object (me::Package) that
// also derives from NetcodeHooks hears about every map instance and client world created in its
// process (the editor's play mode, a game server, a game client) and can attach to them,
// e.g. me.physics gives each world a PhysicsWorld:
//
//   class PhysicsPackage final : public Package, public NetcodeHooks {
//       void onInstanceCreated(MapInstance& instance) override { instance.setPhysics(...); }
//       void onClientCreated(ClientHost& client) override { client.setPhysics(...); }
//   };
//
// A server process (ServerHost) runs any number of map instances (MapInstance), each with its own
// World: per-world things (physics, native systems) attach to instances; onServerCreated is for
// what belongs to the whole process.
//
// Hooks are called in package dependency order (destruction: reversed).
namespace me {

class PackageSet;
class ServerHost;
class MapInstance;
class ClientHost;

class NetcodeHooks {
public:
    virtual ~NetcodeHooks() = default;
    virtual void onServerCreated(ServerHost& /*server*/) {}
    virtual void onServerDestroyed(ServerHost& /*server*/) {}
    // A new map instance, before its scenes are loaded and its game code starts.
    virtual void onInstanceCreated(MapInstance& /*instance*/) {}
    virtual void onInstanceDestroyed(MapInstance& /*instance*/) {}
    virtual void onClientCreated(ClientHost& /*client*/) {}
    virtual void onClientDestroyed(ClientHost& /*client*/) {}
};

// Calls the hooks of every active package (packages may be null: nothing to call).
void notifyServerCreated(const PackageSet* packages, ServerHost& server);
void notifyServerDestroyed(const PackageSet* packages, ServerHost& server);
void notifyInstanceCreated(const PackageSet* packages, MapInstance& instance);
void notifyInstanceDestroyed(const PackageSet* packages, MapInstance& instance);
void notifyClientCreated(const PackageSet* packages, ClientHost& client);
void notifyClientDestroyed(const PackageSet* packages, ClientHost& client);

}  // namespace me
