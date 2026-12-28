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

}  // namespace

// The strength of a light in the fog, any number from 0, as a part below 1 beside its type (me_lighting.slang: meLightInFog).
static float fogPart(float intensity) {
    const float s = std::clamp(intensity, 0.0f, 1000.0f);
    return s / (1.0f + s);
}

GpuLight packLight(const SceneLight& l) {
    GpuLight g{};
    const Vec3 dir = normalize(l.direction);
    const float range = std::max(l.range, 0.001f);
    set4(g.positionRange, l.position.x, l.position.y, l.position.z, l.type == LightType::Directional ? 0.0f : range);
    set4(g.colorType, l.color[0] * l.intensity, l.color[1] * l.intensity, l.color[2] * l.intensity,
         static_cast<float>(l.type) + fogPart(l.fogIntensity));
    const float outer = std::clamp(l.outerAngle, 0.001f, 3.13f);
    const float inner = std::clamp(l.innerAngle, 0.0f, outer);
    set4(g.directionCos, dir.x, dir.y, dir.z, std::cos(outer));
    switch (l.type) {
        case LightType::Spot: set4(g.params, std::cos(inner), 0, 0, 0); break;
        case LightType::Rect: set4(g.params, std::max(l.width, 0.0f) * 0.5f, std::max(l.height, 0.0f) * 0.5f, l.twoSided ? 1.0f : 0.0f, 0); break;
        case LightType::Disc: set4(g.params, std::max(l.width, 0.0f) * 0.5f, std::max(l.width, 0.0f) * 0.5f, l.twoSided ? 1.0f : 0.0f, 0); break;
        default: break;
    }
    if (l.patternLayer >= 0 && l.type != LightType::Rect && l.type != LightType::Disc) {
        g.params[1] = static_cast<float>(l.patternLayer + 1) * (l.patternRound && l.type == LightType::Spot ? -1.0f : 1.0f);
        g.params[2] = 1.0f / std::max(l.cookieSize, 0.001f);
        if (l.patternRound && l.type == LightType::Directional) g.params[1] = 0.0f;
    }
    const Vec3 right = normalize(l.right), up = normalize(l.up);
    g.params[3] = static_cast<float>(l.castShadows ? std::clamp(l.maskChannel, -1, 3) + 1 : 0);
    set4(g.right, right.x, right.y, right.z, l.shadowStrength);  // (of the shadow mask, until it gets a shadow map)
    set4(g.up, up.x, up.y, up.z, 0);
    if (l.inBase) g.params[3] = -1.0f;
    return g;
}

