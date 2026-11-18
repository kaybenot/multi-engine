#pragma once
// Native systems that packages add to a server or client world (animation, ...). They run every
// server tick / client frame after the game's C# systems, in the order they were added (and,
// on clients, preUpdate() before them: e.g. the UI takes the clicks on its buttons before game
// code reads the mouse):
//   class AnimationPackage final : public Package, public NetcodeHooks {
//       void onClientCreated(ClientHost& c) override { c.addSystem(std::make_unique<AnimationSystem>(...)); }
//   };
// A system lives as long as its host (and is destroyed before the host's world).
#include <nlohmann/json_fwd.hpp>

#include "me/world/World.h"

namespace me {

class HostSystem {
public:
    virtual ~HostSystem() = default;
    // dt: the server tick interval, or the client frame time (seconds).
    virtual void update(World& world, float dt) = 0;
    // Clients only: every frame before the game's C# systems (after the network was received).
    virtual void preUpdate(World& /*world*/, float /*dt*/) {}
    // Servers: statistics for the status of the server (the editor's Instances window, the admin protocol). A system
    // adds one entry to `out` (a JSON object), e.g.
    //   out["navigation"] = {{"title", "Navigation"}, {"values", {{"agents", 120}, {"ms per tick", 0.31}}}};
    // The editor shows the title and the labels translated (English source strings, as for tr()).
    virtual void describe(nlohmann::json& /*out*/) const {}
};

}  // namespace me
