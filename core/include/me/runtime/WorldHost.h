#pragma once
// A world that runs: a map instance of a server, or the world of a client. This is what packages that are not
// about networking need of it (sound, water, effects, animation of what is shown): the world, its clock,
// where an entity is shown, its physics, and a place for their systems. The implementations are the network
// hosts of package me.netcode (MapInstance, ClientHost); a package that only includes this header does not
// depend on networking.
//
// Packages hear about hosts through WorldHooks (below): a package's runtime object (me::Package) that also
// derives from WorldHooks is told about every server world and client world created in its process.
//
// The C functions of a package's C# assembly get the calling world's host as an opaque pointer
// (CurrentWorld.NativeHost): it is the WorldHost (worldHostOf()).
#include <memory>
#include <string_view>
#include <vector>

#include "me/core/Types.h"
#include "me/runtime/HostSystem.h"
#include "me/world/Builtins.h"

namespace me {

class PhysicsWorld;
class PackageSet;

class WorldHost {
public:
    virtual ~WorldHost() = default;

    virtual World& hostWorld() = 0;
    virtual const World& hostWorld() const = 0;
    // True for a server's map instance (it simulates), false for a client's world (it shows).
    virtual bool hostIsServer() const = 0;
    // The world's clock in seconds: the server's simulation time. A client gives the server's time of what it
    // shows now (its interpolated render tick), so things both compute from time (waves, how old a sound is)
    // agree with the entities on screen.
    virtual double hostTime() const = 0;
    // The world stands still (a paused game, a time scale of 0).
    virtual bool hostPaused() const = 0;
    // The Transform an entity is shown with: a client interpolates and follows attachments, a server has the
    // component. False when the entity has none.
    virtual bool hostTransform(EntityId e, Transform& out) const = 0;
    // A system of a client's world writes this entity's Transform every frame: it is shown there, not where the server last
    // put it; `drives` false: as the server says again. (A server: nothing to do.)
    virtual void hostDrivesTransform(EntityId /*e*/, bool /*drives*/) {}
    // The world's physics (null: package me.physics is off).
    virtual PhysicsWorld* hostPhysics() const = 0;

    // Where the people of this world are, added to `out`: a server's connected players (the entities they see through),
    // a client's own character. What is made or kept around players (terrain) follows these.
    virtual void hostPlayers(std::vector<Vec3>& /*out*/) const {}

    // Systems of packages (HostSystem.h).
    virtual void addHostSystem(std::unique_ptr<HostSystem> system) = 0;
    virtual const SystemSchedule& hostSystems() const = 0;
    template <class T>
    T* findHostSystem() const {
        return hostSystems().find<T>();
    }

    // The map the world is of (a client: the map the server put it in; "" before that, or without maps).
    virtual std::string_view hostMap() const { return {}; }
};

// The host behind the pointer a package's C functions get from C# (null stays null).
inline WorldHost* worldHostOf(void* nativeHost) { return static_cast<WorldHost*>(nativeHost); }

class WorldHooks {
public:
    virtual ~WorldHooks() = default;
    // A server's world (a map instance), before its scenes are loaded and its game code starts.
    virtual void onServerWorldCreated(WorldHost& /*host*/) {}
    virtual void onServerWorldDestroyed(WorldHost& /*host*/) {}
    virtual void onClientWorldCreated(WorldHost& /*host*/) {}
    virtual void onClientWorldDestroyed(WorldHost& /*host*/) {}
};

// Called by the hosts for every active package that is a WorldHooks (packages may be null), in package
// dependency order; the Destroyed ones in reverse.
void notifyServerWorldCreated(const PackageSet* packages, WorldHost& host);
void notifyServerWorldDestroyed(const PackageSet* packages, WorldHost& host);
void notifyClientWorldCreated(const PackageSet* packages, WorldHost& host);
void notifyClientWorldDestroyed(const PackageSet* packages, WorldHost& host);

}  // namespace me