void ClusteredLights::buildClusterBounds(const SceneView& view) {
    const float n = std::max(view.nearPlane, 1e-4f), f = std::max(view.farPlane, n * 1.001f);
    if (bounds_.size() == kClusters && boundsNear_ == n && boundsFar_ == f && sameMatrix(boundsProjection_, view.projection)) return;
    bounds_.resize(kClusters);
    boundsProjection_ = view.projection;
    boundsNear_ = n;
    boundsFar_ = f;
    const Mat4 invProj = inverse(view.depthProjection());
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
                    const Vec3 a = unproject(invProj, nx, ny, 1.0f), b = unproject(invProj, nx, ny, 0.0f);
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

void ClusteredLights::build(const SceneView& view, std::span<const SceneLight> lights, uint32_t maxLights, bool gpu, std::span<const GpuLight> records) {
    lights_.clear();
    sources_.clear();
    indices_.clear();
    gpuBounds_.clear();
    gpu_ = gpu;
    if (gpu) clusters_.clear();
    else clusters_.assign(kClusters * 2, 0);
    globalCount_ = 0;
    const float n = std::max(view.nearPlane, 1e-4f), f = std::max(view.farPlane, n * 1.001f);
    const float logRatio = std::log(f / n);
    depthScale_ = static_cast<float>(kZ) / logRatio;
    depthBias_ = -static_cast<float>(kZ) * std::log(n) / logRatio;
    if ((lights.empty() || maxLights == 0) && records.empty()) return;

    // globals (directional) first, then positional lights - the nearest ones when over the limit
    std::vector<const SceneLight*> positional;
    for (const SceneLight& l : lights) {
        if (l.intensity <= 0.0f || maxLights == 0) continue;
        if (l.type == LightType::Directional) {
            if (lights_.size() < maxLights) {
                lights_.push_back(packLight(l));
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
    if (positional.empty() && records.empty()) return;

    if (!gpu) buildClusterBounds(view);
    // Every hit (cluster, light) goes into one flat list while each cluster counts its own; the clusters' lists are
    // laid out from the counts afterwards. The loop over a light's clusters runs a few hundred thousand times a frame
    // with many lights: plain pointers and comparisons there (a vector per cluster and std::max over a list made it
    // the most expensive thing of the frame in debug builds: checked iterators, calls that are not inlined).
    const Aabb* bounds = bounds_.data();
    uint32_t* counts = clusters_.data();  // [cluster * 2 + 1]
    size_t hitCount = 0;
    for (size_t entry = 0; entry < records.size() + positional.size(); ++entry) {
        const uint32_t index = static_cast<uint32_t>(lights_.size());
        const SceneLight* l = entry < records.size() ? nullptr : positional[entry - records.size()];
        const Vec3 center = l ? Vec3(l->position) : Vec3{records[entry].positionRange[0], records[entry].positionRange[1], records[entry].positionRange[2]};
        const Vec3 c = transformPoint(view.view, center);
        const float r = l ? l->range : records[entry].positionRange[3];
        const float depth = -c.z;
        if (depth + r < n || depth - r > f) continue;
        lights_.push_back(l ? packLight(*l) : records[entry]);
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
        if (gpu) {  // the clusters are tested on the GPU (csLightClusters)
            GpuLightBounds b{};
            set4(b.sphere, c.x, c.y, c.z, r);
            b.range[0] = x0 | x1 << 8;
            b.range[1] = y0 | y1 << 8;
            b.range[2] = z0 | z1 << 8;
            b.range[3] = index;
            gpuBounds_.push_back(b);
            continue;
        }
        // room for every cluster of the light's box
        const size_t cells = static_cast<size_t>(z1 - z0 + 1) * (y1 - y0 + 1) * (x1 - x0 + 1);
        if (hits_.size() < (hitCount + cells) * 2) hits_.resize(std::max((hitCount + cells) * 2, hits_.size() * 2));
        uint32_t* hits = hits_.data();
        const size_t before = hitCount;
        const float r2 = r * r;
        for (uint32_t z = z0; z <= z1; ++z)
            for (uint32_t y = y0; y <= y1; ++y) {
                uint32_t ci = (z * kY + y) * kX + x0;
                for (uint32_t x = x0; x <= x1; ++x, ++ci) {
                    const Aabb& b = bounds[ci];
                    // from the sphere's center to the box, along each axis (0 between its sides)
                    const float dx = c.x < b.min.x ? b.min.x - c.x : c.x > b.max.x ? c.x - b.max.x : 0.0f;
                    const float dy = c.y < b.min.y ? b.min.y - c.y : c.y > b.max.y ? c.y - b.max.y : 0.0f;
                    const float dz = c.z < b.min.z ? b.min.z - c.z : c.z > b.max.z ? c.z - b.max.z : 0.0f;
                    if (dx * dx + dy * dy + dz * dz > r2) continue;
                    hits[hitCount * 2] = ci;
                    hits[hitCount * 2 + 1] = index;
                    ++hitCount;
                    ++counts[ci * 2 + 1];
                }
            }
        if (hitCount == before) {  // touches no cluster
            lights_.pop_back();
            sources_.pop_back();
        }
    }
    if (gpu) return;
    // each cluster's range of the flat list, then its lights in the order they were found (ascending indices)
    cursor_.resize(kClusters);
    uint32_t* cursor = cursor_.data();
    uint32_t total = 0;
    for (uint32_t ci = 0; ci < kClusters; ++ci) {
        counts[ci * 2] = total;
        cursor[ci] = total;
        total += counts[ci * 2 + 1];
    }
    indices_.resize(total);
    uint32_t* indices = indices_.data();
    const uint32_t* hits = hits_.data();
    for (size_t i = 0; i < hitCount; ++i) indices[cursor[hits[i * 2]]++] = hits[i * 2 + 1];
}

}  // namespace me::render
