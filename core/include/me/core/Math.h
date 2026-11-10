#pragma once
// Matrices and vector helpers shared by rendering, physics, the editor and gameplay code.
#include <cmath>

#include "me/core/Types.h"

namespace me {

// sRGB <-> linear for one color channel (colors picked in the editor are sRGB; lighting is linear).
inline float srgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
inline float linearToSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }

// Column-major 4x4 matrix (m[column][row]), matching what shaders receive.
struct Mat4 {
    float m[4][4] = {};

    static Mat4 identity() {
        Mat4 r;
        for (int i = 0; i < 4; ++i) r.m[i][i] = 1.0f;
        return r;
    }
};

inline Mat4 operator*(const Mat4& a, const Mat4& b) {
    Mat4 r;
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row) {
            float s = 0;
            for (int k = 0; k < 4; ++k) s += a.m[k][row] * b.m[c][k];
            r.m[c][row] = s;
        }
    return r;
}

inline Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 normalize(Vec3 v) {
    float l = std::sqrt(dot(v, v));
    return l > 0 ? v * (1.0f / l) : v;
}

// Right-handed view matrix (camera looks down -Z in view space).
inline Mat4 lookAt(Vec3 eye, Vec3 target, Vec3 up) {
    Vec3 f = normalize(target - eye);
    Vec3 s = normalize(cross(f, up));
    Vec3 u = cross(s, f);
    Mat4 r = Mat4::identity();
    r.m[0][0] = s.x; r.m[1][0] = s.y; r.m[2][0] = s.z;
    r.m[0][1] = u.x; r.m[1][1] = u.y; r.m[2][1] = u.z;
    r.m[0][2] = -f.x; r.m[1][2] = -f.y; r.m[2][2] = -f.z;
    r.m[3][0] = -dot(s, eye);
    r.m[3][1] = -dot(u, eye);
    r.m[3][2] = dot(f, eye);
    return r;
}

// Vulkan clip space: depth 0..1, Y pointing down (flipped here so +Y is up on screen).
inline Mat4 perspective(float fovYRadians, float aspect, float zNear, float zFar) {
    float f = 1.0f / std::tan(fovYRadians * 0.5f);
    Mat4 r;
    r.m[0][0] = f / aspect;
    r.m[1][1] = -f;
    r.m[2][2] = zFar / (zNear - zFar);
    r.m[2][3] = -1.0f;
    r.m[3][2] = zNear * zFar / (zNear - zFar);
    return r;
}

// Vulkan clip space like perspective(): depth 0..1, Y flipped (same triangle winding).
inline Mat4 orthographic(float left, float right, float bottom, float top, float zNear, float zFar) {
    Mat4 r;
    r.m[0][0] = 2.0f / (right - left);
    r.m[1][1] = -2.0f / (top - bottom);
    r.m[2][2] = -1.0f / (zFar - zNear);
    r.m[3][0] = -(right + left) / (right - left);
    r.m[3][1] = (top + bottom) / (top - bottom);
    r.m[3][2] = -zNear / (zFar - zNear);
    r.m[3][3] = 1.0f;
    return r;
}

// Projects a world point; returns false if behind the camera. Output in [0,1] screen space.
inline bool projectToScreen(const Mat4& viewProj, Vec3 p, float& sx, float& sy, float& depth) {
    float x = viewProj.m[0][0] * p.x + viewProj.m[1][0] * p.y + viewProj.m[2][0] * p.z + viewProj.m[3][0];
    float y = viewProj.m[0][1] * p.x + viewProj.m[1][1] * p.y + viewProj.m[2][1] * p.z + viewProj.m[3][1];
    float z = viewProj.m[0][2] * p.x + viewProj.m[1][2] * p.y + viewProj.m[2][2] * p.z + viewProj.m[3][2];
    float w = viewProj.m[0][3] * p.x + viewProj.m[1][3] * p.y + viewProj.m[2][3] * p.z + viewProj.m[3][3];
    if (w <= 1e-4f) return false;
    sx = (x / w) * 0.5f + 0.5f;
    sy = (y / w) * 0.5f + 0.5f;
    depth = z / w;
    return true;
}

