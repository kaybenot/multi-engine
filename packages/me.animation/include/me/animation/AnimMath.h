#pragma once
// Small math for poses: quaternions, bone transforms (translation / rotation / scale) and 3x4
// affine matrices. Rotations are unit quaternions (x, y, z, w); matrices are row-major 3x4 (the
// last row is 0 0 0 1), which is also what the GPU receives per bone.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>

#include "me/core/Math.h"
#include "me/core/Types.h"

namespace me::anim {

struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
};

inline float dot(const Quat& a, const Quat& b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }

inline Quat normalize(const Quat& q) {
    const float l = std::sqrt(dot(q, q));
    if (l < 1e-12f) return {};
    const float k = 1.0f / l;
    return {q.x * k, q.y * k, q.z * k, q.w * k};
}

inline Quat operator*(const Quat& a, const Quat& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

inline Quat conjugate(const Quat& q) { return {-q.x, -q.y, -q.z, q.w}; }

inline Vec3 rotate(const Quat& q, Vec3 v) {
    const Vec3 u{q.x, q.y, q.z};
    const Vec3 t = cross(u, v) * 2.0f;
    return v + t * q.w + cross(u, t);
}

inline Quat axisAngle(Vec3 axis, float angle) {
    const Vec3 a = me::normalize(axis);
    const float s = std::sin(angle * 0.5f);
    return {a.x * s, a.y * s, a.z * s, std::cos(angle * 0.5f)};
}

// Normalized lerp along the shorter arc: what blending poses uses (fast, good for small steps).
inline Quat nlerp(const Quat& a, Quat b, float t) {
    if (dot(a, b) < 0.0f) b = {-b.x, -b.y, -b.z, -b.w};
    return normalize({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t});
}

// Spherical interpolation (constant angular speed): used when resampling keys on import.
inline Quat slerp(const Quat& a, Quat b, float t) {
    float c = dot(a, b);
    if (c < 0.0f) {
        b = {-b.x, -b.y, -b.z, -b.w};
        c = -c;
    }
    if (c > 0.9995f) return nlerp(a, b, t);
    const float angle = std::acos(std::clamp(c, -1.0f, 1.0f));
    const float s = std::sin(angle);
    const float wa = std::sin((1.0f - t) * angle) / s, wb = std::sin(t * angle) / s;
    return {a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb};
}

// A bone relative to its parent.
struct BoneTransform {
    Vec3 translation;
    Quat rotation;
    Vec3 scale{1, 1, 1};
};

inline BoneTransform blend(const BoneTransform& a, const BoneTransform& b, float t) {
    return {lerp(a.translation, b.translation, t), nlerp(a.rotation, b.rotation, t), lerp(a.scale, b.scale, t)};
}

// Row-major 3x4 affine matrix: p' = M * (p, 1).
struct Mat34 {
    float m[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};

    Vec3 point(Vec3 p) const {
        return {m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z + m[0][3], m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z + m[1][3],
                m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z + m[2][3]};
    }
    Vec3 vector(Vec3 v) const {
        return {m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z, m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
                m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z};
    }
    Vec3 translation() const { return {m[0][3], m[1][3], m[2][3]}; }
};

inline Mat34 operator*(const Mat34& a, const Mat34& b) {
    Mat34 r;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 4; ++j) r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
        r.m[i][3] += a.m[i][3];
    }
    return r;
}

inline Mat34 toMatrix(const BoneTransform& t) {
    const Quat& q = t.rotation;
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z, wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    Mat34 r;
    r.m[0][0] = (1 - 2 * (yy + zz)) * t.scale.x;
    r.m[0][1] = (2 * (xy - wz)) * t.scale.y;
    r.m[0][2] = (2 * (xz + wy)) * t.scale.z;
    r.m[1][0] = (2 * (xy + wz)) * t.scale.x;
    r.m[1][1] = (1 - 2 * (xx + zz)) * t.scale.y;
    r.m[1][2] = (2 * (yz - wx)) * t.scale.z;
    r.m[2][0] = (2 * (xz - wy)) * t.scale.x;
    r.m[2][1] = (2 * (yz + wx)) * t.scale.y;
    r.m[2][2] = (1 - 2 * (xx + yy)) * t.scale.z;
    r.m[0][3] = t.translation.x;
    r.m[1][3] = t.translation.y;
    r.m[2][3] = t.translation.z;
    return r;
}

// Inverse of an affine 3x4 matrix (identity if singular).
inline Mat34 inverse(const Mat34& a) {
    const float(*m)[4] = a.m;
    const float det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                      m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    if (std::fabs(det) < 1e-20f) return {};
    const float k = 1.0f / det;
    Mat34 r;
    r.m[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) * k;
    r.m[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * k;
    r.m[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * k;
    r.m[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) * k;
    r.m[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * k;
    r.m[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * k;
    r.m[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) * k;
    r.m[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * k;
    r.m[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * k;
    for (int i = 0; i < 3; ++i) r.m[i][3] = -(r.m[i][0] * m[0][3] + r.m[i][1] * m[1][3] + r.m[i][2] * m[2][3]);
    return r;
}

// Rotation part of a matrix as a quaternion (the matrix may carry scale; it is removed).
inline Quat rotationOf(const Mat34& a) {
    Vec3 c0{a.m[0][0], a.m[1][0], a.m[2][0]}, c1{a.m[0][1], a.m[1][1], a.m[2][1]}, c2{a.m[0][2], a.m[1][2], a.m[2][2]};
    c0 = me::normalize(c0);
    c1 = me::normalize(c1);
    c2 = me::normalize(c2);
    const float m00 = c0.x, m11 = c1.y, m22 = c2.z;
    const float tr = m00 + m11 + m22;
    Quat q;
    if (tr > 0) {
        const float s = std::sqrt(tr + 1.0f) * 2;
        q = {(c1.z - c2.y) / s, (c2.x - c0.z) / s, (c0.y - c1.x) / s, 0.25f * s};
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2;
        q = {0.25f * s, (c1.x + c0.y) / s, (c2.x + c0.z) / s, (c1.z - c2.y) / s};
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2;
        q = {(c1.x + c0.y) / s, 0.25f * s, (c2.y + c1.z) / s, (c2.x - c0.z) / s};
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2;
        q = {(c2.x + c0.z) / s, (c2.y + c1.z) / s, 0.25f * s, (c0.y - c1.x) / s};
    }
    return normalize(q);
}

// Splits an affine matrix (no shear) into translation / rotation / scale.
inline BoneTransform decompose(const Mat34& a) {
    BoneTransform t;
    t.translation = a.translation();
    t.scale = {std::sqrt(a.m[0][0] * a.m[0][0] + a.m[1][0] * a.m[1][0] + a.m[2][0] * a.m[2][0]),
               std::sqrt(a.m[0][1] * a.m[0][1] + a.m[1][1] * a.m[1][1] + a.m[2][1] * a.m[2][1]),
               std::sqrt(a.m[0][2] * a.m[0][2] + a.m[1][2] * a.m[1][2] + a.m[2][2] * a.m[2][2])};
    t.rotation = rotationOf(a);
    return t;
}

// 32-bit FNV-1a of a bone / clip name: tracks find their bones by name, so clips work on every
// skeleton that uses the same names.
inline uint32_t nameHash(std::string_view s) {
    uint32_t h = 2166136261u;
    for (char c : s) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
    return h;
}

}  // namespace me::anim
