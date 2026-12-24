#pragma once
// Moves the entities with a SplineFollow: on a server before its physics step, so that bodies are carried along; in a
// client's world those with SplineFollowRun::Clients, before poses and sounds.
#include <unordered_set>

#include "me/runtime/HostSystem.h"
#include "me/runtime/WorldHost.h"

namespace me {

class SplineFollowSystem final : public HostSystem {
public:
    explicit SplineFollowSystem(WorldHost& host) : host_(host) {}
    SystemPhase phase() const override { return host_.hostIsServer() ? SystemPhase::PrePhysics : SystemPhase::Gameplay; }
    std::string_view name() const override { return "me.splines.follow"; }
    void update(World& world, float dt) override;

private:
    WorldHost& host_;
    std::unordered_set<EntityId> driven_;  // clients: those moved in the last frame
};

}  // namespace me
