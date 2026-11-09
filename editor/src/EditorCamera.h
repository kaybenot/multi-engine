#pragma once
#include <algorithm>
#include <cmath>

#include "me/render/Math.h"

namespace me::editor {

// Fly camera: hold the right mouse button in the viewport to look around, WASD + Q/E to move,
// Shift to go faster, the mouse wheel changes speed. F frames the selected entity.
struct EditorCamera {
    Vec3 position{0.0f, 60.0f, 90.0f};
    float yaw = 0.0f;      // 0 = looking towards -Z
    float pitch = -0.6f;
    float speed = 40.0f;   // units per second (wheel while flying: 0.01 .. 100000)
    float fovY = 1.0472f;  // 60 degrees
    float zNear = 0.1f;
    float zFar = 4000.0f;

    Vec3 forward() const {
        return {-std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
    }
    Vec3 right() const { return {std::cos(yaw), 0.0f, -std::sin(yaw)}; }
    Vec3 up() const { return render::cross(right(), forward()); }

    void rotate(float dx, float dy) {
        yaw -= dx * 0.004f;
        pitch = std::clamp(pitch - dy * 0.004f, -1.55f, 1.55f);
    }
    void move(float f, float r, float u, float dt, bool fast) {
        float s = speed * dt * (fast ? 4.0f : 1.0f);
        position = position + forward() * (f * s) + right() * (r * s) + Vec3{0, u * s, 0};
    }
    void focus(Vec3 target, float distance = 25.0f) { position = target - forward() * distance; }

    render::Mat4 view() const { return render::lookAt(position, position + forward(), {0.0f, 1.0f, 0.0f}); }
    render::Mat4 projection(float aspect) const { return render::perspective(fovY, aspect, zNear, zFar); }
    render::Mat4 viewProj(float aspect) const { return projection(aspect) * view(); }

    // OpenGL-style projection (Y up, depth -1..1) for ImGuizmo, which assumes GL conventions.
    render::Mat4 projectionGL(float aspect) const {
        float f = 1.0f / std::tan(fovY * 0.5f);
        render::Mat4 r;
        r.m[0][0] = f / aspect;
        r.m[1][1] = f;
        r.m[2][2] = (zFar + zNear) / (zNear - zFar);
        r.m[2][3] = -1.0f;
        r.m[3][2] = 2.0f * zFar * zNear / (zNear - zFar);
        return r;
    }

    // World-space ray through a point of the viewport (u, v in 0..1, v pointing down).
    Vec3 rayDirection(float u, float v, float aspect) const {
        float t = std::tan(fovY * 0.5f);
        float x = (u * 2.0f - 1.0f) * t * aspect;
        float y = (1.0f - v * 2.0f) * t;
        return render::normalize(forward() + right() * x + up() * y);
    }
};

}  // namespace me::editor
