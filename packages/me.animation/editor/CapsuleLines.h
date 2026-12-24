#pragma once
// A capsule as line segments, for overlays (hit capsules in the Scene view and in Animation Studio): a ring at each end
// of its segment, four lines between them and two half circles over each end.
#include <cmath>

#include "me/animation/AnimMath.h"

namespace me::editor {

// line(Vec3 from, Vec3 to) is called for every segment.
template <class Line>
void capsuleLines(Vec3 a, Vec3 b, float radius, Line&& line) {
    constexpr int kSides = 16;  // of a ring; a multiple of 4
    const Vec3 along = b - a;
    const float length = std::sqrt(lengthSq(along));
    const Vec3 axis = length > 1e-6f ? along * (1.0f / length) : Vec3{0, 1, 0};
    const Vec3 other = std::fabs(axis.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
    const Vec3 u = normalize(cross(axis, other)), v = cross(axis, u);
    const auto around = [&](Vec3 center, Vec3 x, Vec3 y, int step) {
        const float t = 6.2831853f * static_cast<float>(step) / static_cast<float>(kSides);
        return center + x * (radius * std::cos(t)) + y * (radius * std::sin(t));
    };
    for (int i = 0; i < kSides; ++i) {
        line(around(a, u, v, i), around(a, u, v, i + 1));
        if (length > 1e-6f) line(around(b, u, v, i), around(b, u, v, i + 1));
        if (i % (kSides / 4) == 0 && length > 1e-6f) line(around(a, u, v, i), around(b, u, v, i));
    }
    for (int i = 0; i < kSides / 2; ++i)
        for (const Vec3& side : {u, v}) {
            line(around(b, side, axis, i), around(b, side, axis, i + 1));
            line(around(a, side, axis * -1.0f, i), around(a, side, axis * -1.0f, i + 1));
        }
}

}  // namespace me::editor
