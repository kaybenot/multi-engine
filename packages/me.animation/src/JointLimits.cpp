#include "me/animation/JointLimits.h"

#include <algorithm>
#include <cmath>

namespace me::anim {

namespace {
constexpr float kPi = 3.14159265358979f;
float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross3(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 unit(Vec3 v, Vec3 fallback = {0, 1, 0}) {
    const float l = std::sqrt(dot3(v, v));
    return l > 1e-9f ? v * (1.0f / l) : fallback;
}
// The largest swing a cone with half-angles a (towards u) and b (towards v) allows in the direction phi.
float coneRadius(float a, float b, float phi) {
    if (a <= 0.0f || b <= 0.0f) return 0.0f;
    const float c = b * std::cos(phi), s = a * std::sin(phi);
    return a * b / std::sqrt(c * c + s * s);
}
const char* const kTypes[] = {"free", "hinge", "ball"};
}  // namespace

const char* jointTypeName(JointType t) { return kTypes[static_cast<int>(t)]; }

bool jointTypeFrom(std::string_view name, JointType& out) {
    for (int i = 0; i < 3; ++i)
        if (name == kTypes[i]) {
            out = static_cast<JointType>(i);
            return true;
        }
    return false;
}

bool JointLimit::any() const {
    if (type != JointType::Free || stiffness < 1.0f) return true;
    for (int i = 0; i < 3; ++i)
        if (lockRotation[i] || lockTranslation[i]) return true;
    return false;
}

Vec3 swingAxisOf(Vec3 axis) {
    const Vec3 a = unit(axis);
    const Vec3 ref = std::fabs(a.x) < 0.9f ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
    return unit(ref - a * dot3(ref, a), {1, 0, 0});
}

Vec3 swingAxisOf(const JointLimit& limit) {
    const Vec3 a = unit(limit.axis);
    const Vec3 u = limit.swingAxis - a * dot3(limit.swingAxis, a);
    return dot3(u, u) > 1e-8f ? unit(u) : swingAxisOf(a);
}

void swingTwist(Quat delta, Vec3 axis, Quat& swing, Quat& twist) {
    const Vec3 a = unit(axis);
    const Vec3 v{delta.x, delta.y, delta.z};
    const Vec3 p = a * dot3(v, a);
    const Quat t{p.x, p.y, p.z, delta.w};
    const float len = std::sqrt(t.x * t.x + t.y * t.y + t.z * t.z + t.w * t.w);
    twist = len > 1e-9f ? Quat{t.x / len, t.y / len, t.z / len, t.w / len} : Quat{};  // a half turn of swing: no twist
    swing = normalize(delta * conjugate(twist));
}

float twistAngle(Quat twist, Vec3 axis) {
    const Vec3 a = unit(axis);
    float angle = 2.0f * std::atan2(dot3({twist.x, twist.y, twist.z}, a), twist.w);
    if (angle > kPi) angle -= 2.0f * kPi;
    if (angle < -kPi) angle += 2.0f * kPi;
    return angle;
}

Quat limitRotation(const JointLimit& limit, Quat rest, Quat local) {
    Quat delta = normalize(conjugate(rest) * local);
    const Vec3 axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    for (int i = 0; i < 3; ++i)
        if (limit.lockRotation[i]) {
            Quat swing, twist;
            swingTwist(delta, axes[i], swing, twist);
            delta = swing;
        }
    const Vec3 axis = unit(limit.axis);
    switch (limit.type) {
        case JointType::Free: break;
        case JointType::Hinge: {
            Quat swing, twist;
            swingTwist(delta, axis, swing, twist);
            const float lo = std::min(limit.minAngle, limit.maxAngle), hi = std::max(limit.minAngle, limit.maxAngle);
            delta = axisAngle(axis, std::clamp(twistAngle(twist, axis), lo, hi));
            break;
        }
        case JointType::Ball: {
            Quat swing, twist;
            swingTwist(delta, axis, swing, twist);
            const float lo = std::min(limit.twistMin, limit.twistMax), hi = std::max(limit.twistMin, limit.twistMax);
            twist = axisAngle(axis, std::clamp(twistAngle(twist, axis), lo, hi));
            const Vec3 d = unit(rotate(swing, axis), axis);
            const float theta = std::acos(std::clamp(dot3(d, axis), -1.0f, 1.0f));
            if (theta > 1e-6f) {
                const Vec3 u = swingAxisOf(limit), v = cross3(axis, u);
                const float r = coneRadius(limit.swing[0], limit.swing[1], std::atan2(dot3(d, v), dot3(d, u)));
                if (theta > r) {
                    const Vec3 turnAxis = unit(cross3(axis, d), u);
                    swing = axisAngle(turnAxis, r);
                }
            }
            delta = normalize(swing * twist);
            break;
        }
    }
    return normalize(rest * delta);
}

Vec3 limitTranslation(const JointLimit& limit, Vec3 rest, Vec3 local) {
    if (limit.lockTranslation[0]) local.x = rest.x;
    if (limit.lockTranslation[1]) local.y = rest.y;
    if (limit.lockTranslation[2]) local.z = rest.z;
    return local;
}

bool atLimit(const JointLimit& limit, Quat rest, Quat local, float tolerance) {
    const Quat delta = normalize(conjugate(rest) * local);
    const Vec3 axis = unit(limit.axis);
    Quat swing, twist;
    swingTwist(delta, axis, swing, twist);
    const float angle = twistAngle(twist, axis);
    switch (limit.type) {
        case JointType::Free: return false;
        case JointType::Hinge: {
            const float lo = std::min(limit.minAngle, limit.maxAngle), hi = std::max(limit.minAngle, limit.maxAngle);
            return angle <= lo + tolerance || angle >= hi - tolerance;
        }
        case JointType::Ball: {
            const float lo = std::min(limit.twistMin, limit.twistMax), hi = std::max(limit.twistMin, limit.twistMax);
            if ((hi - lo > tolerance) && (angle <= lo + tolerance || angle >= hi - tolerance)) return true;
            const Vec3 d = unit(rotate(swing, axis), axis);
            const float theta = std::acos(std::clamp(dot3(d, axis), -1.0f, 1.0f));
            if (theta < tolerance) return false;
            const Vec3 u = swingAxisOf(limit), v = cross3(axis, u);
            return theta >= coneRadius(limit.swing[0], limit.swing[1], std::atan2(dot3(d, v), dot3(d, u))) - tolerance;
        }
    }
    return false;
}

}  // namespace me::anim
