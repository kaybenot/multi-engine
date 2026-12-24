#include "me/animation/HitCapsules.h"

#include <algorithm>
#include <cmath>

#include "me/animation/AnimationClip.h"

namespace me::anim {

namespace {
// The largest axis scale of a matrix.
float scaleOf(const Mat34& m) {
    return std::max({std::sqrt(m.m[0][0] * m.m[0][0] + m.m[1][0] * m.m[1][0] + m.m[2][0] * m.m[2][0]),
                     std::sqrt(m.m[0][1] * m.m[0][1] + m.m[1][1] * m.m[1][1] + m.m[2][1] * m.m[2][1]),
                     std::sqrt(m.m[0][2] * m.m[0][2] + m.m[1][2] * m.m[1][2] + m.m[2][2] * m.m[2][2])});
}

BoneCapsule capsuleInBox(int bone, Vec3 low, Vec3 high) {
    const Vec3 center = (low + high) * 0.5f;
    const float half[3] = {(high.x - low.x) * 0.5f, (high.y - low.y) * 0.5f, (high.z - low.z) * 0.5f};
    int axis = 0;
    for (int k = 1; k < 3; ++k)
        if (half[k] > half[axis]) axis = k;
    const float radius = (half[(axis + 1) % 3] + half[(axis + 2) % 3]) * 0.5f;
    const float reach = std::max(0.0f, half[axis] - radius);
    Vec3 dir;
    (&dir.x)[axis] = 1.0f;
    return {bone, center - dir * reach, center + dir * reach, radius};
}

std::vector<Mat34> restModel(const Skeleton& skeleton) {
    std::vector<BoneTransform> local(skeleton.bones.size());
    for (size_t i = 0; i < local.size(); ++i) local[i] = skeleton.bones[i].rest;
    std::vector<Mat34> model;
    localToModel(skeleton, local, model);
    return model;
}
}  // namespace

std::vector<BoneCapsule> boxCapsules(const Skeleton& skeleton, float minRadius) {
    std::vector<BoneCapsule> out;
    for (size_t i = 0; i < skeleton.bones.size(); ++i) {
        const Bone& bone = skeleton.bones[i];
        if (!bone.hasBounds()) continue;
        const BoneCapsule c = capsuleInBox(static_cast<int>(i), bone.boundsMin, bone.boundsMax);
        if (c.radius >= minRadius) out.push_back(c);
    }
    return out;
}

std::vector<BoneCapsule> hitCapsules(const Skeleton& skeleton, float minRadius) {
    std::vector<BoneCapsule> out;
    if (skeleton.autoCapsules) out = boxCapsules(skeleton, minRadius);
    if (skeleton.capsules.empty()) return out;
    std::vector<char> set(skeleton.bones.size(), 0);
    for (const BoneCapsule& c : skeleton.capsules)
        if (c.bone >= 0 && static_cast<size_t>(c.bone) < set.size()) set[static_cast<size_t>(c.bone)] = 1;
    out.erase(std::remove_if(out.begin(), out.end(), [&](const BoneCapsule& c) { return set[static_cast<size_t>(c.bone)] != 0; }), out.end());
    for (const BoneCapsule& c : skeleton.capsules)
        if (c.bone >= 0 && static_cast<size_t>(c.bone) < set.size() && c.radius > 0.0f) out.push_back(c);
    std::stable_sort(out.begin(), out.end(), [](const BoneCapsule& x, const BoneCapsule& y) { return x.bone < y.bone; });
    return out;
}

bool coverCapsule(const Skeleton& skeleton, int bone, BoneCapsule& out) {
    if (bone < 0 || static_cast<size_t>(bone) >= skeleton.bones.size()) return false;
    const std::vector<Mat34> model = restModel(skeleton);
    const Mat34 toBone = inverse(model[static_cast<size_t>(bone)]);
    std::vector<char> covered(skeleton.bones.size(), 0);
    Vec3 low{1e30f, 1e30f, 1e30f}, high{-1e30f, -1e30f, -1e30f};
    bool any = false;
    for (size_t i = static_cast<size_t>(bone); i < skeleton.bones.size(); ++i) {
        const Bone& b = skeleton.bones[i];
        covered[i] = static_cast<int>(i) == bone || (b.parent >= 0 && covered[static_cast<size_t>(b.parent)]);
        if (!covered[i] || !b.hasBounds()) continue;
        const Mat34 m = toBone * model[i];
        for (int k = 0; k < 8; ++k) {
            const Vec3 p = m.point({k & 1 ? b.boundsMax.x : b.boundsMin.x, k & 2 ? b.boundsMax.y : b.boundsMin.y, k & 4 ? b.boundsMax.z : b.boundsMin.z});
            low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
            high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
        }
        any = true;
    }
    if (any) out = capsuleInBox(bone, low, high);
    return any && out.radius > 0.0f;
}

BoneCapsule mirrorCapsule(const Skeleton& skeleton, const BoneCapsule& capsule, int partner) {
    const size_t n = skeleton.bones.size();
    if (capsule.bone < 0 || partner < 0 || static_cast<size_t>(capsule.bone) >= n || static_cast<size_t>(partner) >= n) return capsule;
    const std::vector<Mat34> model = restModel(skeleton);
    const Mat34& from = model[static_cast<size_t>(capsule.bone)];
    const Mat34& to = model[static_cast<size_t>(partner)];
    const Mat34 toPartner = inverse(to);
    const auto across = [&](Vec3 p) {
        p = from.point(p);
        return toPartner.point({-p.x, p.y, p.z});
    };
    const float scale = scaleOf(to);
    return {partner, across(capsule.a), across(capsule.b), scale > 0.0f ? capsule.radius * scaleOf(from) / scale : capsule.radius};
}

void placeCapsules(const std::vector<BoneCapsule>& capsules, const std::vector<Mat34>& model, const WorldPosition& position, Quat rotation, Vec3 scale,
                   std::vector<PlacedCapsule>& out) {
    out.clear();
    const Quat q = normalize(rotation);
    const float grow = std::max({std::fabs(scale.x), std::fabs(scale.y), std::fabs(scale.z)});
    auto place = [&](Vec3 p) { return position + rotate(q, Vec3{p.x * scale.x, p.y * scale.y, p.z * scale.z}); };
    for (const BoneCapsule& c : capsules) {
        if (c.bone < 0 || static_cast<size_t>(c.bone) >= model.size()) continue;
        const Mat34& m = model[static_cast<size_t>(c.bone)];
        // a bone's matrix may scale (a clip that scales a bone): the radius follows its largest axis
        const float s = scaleOf(m);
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

bool raycastCapsules(const std::vector<PlacedCapsule>& capsules, const WorldPosition& origin, Vec3 direction, float maxDistance, float radius, CapsuleHit& out) {
    const Vec3 d = normalize(direction);
    bool any = false;
    float best = maxDistance;
    for (size_t i = 0; i < capsules.size(); ++i) {
        const PlacedCapsule& c = capsules[i];
        float t = 0.0f;
        if (!rayCapsule(Vec3{}, d, best, c.a - origin, c.b - origin, c.radius + std::max(radius, 0.0f), t)) continue;
        if (any && t >= best) continue;
        best = t;
        any = true;
        out.bone = c.bone;
        out.capsule = static_cast<int>(i);
        out.distance = t;
        const Vec3 center = d * t;  // the ray's point (a thick ray: the sphere's center), from its origin
        const Vec3 axis = nearestOnSegment(center, c.a - origin, c.b - origin);
        const Vec3 n = center - axis;
        out.normal = dot(n, n) > 1e-12f ? normalize(n) : d * -1.0f;
        out.point = origin + (axis + out.normal * c.radius);  // on the capsule's surface
    }
    return any;
}

bool overlapCapsules(const std::vector<PlacedCapsule>& capsules, const WorldPosition& center, float radius, CapsuleHit& out) {
    bool any = false;
    float best = 0.0f;
    for (size_t i = 0; i < capsules.size(); ++i) {
        const PlacedCapsule& c = capsules[i];
        const Vec3 axis = nearestOnSegment(Vec3{}, c.a - center, c.b - center);  // from the center
        const Vec3 n = axis * -1.0f;
        const float gap = std::sqrt(dot(n, n)) - c.radius;  // < 0: the center is inside
        if (gap > radius || (any && gap >= best)) continue;
        best = gap;
        any = true;
        out.bone = c.bone;
        out.capsule = static_cast<int>(i);
        out.distance = std::max(gap, 0.0f);
        out.normal = dot(n, n) > 1e-12f ? normalize(n) : Vec3{0, 1, 0};
        out.point = center + (axis + out.normal * c.radius);
    }
    return any;
}

}  // namespace me::anim
