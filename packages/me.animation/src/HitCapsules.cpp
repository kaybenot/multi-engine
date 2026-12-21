#include "me/animation/HitCapsules.h"

#include <algorithm>
#include <cmath>

namespace me::anim {

std::vector<BoneCapsule> hitCapsules(const Skeleton& skeleton, float minRadius) {
    std::vector<BoneCapsule> out;
    for (size_t i = 0; i < skeleton.bones.size(); ++i) {
        const Bone& bone = skeleton.bones[i];
        if (!bone.hasBounds()) continue;
        const Vec3 center = (bone.boundsMin + bone.boundsMax) * 0.5f;
        const float half[3] = {(bone.boundsMax.x - bone.boundsMin.x) * 0.5f, (bone.boundsMax.y - bone.boundsMin.y) * 0.5f,
                               (bone.boundsMax.z - bone.boundsMin.z) * 0.5f};
        int axis = 0;
        for (int k = 1; k < 3; ++k)
            if (half[k] > half[axis]) axis = k;
        const float radius = (half[(axis + 1) % 3] + half[(axis + 2) % 3]) * 0.5f;
        if (radius < minRadius) continue;
        const float reach = std::max(0.0f, half[axis] - radius);
        Vec3 dir;
        (&dir.x)[axis] = 1.0f;
        BoneCapsule c;
        c.bone = static_cast<int>(i);
        c.a = center - dir * reach;
        c.b = center + dir * reach;
        c.radius = radius;
        out.push_back(c);
    }
    return out;
}

void placeCapsules(const std::vector<BoneCapsule>& capsules, const std::vector<Mat34>& model, Vec3 position, Quat rotation, Vec3 scale,
                   std::vector<PlacedCapsule>& out) {
    out.clear();
    const Quat q = normalize(rotation);
    const float grow = std::max({std::fabs(scale.x), std::fabs(scale.y), std::fabs(scale.z)});
    auto place = [&](Vec3 p) { return position + rotate(q, Vec3{p.x * scale.x, p.y * scale.y, p.z * scale.z}); };
    for (const BoneCapsule& c : capsules) {
        if (c.bone < 0 || static_cast<size_t>(c.bone) >= model.size()) continue;
        const Mat34& m = model[static_cast<size_t>(c.bone)];
        // a bone's matrix may scale (a clip that scales a bone): the radius follows its largest axis
        const float s = std::max({std::sqrt(m.m[0][0] * m.m[0][0] + m.m[1][0] * m.m[1][0] + m.m[2][0] * m.m[2][0]),
                                  std::sqrt(m.m[0][1] * m.m[0][1] + m.m[1][1] * m.m[1][1] + m.m[2][1] * m.m[2][1]),
                                  std::sqrt(m.m[0][2] * m.m[0][2] + m.m[1][2] * m.m[1][2] + m.m[2][2] * m.m[2][2])});
        PlacedCapsule p;
        p.bone = c.bone;
        p.a = place(m.point(c.a));
        p.b = place(m.point(c.b));
        p.radius = c.radius * s * grow;
        out.push_back(p);
    }
}

bool rayCapsule(Vec3 origin, Vec3 direction, float maxDistance, Vec3 a, Vec3 b, float radius, float& distance) {
    const Vec3 d = normalize(direction);
    if (dot(d, d) < 0.5f || radius <= 0.0f) return false;
    // inside already
    const Vec3 ab = b - a;
    const float abLen2 = dot(ab, ab);
    {
        const float t = abLen2 > 0.0f ? std::clamp(dot(origin - a, ab) / abLen2, 0.0f, 1.0f) : 0.0f;
        const Vec3 near = a + ab * t;
        if (dot(origin - near, origin - near) <= radius * radius) {
            distance = 0.0f;
            return true;
        }
    }
    // the cylinder's side, then the two spheres at its ends (the nearest hit counts)
    float best = maxDistance;
    bool hit = false;
    const Vec3 ao = origin - a;
    if (abLen2 > 1e-12f) {
        const float abd = dot(ab, d), abo = dot(ab, ao);
        const float A = abLen2 - abd * abd;
        const float B = abLen2 * dot(ao, d) - abo * abd;
        const float C = abLen2 * dot(ao, ao) - abo * abo - radius * radius * abLen2;
        if (A > 1e-12f) {
            const float h = B * B - A * C;
            if (h >= 0.0f) {
                const float t = (-B - std::sqrt(h)) / A;
                const float y = abo + t * abd;
                if (t >= 0.0f && t <= best && y > 0.0f && y < abLen2) {
                    best = t;
                    hit = true;
                }
            }
        }
    }
    for (const Vec3& c : {a, b}) {
        const Vec3 oc = origin - c;
        const float B = dot(oc, d);
        const float C = dot(oc, oc) - radius * radius;
        const float h = B * B - C;
        if (h < 0.0f) continue;
        const float t = -B - std::sqrt(h);
        if (t >= 0.0f && t <= best) {
            best = t;
            hit = true;
        }
    }
    if (hit) distance = best;
    return hit;
}

namespace {
Vec3 nearestOnSegment(Vec3 p, Vec3 a, Vec3 b) {
    const Vec3 ab = b - a;
    const float len2 = dot(ab, ab);
    const float t = len2 > 0.0f ? std::clamp(dot(p - a, ab) / len2, 0.0f, 1.0f) : 0.0f;
    return a + ab * t;
}
}  // namespace

bool raycastCapsules(const std::vector<PlacedCapsule>& capsules, Vec3 origin, Vec3 direction, float maxDistance, float radius, CapsuleHit& out) {
    const Vec3 d = normalize(direction);
    bool any = false;
    float best = maxDistance;
    for (size_t i = 0; i < capsules.size(); ++i) {
        const PlacedCapsule& c = capsules[i];
        float t = 0.0f;
        if (!rayCapsule(origin, d, best, c.a, c.b, c.radius + std::max(radius, 0.0f), t)) continue;
        if (any && t >= best) continue;
        best = t;
        any = true;
        out.bone = c.bone;
        out.capsule = static_cast<int>(i);
        out.distance = t;
        const Vec3 center = origin + d * t;  // the ray's point (a thick ray: the sphere's center)
        const Vec3 axis = nearestOnSegment(center, c.a, c.b);
        const Vec3 n = center - axis;
        out.normal = dot(n, n) > 1e-12f ? normalize(n) : d * -1.0f;
        out.point = axis + out.normal * c.radius;  // on the capsule's surface
    }
    return any;
}

bool overlapCapsules(const std::vector<PlacedCapsule>& capsules, Vec3 center, float radius, CapsuleHit& out) {
    bool any = false;
    float best = 0.0f;
    for (size_t i = 0; i < capsules.size(); ++i) {
        const PlacedCapsule& c = capsules[i];
        const Vec3 axis = nearestOnSegment(center, c.a, c.b);
        const Vec3 n = center - axis;
        const float gap = std::sqrt(dot(n, n)) - c.radius;  // < 0: the center is inside
        if (gap > radius || (any && gap >= best)) continue;
        best = gap;
        any = true;
        out.bone = c.bone;
        out.capsule = static_cast<int>(i);
        out.distance = std::max(gap, 0.0f);
        out.normal = dot(n, n) > 1e-12f ? normalize(n) : Vec3{0, 1, 0};
        out.point = axis + out.normal * c.radius;
    }
    return any;
}

}  // namespace me::anim
