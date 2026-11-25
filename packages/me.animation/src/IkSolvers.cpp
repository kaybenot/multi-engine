#include "me/animation/IkSolvers.h"

#include <algorithm>
#include <cmath>

#include "me/animation/AnimationClip.h"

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
}  // namespace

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

bool solveTwoBone(const Skeleton& s, std::vector<BoneTransform>& local, int upper, int lower, int end, Vec3 target, Vec3 pole) {
    std::vector<Mat34> model;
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
    bend = unit(bend);
    const float cosA = std::clamp((l1 * l1 + d * d - l2 * l2) / (2.0f * l1 * d), -1.0f, 1.0f);
    const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));
    const Vec3 b2 = a + (dir * cosA + bend * sinA) * l1;
    rotateBoneModel(s, local, model, upper, rotationBetween(b - a, b2 - a));
    const Vec3 c1 = position(model, end), b1 = position(model, lower);
    const Vec3 c2 = a + dir * d;
    rotateBoneModel(s, local, model, lower, rotationBetween(c1 - b1, c2 - b1));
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

float solveFabrik(const Skeleton& s, std::vector<BoneTransform>& local, const std::vector<int>& chain, Vec3 target, int iterations, float tolerance) {
    if (chain.size() < 2) return 0.0f;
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

float solveCcd(const Skeleton& s, std::vector<BoneTransform>& local, const std::vector<int>& chain, Vec3 target, int iterations, float tolerance) {
    if (chain.size() < 2) return 0.0f;
    std::vector<Mat34> model;
    localToModel(s, local, model);
    const int end = chain.back();
    for (int it = 0; it < iterations && length(position(model, end) - target) > tolerance; ++it)
        for (size_t i = chain.size() - 1; i-- > 0;) {
            const Vec3 joint = position(model, chain[i]);
            rotateBoneModel(s, local, model, chain[i], rotationBetween(position(model, end) - joint, target - joint));
        }
    return length(position(model, end) - target);
}

}  // namespace me::anim
