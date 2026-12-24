#pragma once
// Pose update LOD (docs/design/animation-stage3.md, animation-stage4.md): which models a client's cameras can see, so
// the ones outside every view get new bones less often. Pure functions.
#include <algorithm>
#include <cmath>

#include "me/core/Math.h"
#include "me/core/Types.h"

namespace me::anim {

// What a camera sees to the sides, up and down (no near or far plane: distance has its own steps).
struct PoseFrustum {
    WorldPosition position;
    Vec3 right{1, 0, 0}, up{0, 1, 0}, forward{0, 0, -1};
    // perspective: sine and cosine of half the angle across and up; orthographic: half the width and height (meters)
    bool orthographic = false;
    float sinX = 0.7f, cosX = 0.7f, sinY = 0.7f, cosY = 0.7f;
    float halfWidth = 0.0f, halfHeight = 0.0f;

    static PoseFrustum perspective(const WorldPosition& position, Quat rotation, float fovY, float aspect) {
        PoseFrustum f = placed(position, rotation);
        const float y = std::clamp(fovY, 0.01f, 3.12f) * 0.5f;
        const float x = std::atan(std::tan(y) * std::max(aspect, 0.01f));
        f.sinX = std::sin(x), f.cosX = std::cos(x), f.sinY = std::sin(y), f.cosY = std::cos(y);
        return f;
    }
    static PoseFrustum ortho(const WorldPosition& position, Quat rotation, float halfHeight, float aspect) {
        PoseFrustum f = placed(position, rotation);
        f.orthographic = true;
        f.halfHeight = halfHeight;
        f.halfWidth = halfHeight * aspect;
        return f;
    }
    // Whether a ball may be in the picture.
    bool sees(const WorldPosition& center, float radius) const {
        const Vec3 v = center - position;
        const float x = std::fabs(dot(v, right)), y = std::fabs(dot(v, up)), z = dot(v, forward);
        if (z < -radius) return false;
        if (orthographic) return x <= halfWidth + radius && y <= halfHeight + radius;
        return x * cosX - z * sinX <= radius && y * cosY - z * sinY <= radius;
    }

private:
    static PoseFrustum placed(const WorldPosition& position, Quat rotation) {
        PoseFrustum f;
        const Quat q = normalize(rotation);
        f.position = position;
        f.right = rotate(q, Vec3{1, 0, 0});
        f.up = rotate(q, Vec3{0, 1, 0});
        f.forward = rotate(q, Vec3{0, 0, -1});
        return f;
    }
};

}  // namespace me::anim