// Clips the segment a-b to what the camera sees (near plane and the four screen edges, done in
// clip space before the perspective divide) and returns the visible part in [0,1] screen space.
// Unlike projecting both ends, this keeps lines that pass behind the camera or off screen:
// a huge ground outline seen from inside still shows the part in front of the camera.
inline bool clipSegmentToScreen(const Mat4& viewProj, Vec3 a, Vec3 b, float& ax, float& ay, float& bx, float& by) {
    auto toClip = [&](Vec3 p, float c[4]) {
        for (int r = 0; r < 4; ++r) c[r] = viewProj.m[0][r] * p.x + viewProj.m[1][r] * p.y + viewProj.m[2][r] * p.z + viewProj.m[3][r];
    };
    float ca[4], cb[4];
    toClip(a, ca);
    toClip(b, cb);
    // Signed distances to the planes: x >= -w, x <= w, y >= -w, y <= w, z >= 0 (Vulkan depth 0..1).
    auto distances = [](const float c[4], float d[5]) {
        d[0] = c[3] + c[0];
        d[1] = c[3] - c[0];
        d[2] = c[3] + c[1];
        d[3] = c[3] - c[1];
        d[4] = c[2];
    };
    float da[5], db[5];
    distances(ca, da);
    distances(cb, db);
    float t0 = 0.0f, t1 = 1.0f;
    for (int i = 0; i < 5; ++i) {
        if (da[i] < 0.0f && db[i] < 0.0f) return false;  // completely outside this plane
        if (da[i] < 0.0f) t0 = std::fmax(t0, da[i] / (da[i] - db[i]));
        else if (db[i] < 0.0f) t1 = std::fmin(t1, da[i] / (da[i] - db[i]));
        if (t0 > t1) return false;
    }
    float pa[4], pb[4];
    for (int r = 0; r < 4; ++r) {
        pa[r] = ca[r] + (cb[r] - ca[r]) * t0;
        pb[r] = ca[r] + (cb[r] - ca[r]) * t1;
    }
    if (pa[3] <= 1e-7f || pb[3] <= 1e-7f) return false;
    ax = (pa[0] / pa[3]) * 0.5f + 0.5f;
    ay = (pa[1] / pa[3]) * 0.5f + 0.5f;
    bx = (pb[0] / pb[3]) * 0.5f + 0.5f;
    by = (pb[1] / pb[3]) * 0.5f + 0.5f;
    return true;
}

// Inverse of a general 4x4 matrix (identity if it is singular).
inline Mat4 inverse(const Mat4& a) {
    const float* m = &a.m[0][0];
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (std::fabs(det) < 1e-30f) return Mat4::identity();
    Mat4 r;
    float* o = &r.m[0][0];
    for (int i = 0; i < 16; ++i) o[i] = inv[i] / det;
    return r;
}

// Rotation of an entity as a 3x3 matrix r[row][col]: R = Ry(yaw) * Rx(pitch) * Rz(roll)
// (the same order as the shaders and the physics).
inline void rotationMatrix(float yaw, float pitch, float roll, float r[3][3]) {
    float ca = std::cos(yaw), sa = std::sin(yaw);
    float cb = std::cos(pitch), sb = std::sin(pitch);
    float cc = std::cos(roll), sc = std::sin(roll);
    const float yx[3][3] = {{ca, sa * sb, sa * cb}, {0, cb, -sb}, {-sa, ca * sb, ca * cb}};
    for (int i = 0; i < 3; ++i) {
        r[i][0] = yx[i][0] * cc + yx[i][1] * sc;
        r[i][1] = -yx[i][0] * sc + yx[i][1] * cc;
        r[i][2] = yx[i][2];
    }
}

}  // namespace me

// The names as they were used before Math.h moved from the renderer to the core.
namespace me::render {
using me::clipSegmentToScreen;
using me::cross;
using me::dot;
using me::inverse;
using me::linearToSrgb;
using me::lookAt;
using me::Mat4;
using me::normalize;
using me::orthographic;
using me::perspective;
using me::projectToScreen;
using me::rotationMatrix;
using me::srgbToLinear;
}  // namespace me::render
