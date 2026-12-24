#include "SplineFollowSystem.h"

#include <cmath>

#include "me/core/Profiler.h"
#include "me/splines/AlongSpline.h"
#include "me/world/Builtins.h"

namespace me {

void SplineFollowSystem::update(World& world, float dt) {
    const ComponentId id = world.registry().idOf(kSplineFollowName);
    if (id == kInvalidComponent || host_.hostPaused()) return;
    ME_PROFILE_SCOPE("Splines: followers");
    const SplineFollowRun here = host_.hostIsServer() ? SplineFollowRun::Server : SplineFollowRun::Clients;
    std::unordered_set<EntityId> now;
    for (const EntityId e : world.entitiesWith(id)) {
        auto* follow = static_cast<SplineFollow*>(world.get(id, e));
        auto* transform = world.get<Transform>(e);
        if (!follow || !transform || static_cast<SplineFollowRun>(follow->run) != here) continue;
        const EntityId along = splineOf(follow->spline, e);
        if (along == e) continue;  // (its own curve would move with it)
        const PlacedSpline spline = placedSpline(world, along);
        if (!spline) continue;
        if (follow->paused == 0) follow->time += dt;
        // a loop starts its time again, before a float loses the steps between frames
        const float round = follow->duration > 0.0f ? follow->duration : follow->speed != 0.0f ? spline.curve->length() / std::abs(follow->speed) : 0.0f;
        if (static_cast<SplineFollowMode>(follow->mode) != SplineFollowMode::Once && round > 0.0f && follow->time > 2.0f * round)
            follow->time = std::fmod(follow->time, 2.0f * round);
        followedPlace(spline, *follow, transform->position, transform->rotation);
        if (Transform target; follow->lookAt != kInvalidEntity && follow->lookAt != e && world.alive(follow->lookAt) && host_.hostTransform(follow->lookAt, target)) {
            const Vec3 way = target.position - transform->position;
            const float flat = std::sqrt(way.x * way.x + way.z * way.z);
            if (flat > 1e-4f || std::abs(way.y) > 1e-4f)
                transform->rotation = quatFromYawPitchRoll(flat > 1e-4f ? std::atan2(-way.x, -way.z) : yawOf(transform->rotation), std::atan2(way.y, flat));
        }
        if (here == SplineFollowRun::Clients) now.insert(e);
    }
    for (const EntityId e : now)
        if (!driven_.contains(e)) host_.hostDrivesTransform(e, true);
    for (const EntityId e : driven_)
        if (!now.contains(e)) host_.hostDrivesTransform(e, false);
    driven_ = std::move(now);
}

}  // namespace me
