#include "Shadows.h"

#include <algorithm>
#include <cmath>

namespace me::render {
namespace {

Vec3 transformPoint(const Mat4& m, Vec3 p) {
    return {m.m[0][0] * p.x + m.m[1][0] * p.y + m.m[2][0] * p.z + m.m[3][0],
            m.m[0][1] * p.x + m.m[1][1] * p.y + m.m[2][1] * p.z + m.m[3][1],
            m.m[0][2] * p.x + m.m[1][2] * p.y + m.m[2][2] * p.z + m.m[3][2]};
}

Vec3 unproject(const Mat4& invProj, float x, float y, float z) {
    float v[4];
    for (int r = 0; r < 4; ++r) v[r] = invProj.m[0][r] * x + invProj.m[1][r] * y + invProj.m[2][r] * z + invProj.m[3][r];
    const float w = std::abs(v[3]) > 1e-12f ? v[3] : 1e-12f;
    return {v[0] / w, v[1] / w, v[2] / w};
}

float length(Vec3 v) { return std::sqrt(dot(v, v)); }

uint32_t ceilPowerOfTwo(float v) {
    uint32_t p = 1;
    while (static_cast<float>(p) < v && p < (1u << 30)) p *= 2;
    return p;
}

}  // namespace

// ================================================================================== math

Frustum Frustum::fromViewProj(const Mat4& m) {
    auto row = [&](int r, float out[4]) {
        for (int c = 0; c < 4; ++c) out[c] = m.m[c][r];
    };
    float r0[4], r1[4], r2[4], r3[4];
    row(0, r0);
    row(1, r1);
    row(2, r2);
    row(3, r3);
    Frustum f;
    for (int i = 0; i < 4; ++i) {
        f.planes[Left][i] = r3[i] + r0[i];
        f.planes[Right][i] = r3[i] - r0[i];
        f.planes[Bottom][i] = r3[i] + r1[i];
        f.planes[Top][i] = r3[i] - r1[i];
        f.planes[Near][i] = r2[i];  // Vulkan: 0 <= z
        f.planes[Far][i] = r3[i] - r2[i];
    }
    for (auto& p : f.planes) {
        const float len = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
        if (len > 1e-12f)
            for (float& v : p) v /= len;
    }
    return f;
}

bool Frustum::intersects(const Sphere& s, bool skipNear) const {
    for (int i = 0; i < 6; ++i) {
        if (skipNear && i == Near) continue;
        const float* p = planes[i];
        if (p[0] * s.center.x + p[1] * s.center.y + p[2] * s.center.z + p[3] < -s.radius) return false;
    }
    return true;
}

Mat4 orthographic(float left, float right, float bottom, float top, float zNear, float zFar) {
    Mat4 r;
    r.m[0][0] = 2.0f / (right - left);
    r.m[1][1] = -2.0f / (top - bottom);  // flipped like perspective(): same triangle winding as the camera
    r.m[2][2] = -1.0f / (zFar - zNear);
    r.m[3][0] = -(right + left) / (right - left);
    r.m[3][1] = (top + bottom) / (top - bottom);
    r.m[3][2] = -zNear / (zFar - zNear);
    r.m[3][3] = 1.0f;
    return r;
}

Mat4 lookAlong(Vec3 eye, Vec3 direction) {
    const Vec3 d = normalize(direction);
    const Vec3 up = std::abs(d.y) > 0.99f ? Vec3{0, 0, 1} : Vec3{0, 1, 0};
    return lookAt(eye, eye + d, up);
}

Sphere instanceBounds(const SceneInstance& in, Vec3 boundsMin, Vec3 boundsMax) {
    const Vec3 scale{in.scale[0], in.scale[1], in.scale[2]};
    const Vec3 c = (boundsMin + boundsMax) * 0.5f;
    const Vec3 h = (boundsMax - boundsMin) * 0.5f;
    const Vec3 sc{c.x * scale.x, c.y * scale.y, c.z * scale.z};
    float r[3][3];
    rotationMatrix(in.yaw, in.pitch, in.roll, r);
    Sphere s;
    s.center = {in.position[0] + r[0][0] * sc.x + r[0][1] * sc.y + r[0][2] * sc.z,
                in.position[1] + r[1][0] * sc.x + r[1][1] * sc.y + r[1][2] * sc.z,
                in.position[2] + r[2][0] * sc.x + r[2][1] * sc.y + r[2][2] * sc.z};
    s.radius = length(Vec3{h.x * std::abs(scale.x), h.y * std::abs(scale.y), h.z * std::abs(scale.z)});
    return s;
}

// ================================================================================== cascades

void ShadowPlanner::planCascades(const SceneView& view, const ShadowSettings& s, Vec3 towardsLight) {
    cascades_.clear();
    if (!s.enabled || dot(towardsLight, towardsLight) < 1e-12f) return;
    const uint32_t count = std::clamp<uint32_t>(s.cascadeCount, 1, kMaxCascades);
    const float n = std::max(view.nearPlane, 0.01f);
    const float f = std::min(view.farPlane, s.distance);
    if (f <= n * 1.001f) return;

    // split depths: a blend of even and logarithmic splits
    float splits[kMaxCascades + 1];
    splits[0] = n;
    for (uint32_t i = 1; i <= count; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(count);
        const float even = n + (f - n) * t;
        const float logarithmic = n * std::pow(f / n, t);
        splits[i] = even + (logarithmic - even) * s.cascadeSplit;
    }
    splits[count] = f;

    // the camera's four corner rays (view space), cut at each split depth
    const Mat4 invProj = inverse(view.projection);
    const Mat4 invView = inverse(view.view);
    Vec3 nearCorner[4], farCorner[4];
    for (int c = 0; c < 4; ++c) {
        const float x = (c & 1) ? 1.0f : -1.0f, y = (c & 2) ? 1.0f : -1.0f;
        nearCorner[c] = unproject(invProj, x, y, 0.0f);
        farCorner[c] = unproject(invProj, x, y, 1.0f);
    }
    auto at = [&](int c, float depth) {
        const Vec3 a = nearCorner[c], b = farCorner[c];
        const float da = -a.z, db = -b.z;
        const float t = std::abs(db - da) > 1e-9f ? (depth - da) / (db - da) : 0.0f;
        return transformPoint(invView, a + (b - a) * t);
    };

    const Vec3 dir = normalize(towardsLight) * -1.0f;  // where the light travels
    const Mat4 rotation = lookAlong({0, 0, 0}, dir);    // world -> light space (no translation)
    const Mat4 unrotation = inverse(rotation);
    const float resolution = static_cast<float>(std::max<uint32_t>(s.cascadeResolution, 16));
    for (uint32_t i = 0; i < count; ++i) {
        Vec3 corners[8];
        Vec3 center{0, 0, 0};
        for (int c = 0; c < 4; ++c) {
            corners[c] = at(c, splits[i]);
            corners[c + 4] = at(c, splits[i + 1]);
        }
        for (const Vec3& p : corners) center = center + p * 0.125f;
        float radius = 0.0f;
        for (const Vec3& p : corners) radius = std::max(radius, length(p - center));
        radius = std::ceil(radius * 16.0f) / 16.0f;  // the same every frame: the cascade's size never changes
        // 2 texels of margin on each side: snapping moves the map by up to one texel
        const float half = radius * resolution / std::max(resolution - 4.0f, 1.0f);
        const float texel = 2.0f * half / resolution;
        // snap the center to whole texels (in light space), so edges stay put while the camera moves
        Vec3 ls = transformPoint(rotation, center);
        ls.x = std::floor(ls.x / texel) * texel;
        ls.y = std::floor(ls.y / texel) * texel;
        center = transformPoint(unrotation, ls);

        ShadowCascade cascade;
        cascade.direction = dir;
        cascade.eye = center - dir * half;
        cascade.view = lookAlong(cascade.eye, dir);
        cascade.projection = orthographic(-half, half, -half, half, 0.0f, 2.0f * half);
        cascade.viewProj = cascade.projection * cascade.view;
        cascade.splitFar = splits[i + 1];
        cascade.texelWorld = texel;
        cascade.depthRange = 2.0f * half;
        cascade.frustum = Frustum::fromViewProj(cascade.viewProj);
        cascades_.push_back(cascade);
    }
}

// ================================================================================== local lights

bool ShadowPlanner::allocate(uint32_t size, Block& out) {
    // the smallest free block that fits (top-left first among equals), split down to `size`
    size_t best = free_.size();
    for (size_t i = 0; i < free_.size(); ++i) {
        const Block& b = free_[i];
        if (b.size < size) continue;
        if (best == free_.size()) {
            best = i;
            continue;
        }
        const Block& c = free_[best];
        if (b.size < c.size || (b.size == c.size && (b.y < c.y || (b.y == c.y && b.x < c.x)))) best = i;
    }
    if (best == free_.size()) return false;
    Block b = free_[best];
    free_.erase(free_.begin() + static_cast<std::ptrdiff_t>(best));
    while (b.size > size) {
        const uint32_t h = b.size / 2;
        free_.push_back({b.x + h, b.y, h});
        free_.push_back({b.x, b.y + h, h});
        free_.push_back({b.x + h, b.y + h, h});
        b.size = h;
    }
    out = b;
    return true;
}

void ShadowPlanner::planLocal(const SceneView& view, const ShadowSettings& s, std::span<const Candidate> candidates) {
    views_.clear();
    lights_.clear();
    if (!s.enabled || s.maxLocalShadows == 0 || candidates.empty()) return;
    const uint32_t atlas = std::max<uint32_t>(s.atlasSize, 64);

    struct Request {
        Candidate c;
        float coverage;   // how much of the screen the light's range covers (0..1)
        uint32_t faces;
        uint32_t size;
        uint64_t id;
    };
    std::vector<Request> requests;
    requests.reserve(candidates.size());
    const float tanHalf = std::tan(std::max(view.fovY, 0.01f) * 0.5f);
    for (const Candidate& c : candidates) {
        const SceneLight& l = *c.light;
        if (l.type == LightType::Directional || l.range <= 0.0f) continue;
        Request r;
        r.c = c;
        r.faces = l.type == LightType::Spot ? 1 : 6;
        const float d = length(l.position - view.cameraPosition);
        if (view.orthographic || d <= l.range) r.coverage = 1.0f;
        else r.coverage = std::min(1.0f, l.range / (std::sqrt(d * d - l.range * l.range) * tanHalf));
        r.id = l.id ? l.id : (uint64_t{1} << 40) + c.gpuLight;
        r.size = 0;
        requests.push_back(r);
    }
    // the most visible lights get shadows
    std::sort(requests.begin(), requests.end(), [](const Request& a, const Request& b) {
        if (a.coverage != b.coverage) return a.coverage > b.coverage;
        return a.id < b.id;
    });
    if (requests.size() > s.maxLocalShadows) requests.resize(s.maxLocalShadows);

    const uint32_t minTile = std::min(std::max<uint32_t>(64, atlas / 64), atlas / 8);
    for (Request& r : requests) {
        const uint32_t maxTile = r.faces == 1 ? atlas / 4 : atlas / 8;
        r.size = std::clamp(ceilPowerOfTwo(static_cast<float>(maxTile) * r.coverage), std::min(minTile, maxTile), maxTile);
    }
    // big tiles first (a buddy allocator packs best that way); stable order keeps the layout - and
    // with it the cached tiles - the same from frame to frame
    std::sort(requests.begin(), requests.end(), [](const Request& a, const Request& b) {
        if (a.size * a.size * a.faces != b.size * b.size * b.faces) return a.size * a.size * a.faces > b.size * b.size * b.faces;
        return a.id < b.id;
    });

    free_.assign(1, Block{0, 0, atlas});
    const float margin = static_cast<float>(s.pcfKernel / 2 + 1);  // texels kept inside the tile for filtering
    for (const Request& r : requests) {
        const SceneLight& l = *r.c.light;
        Block blocks[6];
        uint32_t size = r.size;
        bool placed = false;
        while (!placed && size >= std::min(minTile, r.size)) {
            uint32_t got = 0;
            while (got < r.faces && allocate(size, blocks[got])) ++got;
            if (got == r.faces) {
                placed = true;
                break;
            }
            for (uint32_t i = 0; i < got; ++i) free_.push_back(blocks[i]);  // give back, try smaller
            size /= 2;
        }
        if (!placed) continue;

        ShadowedLight shadowed;
        shadowed.gpuLight = r.c.gpuLight;
        shadowed.firstView = static_cast<uint32_t>(views_.size());
        shadowed.viewCount = r.faces;
        shadowed.strength = std::clamp(l.shadowStrength, 0.0f, 1.0f);
        lights_.push_back(shadowed);

        const float stretch = static_cast<float>(size) / std::max(1.0f, static_cast<float>(size) - 2.0f * margin);
        const float nearPlane = std::clamp(l.range * 0.01f, 0.02f, 0.5f);
        static const Vec3 kFaces[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        for (uint32_t face = 0; face < r.faces; ++face) {
            ShadowView v;
            v.gpuLight = r.c.gpuLight;
            v.face = face;
            v.key = (r.id << 3) | face;
            v.position = l.position;
            float tanHalfFov;
            Vec3 dir;
            if (r.faces == 1) {
                dir = normalize(l.direction);
                tanHalfFov = std::tan(std::clamp(l.outerAngle, 0.01f, 1.4f)) * stretch;
            } else {
                dir = kFaces[face];
                tanHalfFov = stretch;  // 90 degrees + the filtering margin
            }
            v.view = lookAlong(l.position, dir);
            v.projection = perspective(2.0f * std::atan(tanHalfFov), 1.0f, nearPlane, std::max(l.range, nearPlane * 2.0f));
            v.viewProj = v.projection * v.view;
            v.texelPerMeter = 2.0f * tanHalfFov / static_cast<float>(size);
            v.x = blocks[face].x;
            v.y = blocks[face].y;
            v.size = size;
            v.frustum = Frustum::fromViewProj(v.viewProj);
            v.reach = {l.position, l.range};
            views_.push_back(v);
        }
    }
}

void ShadowPlanner::resolveCache(bool enabled) {
    std::unordered_map<uint64_t, CacheEntry> next;
    next.reserve(views_.size());
    for (ShadowView& v : views_) {
        auto it = cache_.find(v.key);
        const bool valid = enabled && it != cache_.end() && it->second.x == v.x && it->second.y == v.y && it->second.size == v.size &&
                           it->second.hash == v.hash;
        v.render = !valid;
        next[v.key] = {v.x, v.y, v.size, v.hash};
    }
    // Lights without tiles this frame are forgotten: another light may draw over their old tiles.
    cache_.swap(next);
}

}  // namespace me::render
