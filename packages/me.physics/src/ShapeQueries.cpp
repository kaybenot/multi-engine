#include "ShapeQueries.h"

#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>

#include <algorithm>
#include <cmath>
#include <tuple>
#include <vector>

#include "ContactRules.h"

namespace me::physics {

namespace {

// A direction of length 1 (false: none, or no distance to look), and a distance Jolt can count with.
bool unit(Vec3 direction, float& maxDistance, JPH::Vec3& out) {
    maxDistance = farthest(maxDistance);
    const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (!(length > 1e-6f) || !std::isfinite(length) || !(maxDistance > 0.0f)) return false;
    out = JPH::Vec3(direction.x, direction.y, direction.z) / length;
    return true;
}

Vec3 fromJolt(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
#ifdef JPH_DOUBLE_PRECISION
WorldPosition fromJolt(JPH::RVec3Arg v) { return WorldPosition::at(v.GetX(), v.GetY(), v.GetZ()); }
#endif

// Each entity's nearest hit, nearest first.
size_t keepNearest(std::vector<RaycastHit>& hits, RaycastHit* out, size_t capacity) {
    std::sort(hits.begin(), hits.end(), [](const RaycastHit& a, const RaycastHit& b) {
        return std::tie(a.distance, a.entity, a.point.x, a.point.y, a.point.z) < std::tie(b.distance, b.entity, b.point.x, b.point.y, b.point.z);
    });
    size_t n = 0;
    for (const RaycastHit& hit : hits) {
        if (n == capacity) break;
        bool taken = false;
        for (size_t i = 0; i < n && !taken; ++i) taken = out[i].entity == hit.entity;
        if (!taken) out[n++] = hit;
    }
    return n;
}

}  // namespace

size_t rayHits(const JPH::PhysicsSystem& system, const WorldPosition& origin, Vec3 direction, float maxDistance, const JPH::ObjectLayerFilter& layers,
               const JPH::BodyFilter& bodies, RaycastHit* out, size_t capacity) {
    JPH::Vec3 dir;
    if (!out || !capacity || !unit(direction, maxDistance, dir)) return 0;
    const JPH::RRayCast ray{JPH::RVec3(JPH::Real(origin.exactX()), JPH::Real(origin.exactY()), JPH::Real(origin.exactZ())), dir * maxDistance};
    JPH::RayCastSettings settings;  // (from outside: the back faces of meshes do not count)
    JPH::AllHitCollisionCollector<JPH::CastRayCollector> collector;
    system.GetNarrowPhaseQuery().CastRay(ray, settings, collector, {}, layers, bodies);
    std::vector<RaycastHit> hits;
    hits.reserve(collector.mHits.size());
    for (const JPH::RayCastResult& r : collector.mHits) {
        JPH::BodyLockRead lock(system.GetBodyLockInterface(), r.mBodyID);
        if (!lock.Succeeded()) continue;
        const JPH::Body& body = lock.GetBody();
        const JPH::RVec3 point = ray.GetPointOnRay(r.mFraction);
        hits.push_back({entityOf(body), fromJolt(point), fromJolt(body.GetWorldSpaceSurfaceNormal(r.mSubShapeID2, point)), r.mFraction * maxDistance, partOf(body, r.mSubShapeID2)});
    }
    return keepNearest(hits, out, capacity);
}

size_t castHits(const JPH::PhysicsSystem& system, const JPH::Shape& shape, JPH::RMat44Arg start, Vec3 direction, float maxDistance,
                const JPH::ObjectLayerFilter& layers, const JPH::BodyFilter& bodies, RaycastHit* out, size_t capacity) {
    JPH::Vec3 dir;
    if (!out || !capacity || !unit(direction, maxDistance, dir)) return 0;
    const JPH::RShapeCast cast(&shape, JPH::Vec3::sReplicate(1.0f), start, dir * maxDistance);
    JPH::ShapeCastSettings settings;
    settings.mReturnDeepestPoint = true;  // started inside something: where it is deepest
    std::vector<RaycastHit> hits;
    const auto add = [&](const JPH::ShapeCastResult& r) {
        JPH::BodyLockRead lock(system.GetBodyLockInterface(), r.mBodyID2);
        if (!lock.Succeeded()) return;
        hits.push_back({entityOf(lock.GetBody()), fromJolt(start.GetTranslation() + r.mContactPointOn2), fromJolt((-r.mPenetrationAxis).NormalizedOr(JPH::Vec3::sAxisY())),
                        r.mFraction * maxDistance, partOf(lock.GetBody(), r.mSubShapeID2)});
    };
    if (capacity == 1) {  // only the first: Jolt stops looking further than that
        JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> closest;
        system.GetNarrowPhaseQuery().CastShape(cast, settings, start.GetTranslation(), closest, {}, layers, bodies);
        if (closest.HadHit()) add(closest.mHit);
    } else {
        JPH::AllHitCollisionCollector<JPH::CastShapeCollector> collector;
        system.GetNarrowPhaseQuery().CastShape(cast, settings, start.GetTranslation(), collector, {}, layers, bodies);
        hits.reserve(collector.mHits.size());
        for (const JPH::ShapeCastResult& r : collector.mHits) add(r);
    }
    return keepNearest(hits, out, capacity);
}

}  // namespace me::physics
