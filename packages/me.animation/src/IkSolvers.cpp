#include "me/animation/IkSolvers.h"

#include <algorithm>
#include <cmath>

#include "me/animation/AnimationClip.h"
#include "me/animation/JointLimits.h"

namespace me::anim {

namespace {
float length(Vec3 v) { return std::sqrt(lengthSq(v)); }
Vec3 cross3(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 unit(Vec3 v) {
    const float l = length(v);
    return l > 1e-12f ? v * (1.0f / l) : Vec3{};
}
Vec3 position(const std::vector<Mat34>& model, int bone) { return model[static_cast<size_t>(bone)].translation(); }

bool limitedChain(const Skeleton& s, const std::vector<int>& chain) {
    for (size_t i = 0; i + 1 < chain.size(); ++i)
        if (s.limit(chain[i])) return true;
    return false;
}

// One CCD pass from the bone before the end up to the chain's start, each bone kept within its limit.
void ccdPass(const Skeleton& s, std::vector<BoneTransform>& local, std::vector<Mat34>& model, const std::vector<int>& chain, Vec3 target,
             bool limits) {
    const int end = chain.back();
    for (size_t i = chain.size() - 1; i-- > 0;) {
        const Vec3 joint = position(model, chain[i]);
        rotateBoneModel(s, local, model, chain[i], rotationBetween(position(model, end) - joint, target - joint));
        if (limits && applyJointLimit(s, local, chain[i])) localToModel(s, local, model);
    }
}
}  // namespace

bool applyJointLimit(const Skeleton& s, std::vector<BoneTransform>& local, int bone) {
    const JointLimit* limit = s.limit(bone);
    if (!limit) return false;
    BoneTransform& t = local[static_cast<size_t>(bone)];
    const BoneTransform& rest = s.bones[static_cast<size_t>(bone)].rest;
    const Quat r = limitRotation(*limit, rest.rotation, t.rotation);
    const Vec3 p = limitTranslation(*limit, rest.translation, t.translation);
    const bool changed = std::fabs(std::fabs(dot(r, t.rotation)) - 1.0f) > 1e-7f || lengthSq(p - t.translation) > 1e-12f;
    t.rotation = r;
    t.translation = p;
    return changed;
}

void applyJointLimits(const Skeleton& s, std::vector<BoneTransform>& local) {
    for (size_t i = 0; i < s.limits.size() && i < local.size(); ++i) applyJointLimit(s, local, static_cast<int>(i));
}

Quat rotationBetween(Vec3 a, Vec3 b) {
    a = unit(a);
    b = unit(b);
    const float d = dot3(a, b);
    if (d > 0.999999f) return Quat{};
    if (d < -0.999999f) {  // opposite: half a turn around any axis perpendicular to a
        Vec3 axis = cross3({1, 0, 0}, a);
        if (lengthSq(axis) < 1e-6f) axis = cross3({0, 1, 0}, a);
        return axisAngle(unit(axis), 3.14159265f);
    }
    const Vec3 c = cross3(a, b);
    return normalize(Quat{c.x, c.y, c.z, 1.0f + d});
}

void rotateBoneModel(const Skeleton& s, std::vector<BoneTransform>& local, std::vector<Mat34>& model, int bone, Quat delta) {
    const int parent = s.bones[static_cast<size_t>(bone)].parent;
    const Quat parentWorld = parent >= 0 ? rotationOf(model[static_cast<size_t>(parent)]) : Quat{};
    const Quat world = normalize(parentWorld * local[static_cast<size_t>(bone)].rotation);
    local[static_cast<size_t>(bone)].rotation = normalize(conjugate(parentWorld) * normalize(delta * world));
    localToModel(s, local, model);
}

namespace {
// The analytic two-bone answer, the middle joint bending towards the pole (bendSign 1) or away from it (-1).
bool twoBone(const Skeleton& s, std::vector<BoneTransform>& local, std::vector<Mat34>& model, int upper, int lower, int end, Vec3 target, Vec3 pole,
             float bendSign) {
    localToModel(s, local, model);
    const Vec3 a = position(model, upper), b = position(model, lower), c = position(model, end);
    const float l1 = length(b - a), l2 = length(c - b);
    if (l1 < 1e-6f || l2 < 1e-6f) return false;
    Vec3 toTarget = target - a;
    float d = length(toTarget);
    const Vec3 dir = d > 1e-6f ? toTarget * (1.0f / d) : unit(c - a);
    d = std::clamp(d, std::fabs(l1 - l2) + 1e-4f, l1 + l2 - 1e-4f);
    // where the middle joint goes: in the plane of the root, the target and the pole
    Vec3 bend = (pole - a) - dir * dot3(pole - a, dir);
    if (lengthSq(bend) < 1e-10f) bend = (b - a) - dir * dot3(b - a, dir);
    if (lengthSq(bend) < 1e-10f) bend = cross3(dir, {0, 0, 1});
    bend = unit(bend) * bendSign;
    const float cosA = std::clamp((l1 * l1 + d * d - l2 * l2) / (2.0f * l1 * d), -1.0f, 1.0f);
    const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));
    const Vec3 b2 = a + (dir * cosA + bend * sinA) * l1;
    rotateBoneModel(s, local, model, upper, rotationBetween(b - a, b2 - a));
    const Vec3 c1 = position(model, end), b1 = position(model, lower);
    const Vec3 c2 = a + dir * d;
    rotateBoneModel(s, local, model, lower, rotationBetween(c1 - b1, c2 - b1));
    return true;
}

// How far a hinge joint is outside its range (radians; 0 inside, or for other joints).
float hingeExcess(const Skeleton& s, const std::vector<BoneTransform>& local, int bone) {
    const JointLimit* l = s.limit(bone);
    if (!l || l->type != JointType::Hinge) return 0.0f;
    Quat swing, twist;
    swingTwist(normalize(conjugate(s.bones[static_cast<size_t>(bone)].rest.rotation) * local[static_cast<size_t>(bone)].rotation), l->axis, swing, twist);
    const float angle = twistAngle(twist, l->axis);
    const float lo = std::min(l->minAngle, l->maxAngle), hi = std::max(l->minAngle, l->maxAngle);
    return angle < lo ? lo - angle : angle > hi ? angle - hi : 0.0f;
}
}  // namespace

