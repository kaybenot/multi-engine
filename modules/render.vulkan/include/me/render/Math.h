#pragma once
#include <cmath>

#include "me/core/Types.h"

namespace me::render {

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

}  // namespace me::render
