#pragma once
// Native systems that packages add to a server or client world (animation, ...). They run every
// server tick / client frame after the game's C# systems, in the order they were added:
//   class AnimationPackage final : public Package, public NetcodeHooks {
//       void onClientCreated(ClientHost& c) override { c.addSystem(std::make_unique<AnimationSystem>(...)); }
//   };
// A system lives as long as its host (and is destroyed before the host's world).
#include "me/world/World.h"

namespace me {

class HostSystem {
public:
    virtual ~HostSystem() = default;
    // dt: the server tick interval, or the client frame time (seconds).
    virtual void update(World& world, float dt) = 0;
};

}  // namespace me