bool solveTwoBone(const Skeleton& s, std::vector<BoneTransform>& local, int upper, int lower, int end, Vec3 target, Vec3 pole, bool limits) {
    std::vector<Mat34> model;
    const bool limited = limits && (s.limit(upper) || s.limit(lower));
    const std::vector<BoneTransform> start = limited ? local : std::vector<BoneTransform>{};
    if (!twoBone(s, local, model, upper, lower, end, target, pole, 1.0f)) return false;
    if (limited) {
        // a pole on the wrong side bends a hinge (elbow, knee) backwards: bend it the other way instead
        if (hingeExcess(s, local, lower) > 1e-3f) {
            std::vector<BoneTransform> flipped = start;
            std::vector<Mat34> flippedModel;
            twoBone(s, flipped, flippedModel, upper, lower, end, target, pole, -1.0f);
            if (hingeExcess(s, flipped, lower) < hingeExcess(s, local, lower)) local = std::move(flipped);
        }
        // what is still past a limit is clamped; then the joints (each within its limit) turn towards the
        // target until it is reached or nothing moves any more
        applyJointLimit(s, local, lower);
        applyJointLimit(s, local, upper);
        localToModel(s, local, model);
        const std::vector<int> chain{upper, lower, end};
        float last = length(position(model, end) - target);
        for (int it = 0; it < 32 && last > 1e-3f; ++it) {
            ccdPass(s, local, model, chain, target, true);
            const float now = length(position(model, end) - target);
            if (last - now < 1e-6f) break;
            last = now;
        }
    } else {
        localToModel(s, local, model);
    }
    return length(position(model, end) - target) < 1e-3f;
}

std::vector<int> boneChain(const Skeleton& s, int start, int end) {
    std::vector<int> chain;
    for (int b = end; b >= 0; b = s.bones[static_cast<size_t>(b)].parent) {
        chain.push_back(b);
        if (b == start) {
            std::reverse(chain.begin(), chain.end());
            return chain;
        }
    }
    return {};
}

float solveFabrik(const Skeleton& s, std::vector<BoneTransform>& local, const std::vector<int>& chain, Vec3 target, int iterations, float tolerance,
                  bool limits) {
    if (chain.size() < 2) return 0.0f;
    if (limits && limitedChain(s, chain)) {
        // constrained: a FABRIK pass from the current (limited) pose, the joints clamped, then a limited CCD
        // pass to recover what the clamping took away; repeated while it gets closer
        std::vector<Mat34> model;
        float last = 1e30f;
        for (int it = 0; it < iterations; ++it) {
            solveFabrik(s, local, chain, target, 1, tolerance, false);
            for (size_t i = 0; i + 1 < chain.size(); ++i) applyJointLimit(s, local, chain[i]);
            localToModel(s, local, model);
            ccdPass(s, local, model, chain, target, true);
            const float now = length(position(model, chain.back()) - target);
            if (now <= tolerance || last - now < 1e-6f) return now;
            last = now;
        }
        return last;
    }
    std::vector<Mat34> model;
    localToModel(s, local, model);
    const size_t n = chain.size();
    std::vector<Vec3> p(n);
    for (size_t i = 0; i < n; ++i) p[i] = position(model, chain[i]);
    std::vector<float> len(n - 1);
    float total = 0.0f;
    for (size_t i = 0; i + 1 < n; ++i) total += len[i] = length(p[i + 1] - p[i]);
    const Vec3 root = p[0];
    if (length(target - root) >= total) {  // out of reach: straight towards it
        const Vec3 dir = unit(target - root);
        for (size_t i = 1; i < n; ++i) p[i] = p[i - 1] + dir * len[i - 1];
    } else {
        for (int it = 0; it < iterations && length(p[n - 1] - target) > tolerance; ++it) {
            p[n - 1] = target;  // backwards from the end
            for (size_t i = n - 1; i-- > 0;) p[i] = p[i + 1] + unit(p[i] - p[i + 1]) * len[i];
            p[0] = root;  // forwards from the root
            for (size_t i = 1; i < n; ++i) p[i] = p[i - 1] + unit(p[i] - p[i - 1]) * len[i - 1];
        }
    }
    // the joints' new places become rotations, from the root down
    for (size_t i = 0; i + 1 < n; ++i) {
        const Vec3 from = position(model, chain[i + 1]) - position(model, chain[i]);
        rotateBoneModel(s, local, model, chain[i], rotationBetween(from, p[i + 1] - position(model, chain[i])));
    }
    return length(position(model, chain[n - 1]) - target);
}

float solveCcd(const Skeleton& s, std::vector<BoneTransform>& local, const std::vector<int>& chain, Vec3 target, int iterations, float tolerance,
               bool limits) {
    if (chain.size() < 2) return 0.0f;
    std::vector<Mat34> model;
    localToModel(s, local, model);
    const int end = chain.back();
    const bool limited = limits && limitedChain(s, chain);
    for (int it = 0; it < iterations && length(position(model, end) - target) > tolerance; ++it) ccdPass(s, local, model, chain, target, limited);
    return length(position(model, end) - target);
}

}  // namespace me::anim
