#pragma once
// The pointer on a UI document drawn into a render texture in the world (UiDocument::targetTexture): an in-game
// screen, a terminal, a control panel. The texture is shown by any material, so the UI cannot know where each of its
// pixels lands; it takes the pointer on a rectangle in the world instead, the one the built-in Plane mesh covers on the
// document's entity (1 x 1 m in its local X / Z, scaled and turned by its Transform, texture u along X, v along Z).
// A ray from the camera through the pointer that hits the rectangle's front side gives a point of the document.
//
// No renderer and no world here (ui_tests check it): UiRender.cpp fills a UiSurface when it draws the document,
// UiWorld::processInput maps the next frame's pointer with it.
#include "me/core/Math.h"
#include "me/ui/UiModel.h"

namespace me::ui {

struct UiSurface {
    bool valid = false;
    me::Mat4 viewProj;                   // of the camera the view was drawn with
    me::Mat4 inverseViewProj;
    float viewWidth = 0, viewHeight = 0; // the view, in the pointer's units
    me::Vec3 center;                     // the rectangle's middle (world)
    me::Vec3 axisU;                      // from its left edge to its right edge (its width)
    me::Vec3 axisV;                      // from its top edge to its bottom edge (its height)
    Vec2 documentSize;                   // document units the texture shows
};

// The surface of an entity's built-in Plane: its position, rotation and scale (the plane's X and Z).
inline void planeSurface(UiSurface& s, me::Vec3 position, me::Quat rotation, me::Vec3 scale) {
    s.center = position;
    s.axisU = me::rotate(rotation, me::Vec3{scale.x, 0.0f, 0.0f});
    s.axisV = me::rotate(rotation, me::Vec3{0.0f, 0.0f, scale.z});
}

// The document point under the pointer (px, py in the view), false when the ray misses the rectangle, comes from
// behind it, or the surface is not valid.
inline bool surfacePoint(const UiSurface& s, float px, float py, Vec2& out) {
    if (!s.valid || s.viewWidth <= 0 || s.viewHeight <= 0) return false;
    const float x = px / s.viewWidth * 2.0f - 1.0f, y = py / s.viewHeight * 2.0f - 1.0f;
    auto unproject = [&](float z, me::Vec3& p) {
        const me::Mat4& m = s.inverseViewProj;
        const float v[4] = {x, y, z, 1.0f};
        float r[4];
        for (int row = 0; row < 4; ++row) r[row] = m.m[0][row] * v[0] + m.m[1][row] * v[1] + m.m[2][row] * v[2] + m.m[3][row] * v[3];
        if (std::fabs(r[3]) < 1e-12f) return false;
        p = {r[0] / r[3], r[1] / r[3], r[2] / r[3]};
        return true;
    };
    me::Vec3 nearPoint, farPoint;
    if (!unproject(0.0f, nearPoint) || !unproject(1.0f, farPoint)) return false;
    const me::Vec3 dir = farPoint - nearPoint;
    const me::Vec3 normal = me::cross(s.axisU, s.axisV);  // away from a viewer who sees U to the right and V down
    const float facing = me::dot(dir, normal);
    if (facing <= 1e-12f) return false;  // from behind (the picture is mirrored there) or along it
    const float t = me::dot(s.center - nearPoint, normal) / facing;
    if (t < 0.0f) return false;
    const me::Vec3 hit = nearPoint + dir * t - s.center;
    const float lu = me::dot(s.axisU, s.axisU), lv = me::dot(s.axisV, s.axisV);
    if (lu <= 1e-12f || lv <= 1e-12f) return false;
    const float u = me::dot(hit, s.axisU) / lu + 0.5f, v = me::dot(hit, s.axisV) / lv + 0.5f;
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) return false;
    out = {u * s.documentSize.x, v * s.documentSize.y};
    return true;
}

// The other way: where a document point shows in the view (px, py in the pointer's units), for tools that click an
// element (ui_interact). False when it is behind the camera.
inline bool surfaceToView(const UiSurface& s, Vec2 point, float& px, float& py) {
    if (!s.valid || s.documentSize.x <= 0 || s.documentSize.y <= 0) return false;
    const me::Vec3 p = s.center + s.axisU * (point.x / s.documentSize.x - 0.5f) + s.axisV * (point.y / s.documentSize.y - 0.5f);
    const me::Mat4& m = s.viewProj;
    float r[4];
    for (int row = 0; row < 4; ++row) r[row] = m.m[0][row] * p.x + m.m[1][row] * p.y + m.m[2][row] * p.z + m.m[3][row];
    if (r[3] <= 1e-6f) return false;
    px = (r[0] / r[3] * 0.5f + 0.5f) * s.viewWidth;
    py = (r[1] / r[3] * 0.5f + 0.5f) * s.viewHeight;
    return true;
}

}  // namespace me::ui
