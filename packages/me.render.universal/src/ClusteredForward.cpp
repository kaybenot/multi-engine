#include "ClusteredForward.h"

#include <algorithm>
#include <cmath>

namespace me::render {
namespace {

Vec3 transformPoint(const Mat4& m, Vec3 p) {
    return {m.m[0][0] * p.x + m.m[1][0] * p.y + m.m[2][0] * p.z + m.m[3][0],
            m.m[0][1] * p.x + m.m[1][1] * p.y + m.m[2][1] * p.z + m.m[3][1],
            m.m[0][2] * p.x + m.m[1][2] * p.y + m.m[2][2] * p.z + m.m[3][2]};
}

// (x, y, z, w) of m * (p, 1)
void transform4(const Mat4& m, Vec3 p, float out[4]) {
    for (int r = 0; r < 4; ++r) out[r] = m.m[0][r] * p.x + m.m[1][r] * p.y + m.m[2][r] * p.z + m.m[3][r];
}

Vec3 unproject(const Mat4& invProj, float x, float y, float z) {
    float v[4];
    for (int r = 0; r < 4; ++r) v[r] = invProj.m[0][r] * x + invProj.m[1][r] * y + invProj.m[2][r] * z + invProj.m[3][r];
    const float w = std::abs(v[3]) > 1e-12f ? v[3] : 1e-12f;
    return {v[0] / w, v[1] / w, v[2] / w};
}

bool sameMatrix(const Mat4& a, const Mat4& b) {
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            if (a.m[c][r] != b.m[c][r]) return false;
    return true;
}

void set4(float out[4], float x, float y, float z, float w) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

GpuLight pack(const SceneLight& l) {
    GpuLight g{};
    const Vec3 dir = normalize(l.direction);
    const float range = std::max(l.range, 0.001f);
    set4(g.positionRange, l.position.x, l.position.y, l.position.z, l.type == LightType::Directional ? 0.0f : range);
    set4(g.colorType, l.color[0] * l.intensity, l.color[1] * l.intensity, l.color[2] * l.intensity, static_cast<float>(l.type));
    const float outer = std::clamp(l.outerAngle, 0.001f, 3.13f);
    const float inner = std::clamp(l.innerAngle, 0.0f, outer);
    set4(g.directionCos, dir.x, dir.y, dir.z, std::cos(outer));
    switch (l.type) {
        case LightType::Spot: set4(g.params, std::cos(inner), 0, 0, 0); break;
        case LightType::Rect: set4(g.params, std::max(l.width, 0.0f) * 0.5f, std::max(l.height, 0.0f) * 0.5f, l.twoSided ? 1.0f : 0.0f, 0); break;
        case LightType::Disc: set4(g.params, std::max(l.width, 0.0f) * 0.5f, std::max(l.width, 0.0f) * 0.5f, l.twoSided ? 1.0f : 0.0f, 0); break;
        default: break;
    }
    const Vec3 right = normalize(l.right), up = normalize(l.up);
    set4(g.right, right.x, right.y, right.z, 0);
    set4(g.up, up.x, up.y, up.z, 0);
    return g;
}

}  // namespace

void ClusteredLights::buildClusterBounds(const SceneView& view) {
    const float n = std::max(view.nearPlane, 1e-4f), f = std::max(view.farPlane, n * 1.001f);
    if (bounds_.size() == kClusters && boundsNear_ == n && boundsFar_ == f && sameMatrix(boundsProjection_, view.projection)) return;
    bounds_.resize(kClusters);
    boundsProjection_ = view.projection;
    boundsNear_ = n;
    boundsFar_ = f;
    const Mat4 invProj = inverse(view.projection);
    for (uint32_t z = 0; z < kZ; ++z) {
        const float d0 = n * std::pow(f / n, static_cast<float>(z) / kZ);
        const float d1 = n * std::pow(f / n, static_cast<float>(z + 1) / kZ);
        for (uint32_t y = 0; y < kY; ++y)
            for (uint32_t x = 0; x < kX; ++x) {
                Aabb box{{1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
                for (int corner = 0; corner < 4; ++corner) {
                    const float nx = static_cast<float>(x + (corner & 1)) / kX * 2.0f - 1.0f;
                    const float ny = static_cast<float>(y + (corner >> 1)) / kY * 2.0f - 1.0f;
                    // the ray through this NDC point (near plane -> far plane), cut at the slice depths
                    const Vec3 a = unproject(invProj, nx, ny, 0.0f), b = unproject(invProj, nx, ny, 1.0f);
                    const float da = -a.z, db = -b.z;
                    for (float d : {d0, d1}) {
                        const float t = std::abs(db - da) > 1e-9f ? (d - da) / (db - da) : 0.0f;
                        const Vec3 p = a + (b - a) * t;
                        box.min = {std::min(box.min.x, p.x), std::min(box.min.y, p.y), std::min(box.min.z, p.z)};
                        box.max = {std::max(box.max.x, p.x), std::max(box.max.y, p.y), std::max(box.max.z, p.z)};
                    }
                }
                bounds_[(z * kY + y) * kX + x] = box;
            }
    }
}

void ClusteredLights::build(const SceneView& view, std::span<const SceneLight> lights, uint32_t maxLights) {
    lights_.clear();
    sources_.clear();
    indices_.clear();
    clusters_.assign(kClusters * 2, 0);
    globalCount_ = 0;
    const float n = std::max(view.nearPlane, 1e-4f), f = std::max(view.farPlane, n * 1.001f);
    const float logRatio = std::log(f / n);
    depthScale_ = static_cast<float>(kZ) / logRatio;
    depthBias_ = -static_cast<float>(kZ) * std::log(n) / logRatio;
    if (lights.empty() || maxLights == 0) return;

    // globals (directional) first, then positional lights - the nearest ones when over the limit
    std::vector<const SceneLight*> positional;
    for (const SceneLight& l : lights) {
        if (l.intensity <= 0.0f) continue;
        if (l.type == LightType::Directional) {
            if (lights_.size() < maxLights) {
                lights_.push_back(pack(l));
                sources_.push_back(&l);
            }
        } else if (l.range > 0.0f) {
            positional.push_back(&l);
        }
    }
    globalCount_ = static_cast<uint32_t>(lights_.size());
    const size_t room = maxLights - lights_.size();
    if (positional.size() > room) {
        const Vec3 eye = view.cameraPosition;
        auto distance = [&](const SceneLight* l) {
            const Vec3 d = l->position - eye;
            return std::sqrt(dot(d, d)) - l->range;
        };
        std::partial_sort(positional.begin(), positional.begin() + static_cast<std::ptrdiff_t>(room), positional.end(),
                          [&](const SceneLight* a, const SceneLight* b) { return distance(a) < distance(b); });
        positional.resize(room);
    }
    if (positional.empty()) return;

    buildClusterBounds(view);
    perCluster_.resize(kClusters);
    for (auto& c : perCluster_) c.clear();
    for (const SceneLight* l : positional) {
        const uint32_t index = static_cast<uint32_t>(lights_.size());
        const Vec3 c = transformPoint(view.view, l->position);
        const float r = l->range;
        const float depth = -c.z;
        if (depth + r < n || depth - r > f) continue;
        lights_.push_back(pack(*l));
        sources_.push_back(l);
        // depth slices
        auto slice = [&](float d) {
            const int s = static_cast<int>(std::floor(std::log(std::max(d, n)) * depthScale_ + depthBias_));
            return static_cast<uint32_t>(std::clamp(s, 0, static_cast<int>(kZ) - 1));
        };
        const uint32_t z0 = slice(depth - r), z1 = slice(depth + r);
        // screen rectangle: the projected corners of the sphere's box (cut at the near plane)
        float minX = 1e30f, minY = 1e30f, maxX = -1e30f, maxY = -1e30f;
        bool fullScreen = false;
        for (int corner = 0; corner < 8 && !fullScreen; ++corner) {
            Vec3 p{c.x + ((corner & 1) ? r : -r), c.y + ((corner & 2) ? r : -r), c.z + ((corner & 4) ? r : -r)};
            if (!view.orthographic) p.z = std::min(p.z, -n);
            float clip[4];
            transform4(view.projection, p, clip);
            if (clip[3] <= 1e-6f) {
                fullScreen = true;
                break;
            }
            const float x = clip[0] / clip[3] * 0.5f + 0.5f, y = clip[1] / clip[3] * 0.5f + 0.5f;
            minX = std::min(minX, x);
            maxX = std::max(maxX, x);
            minY = std::min(minY, y);
            maxY = std::max(maxY, y);
        }
        uint32_t x0 = 0, x1 = kX - 1, y0 = 0, y1 = kY - 1;
        if (!fullScreen) {
            if (maxX < 0 || maxY < 0 || minX > 1 || minY > 1) {
                lights_.pop_back();
                sources_.pop_back();
                continue;
            }
            auto tile = [](float v, uint32_t count) {
                return static_cast<uint32_t>(std::clamp(static_cast<int>(std::floor(v * count)), 0, static_cast<int>(count) - 1));
            };
            x0 = tile(minX, kX);
            x1 = tile(maxX, kX);
            y0 = tile(minY, kY);
            y1 = tile(maxY, kY);
        }
        bool any = false;
        for (uint32_t z = z0; z <= z1; ++z)
            for (uint32_t y = y0; y <= y1; ++y)
                for (uint32_t x = x0; x <= x1; ++x) {
                    const uint32_t ci = (z * kY + y) * kX + x;
                    const Aabb& b = bounds_[ci];
                    const float dx = std::max({b.min.x - c.x, 0.0f, c.x - b.max.x});
                    const float dy = std::max({b.min.y - c.y, 0.0f, c.y - b.max.y});
                    const float dz = std::max({b.min.z - c.z, 0.0f, c.z - b.max.z});
                    if (dx * dx + dy * dy + dz * dz > r * r) continue;
                    perCluster_[ci].push_back(index);
                    any = true;
                }
        if (!any) {
            lights_.pop_back();
            sources_.pop_back();
        }
    }
    for (uint32_t ci = 0; ci < kClusters; ++ci) {
        clusters_[ci * 2] = static_cast<uint32_t>(indices_.size());
        clusters_[ci * 2 + 1] = static_cast<uint32_t>(perCluster_[ci].size());
        indices_.insert(indices_.end(), perCluster_[ci].begin(), perCluster_[ci].end());
    }
}

}  // namespace me::render
