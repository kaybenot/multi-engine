// MapInstance: lag compensation of hitscan shots (docs/design/network-security.md, stage 3). The world as the shooter
// saw it: every entity with history at the time the shooter's client showed it, the physics world as it is now.
#include <algorithm>
#include <cmath>
#include <vector>

#include "me/replication/MapInstance.h"

namespace me {

namespace {

// The distance along a ray (dir normalized) to the first point within `r` of the segment a-b, both ends as seen from
// where the ray starts; < 0: none. 0 if it starts inside.
float rayCapsule(Vec3 dir, Vec3 a, Vec3 b, float r) {
    const Vec3 origin{};
    if (segmentDistance(origin, origin, a, b) <= r) return 0.0f;
    auto sphere = [&](Vec3 center) -> float {
        const Vec3 oc = origin - center;
        const float bq = dot(dir, oc);
        const float c = dot(oc, oc) - r * r;
        const float h = bq * bq - c;
        if (h < 0.0f) return -1.0f;
        const float t = -bq - std::sqrt(h);
        return t >= 0.0f ? t : -1.0f;
    };
    const Vec3 ba = b - a;
    const Vec3 oa = origin - a;
    const float baba = dot(ba, ba);
    float best = -1.0f;
    auto take = [&](float t) {
        if (t >= 0.0f && (best < 0.0f || t < best)) best = t;
    };
    if (baba > 1e-12f) {
        // the cylinder around the segment
        const float bard = dot(ba, dir), baoa = dot(ba, oa), rdoa = dot(dir, oa), oaoa = dot(oa, oa);
        const float qa = baba - bard * bard;
        if (qa > 1e-9f) {
            const float qb = baba * rdoa - baoa * bard;
            const float qc = baba * oaoa - baoa * baoa - r * r * baba;
            const float h = qb * qb - qa * qc;
            if (h >= 0.0f) {
                const float t = (-qb - std::sqrt(h)) / qa;
                const float y = baoa + t * bard;
                if (y > 0.0f && y < baba) take(t);
            }
        }
        take(sphere(b));
    }
    take(sphere(a));
    return best;
}

}  // namespace

NetTime MapInstance::pastTimeFor(const PastRay& ray, EntityId target) const {
    const NetTime now = netNow();
    // the shot's time: at most the server's now, at most the player's maximum input age back
    NetTime shot = ray.shotTime > 0 ? ray.shotTime : now;
    shot = std::clamp(shot, now - msToNetTime(settings_.maxInputAgeMs), now);
    const NetTime maxRewind = msToNetTime(std::max(0.0f, settings_.lagCompensation.maxRewindMs));
    if (const uint32_t group = groupOf(target)) {
        // a group member: the delay the shooter reported for the group (clamped to its tier already)
        return shot - std::clamp<NetTime>(viewOffset(ray.shooter, group, shot), 0, maxRewind);
    }
    // anything else: interpolated behind the server by the interpolation delay plus the way the snapshots took
    const NetTime interpolation = msToNetTime(std::max(0.0f, settings_.lagCompensation.interpolationDelay) * 1000.0f);
    const NetTime allowed = std::min(maxRewind, maxViewOffset(ray.shooter, ViewTier::Engaged) + interpolation);
    NetTime claimed;
    if (ray.viewTime > 0) {
        claimed = shot - ray.viewTime;
    } else {
        const InputLag lag = inputLag(ray.shooter);
        claimed = msToNetTime(std::max(0.0f, lag.ms)) + interpolation;
    }
    return shot - std::clamp<NetTime>(claimed, 0, allowed);
}

bool MapInstance::raycastPast(const PastRay& ray, PastHit& out) const {
    out = PastHit{};
    const float length = std::sqrt(dot(ray.direction, ray.direction));
    if (!(length > 1e-6f) || !(ray.maxDistance > 0.0f)) return false;
    const Vec3 dir = ray.direction * (1.0f / length);
    float limit = ray.maxDistance;
    const NetTime now = netNow();
    const NetTime shot = std::clamp(ray.shotTime > 0 ? ray.shotTime : now, now - msToNetTime(settings_.maxInputAgeMs), now);

    // the physics world as it is now stops the shot; bodies of entities with history are passed (their past counts)
    if (physics_ && ray.worldLayers != 0) {
        const auto passes = [&](const RaycastHit& h) { return h.entity != kInvalidEntity && (history_.recording(h.entity) || h.entity == ray.ignore); };
        RaycastHit hit;
        bool wall = physics_->raycast(ray.origin, dir, limit, hit, ray.ignore, ray.worldLayers);
        if (wall && passes(hit)) {  // a player or an enemy in front: everything on the ray, nearest first
            wall = false;
            std::vector<RaycastHit> hits(16);
            for (;;) {
                const size_t count = physics_->raycastAll(ray.origin, dir, limit, hits.data(), hits.size(), ray.ignore, ray.worldLayers);
                const auto end = hits.begin() + static_cast<std::ptrdiff_t>(count);
                const auto first = std::find_if_not(hits.begin(), end, passes);
                if (first != end) {
                    hit = *first;
                    wall = true;
                    break;
                }
                if (count < hits.size()) break;
                hits.resize(hits.size() * 4);
            }
        }
        if (wall) {
            limit = hit.distance;
            out.entity = hit.entity;
            out.point = hit.point;
            out.distance = limit;
            out.world = true;
            out.time = shot;
        }
    }

    // entities with history, each where the shooter saw it
    bool found = out.world;
    history_.forEachEntity([&](EntityId e) {
        if (e == ray.ignore) return;
        HistoryCapsule capsule;
        const NetTime t = pastTimeFor(ray, e);
        if (!history_.capsuleAt(e, t, HistoryAxis::Server, capsule)) return;
        const float d = rayCapsule(dir, capsule.a - ray.origin, capsule.b - ray.origin, capsule.radius + std::max(0.0f, ray.radius));
        if (d < 0.0f || d > limit) return;                          // missed, or behind a wall
        if (found && !out.world && d >= out.distance) return;       // behind an entity hit already
        limit = d;
        out.entity = e;
        out.point = ray.origin + dir * d;
        out.distance = d;
        out.world = false;
        out.time = t;
        found = true;
    });
    return found;
}

}  // namespace me
