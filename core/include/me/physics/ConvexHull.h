#pragma once
// The convex hull of a set of points as triangles (quickhull). For what reads ColliderShape::ConvexHull without the
// physics package: the navigation bake and the outlines in the editor. (Physics itself uses Jolt's hull.)
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

#include "me/core/Math.h"

namespace me {

// Indices into `points`, three per triangle, counter-clockwise seen from outside. Stops at `maxVertices` corners, furthest
// first (0: no limit; Jolt's hulls have at most 256). Empty: fewer than four points, or all of them in one plane.
inline std::vector<uint32_t> convexHull(const std::vector<Vec3>& points, uint32_t maxVertices = 256) {
    struct Face {
        uint32_t v[3];
        Vec3 normal;
        float offset = 0.0f;
        std::vector<uint32_t> outside;  // points in front of it, each in the list of one face
        bool alive = true;
    };
    const auto cross = [](Vec3 a, Vec3 b) { return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; };
    const auto dot = [](Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
    const auto count = static_cast<uint32_t>(points.size());
    if (count < 4) return {};

    // four corners to start from: far apart, then far from their line, then far from their plane
    const auto furthest = [&](auto&& measure) {
        uint32_t best = 0;
        float most = -1.0f;
        for (uint32_t i = 0; i < count; ++i)
            if (const float m = measure(points[i]); m > most) {
                most = m;
                best = i;
            }
        return std::pair{best, most};
    };
    const uint32_t a = furthest([&](Vec3 p) { return lengthSq(p - points[0]); }).first;
    const auto [b, span] = furthest([&](Vec3 p) { return lengthSq(p - points[a]); });
    const float size = std::sqrt(std::max(span, 0.0f)), epsilon = 1e-5f * size;
    if (!(size > 0.0f)) return {};
    const Vec3 along = (points[b] - points[a]) * (1.0f / size);
    const auto [c, wide] = furthest([&](Vec3 p) { return lengthSq(cross(p - points[a], along)); });
    if (std::sqrt(std::max(wide, 0.0f)) <= epsilon) return {};
    const Vec3 up = normalize(cross(points[b] - points[a], points[c] - points[a]));
    const auto [d, deep] = furthest([&](Vec3 p) { return std::fabs(dot(p - points[a], up)); });
    if (deep <= epsilon) return {};

    const Vec3 middle = (points[a] + points[b] + points[c] + points[d]) * 0.25f;
    std::vector<Face> faces;
    const auto addFace = [&](uint32_t i, uint32_t j, uint32_t k) {
        Face f{{i, j, k}, {}, 0.0f, {}, true};
        const Vec3 n = cross(points[j] - points[i], points[k] - points[i]);
        const float length = std::sqrt(lengthSq(n));
        f.normal = length > 0.0f ? n * (1.0f / length) : Vec3{};  // (a sliver has nothing in front of it)
        f.offset = dot(f.normal, points[i]);
        faces.push_back(std::move(f));
    };
    const uint32_t start[4][3] = {{a, b, c}, {a, d, b}, {b, d, c}, {c, d, a}};
    for (const auto& f : start) {
        const Vec3 n = cross(points[f[1]] - points[f[0]], points[f[2]] - points[f[0]]);
        if (dot(n, middle - points[f[0]]) > 0.0f) addFace(f[0], f[2], f[1]);
        else addFace(f[0], f[1], f[2]);
    }
    const auto distance = [&](const Face& f, uint32_t p) { return dot(f.normal, points[p]) - f.offset; };
    const auto assign = [&](uint32_t p, size_t from) {
        for (size_t i = from; i < faces.size(); ++i)
            if (distance(faces[i], p) > epsilon) {
                faces[i].outside.push_back(p);
                return;
            }
    };
    for (uint32_t p = 0; p < count; ++p) assign(p, 0);

    for (uint32_t corners = 4; maxVertices == 0 || corners < maxVertices; ++corners) {
        // the point furthest outside becomes the next corner
        uint32_t next = UINT32_MAX;
        float most = 0.0f;
        for (const Face& f : faces)
            if (f.alive)
                for (uint32_t p : f.outside)
                    if (const float m = distance(f, p); m > most) {
                        most = m;
                        next = p;
                    }
        if (next == UINT32_MAX) break;
        std::map<std::pair<uint32_t, uint32_t>, bool> edges;  // of the faces it sees
        std::vector<uint32_t> loose;
        for (Face& f : faces) {
            if (!f.alive || distance(f, next) <= epsilon) continue;
            f.alive = false;
            for (int k = 0; k < 3; ++k) edges[{f.v[k], f.v[(k + 1) % 3]}] = true;
            loose.insert(loose.end(), f.outside.begin(), f.outside.end());
        }
        std::erase_if(faces, [](const Face& f) { return !f.alive; });
        const size_t added = faces.size();
        for (const auto& [edge, seen] : edges)
            if (!edges.contains({edge.second, edge.first})) addFace(edge.first, edge.second, next);
        for (uint32_t p : loose)
            if (p != next) assign(p, added);
    }

    std::vector<uint32_t> out;
    out.reserve(faces.size() * 3);
    for (const Face& f : faces) out.insert(out.end(), {f.v[0], f.v[1], f.v[2]});
    return out;
}

}  // namespace me
