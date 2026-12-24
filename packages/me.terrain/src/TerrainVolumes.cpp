#include "me/terrain/TerrainVolumes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#include "me/terrain/TerrainMaterial.h"
#include "me/world/Builtins.h"

namespace me {
namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kInf = std::numeric_limits<float>::max();

float saturate(float x) { return std::clamp(x, 0.0f, 1.0f); }
float smoothstep(float a, float b, float x) {
    const float t = saturate((x - a) / (b - a));
    return t * t * (3.0f - 2.0f * t);
}
// Polynomial smooth minimum / maximum (k: how far apart the values blend).
float smin(float a, float b, float k) {
    if (k <= 1e-5f) return std::min(a, b);
    const float h = saturate(0.5f + 0.5f * (b - a) / k);
    return b + (a - b) * h - k * h * (1.0f - h);
}
float smax(float a, float b, float k) { return -smin(-a, -b, k); }
float ridged(float x, float z, uint32_t seed) { return 1.0f - std::abs(terrainNoise(x, z, seed) * 2.0f - 1.0f); }

bool hasEmbankment(TerrainShape s) {
    return s == TerrainShape::Plateau || s == TerrainShape::Ramp || s == TerrainShape::Road || s == TerrainShape::River;
}
bool isSpline(TerrainShape s) { return s == TerrainShape::Road || s == TerrainShape::River; }
TerrainShape shapeOf(const TerrainVolume& v) {
    return v.shape < static_cast<uint32_t>(TerrainShape::Count) ? static_cast<TerrainShape>(v.shape) : TerrainShape::Plateau;
}

// The volume's own frame: local u along its x axis, w along its z axis (yaw only).
struct Frame {
    float cx = 0, cz = 0, cy = 0, c = 1, s = 0, hx = 1, hz = 1;
    explicit Frame(const PlacedVolume& pv) {
        cx = pv.position.x;
        cz = pv.position.z;
        cy = pv.position.y;
        c = std::cos(pv.yaw);
        s = std::sin(pv.yaw);
        hx = std::max(std::abs(pv.volume.size.x) * 0.5f, 0.1f);
        hz = std::max(std::abs(pv.volume.size.z) * 0.5f, 0.1f);
    }
    void local(float x, float z, float& u, float& w) const {
        const float dx = x - cx, dz = z - cz;
        u = dx * c - dz * s;
        w = dx * s + dz * c;
    }
    Vec3 world(float u, float w, float y) const { return {cx + u * c + w * s, y, cz - u * s + w * c}; }
};

// Signed distance to the footprint (meters; negative inside).
float footprintDistance(const TerrainVolume& v, const Frame& f, float u, float w) {
    if (v.ellipse) {
        const float k = std::sqrt((u / f.hx) * (u / f.hx) + (w / f.hz) * (w / f.hz));
        if (k < 1e-4f) return -std::min(f.hx, f.hz);
        const float gx = u / (f.hx * f.hx), gz = w / (f.hz * f.hz);
        const float g = std::sqrt(gx * gx + gz * gz) / k;  // |grad k|
        return (k - 1.0f) / std::max(g, 1e-6f);
    }
    const float qx = std::abs(u) - f.hx, qz = std::abs(w) - f.hz;
    const float ox = std::max(qx, 0.0f), oz = std::max(qz, 0.0f);
    return std::sqrt(ox * ox + oz * oz) + std::min(std::max(qx, qz), 0.0f);
}

float edgeNoise(const TerrainVolume& v, float x, float z) {
    if (v.noise <= 0.0f) return 0.0f;
    const float inv = 1.0f / std::max(v.noiseScale, 0.5f);
    return (terrainNoise(x * inv, z * inv, v.seed * 31u + 5u) - 0.5f) * 2.0f;
}

// ---- splines (roads, rivers)
std::vector<Vec3> splinePoints(const PlacedVolume& pv, float spacing) { return splineLine(volumePath(pv), std::max(spacing, 0.25f)); }

// Points that say how far the curve goes: its own, or places along it where handles take it elsewhere.
std::vector<Vec3> extentOf(const PlacedVolume& pv) {
    const SplineShape path = volumePath(pv);
    if (path.kind == SplineKind::Bezier) return splineLine(path, 2.0f);
    std::vector<Vec3> out;
    for (const SplinePoint& p : path.points) out.push_back(p.position);
    return out;
}

// What one sample of a shape is: the shape's height there (terrain-local meters) and how much of it applies.
struct ShapeSample {
    float target = 0.0f;  // embankment shapes: the top; others: base level + delta
    float delta = 0.0f;   // additive shapes
    float weight = 0.0f;  // 0..1 footprint / profile weight
    float outside = kInf; // embankment shapes: meters outside the top (<= 0 inside)
};

float tanSlope(const TerrainVolume& v) { return std::tan(std::clamp(v.slope, 1.0f, 89.0f) * kPi / 180.0f); }

// How far (meters, horizontally) embankments may need to reach: from the shape's own heights
// to anywhere between groundMin and groundMax (world y), at the volume's slope.
float embankmentReach(const PlacedVolume& pv, float groundMin, float groundMax) {
    const TerrainVolume& v = pv.volume;
    float lo = pv.position.y, hi = pv.position.y;
    const TerrainShape shape = shapeOf(v);
    if (shape == TerrainShape::Ramp || shape == TerrainShape::River) {
        lo = std::min(lo, pv.position.y + v.size.y * (shape == TerrainShape::River ? -1.0f : 1.0f));
        hi = std::max(hi, pv.position.y + v.size.y);
    }
    if (isSpline(shape))
        for (const Vec3 p : extentOf(pv)) {
            lo = std::min(lo, p.y - std::abs(v.size.y));
            hi = std::max(hi, p.y);
        }
    const float span = std::max(hi - std::min(groundMin, lo), std::max(groundMax, hi) - lo) + 2.0f;
    return std::max(v.falloff, 0.0f) + std::min(span / tanSlope(v), 600.0f);
}

// Additive profiles (hill, mountain, ...): -1..1 of size.y, and the footprint weight.
float profileOf(const TerrainVolume& v, const Frame& f, float u, float w, float x, float z, float& weight) {
    const TerrainShape shape = shapeOf(v);
    const float k = std::sqrt((u / f.hx) * (u / f.hx) + (w / f.hz) * (w / f.hz));
    const float n = edgeNoise(v, x, z);
    weight = k < 1.0f ? 1.0f : 0.0f;
    switch (shape) {
        case TerrainShape::Hill: {
            if (k >= 1.0f) return 0.0f;
            const float p = 0.5f + 0.5f * std::cos(kPi * k);
            return p * (1.0f + n * 0.6f * v.noise);
        }
        case TerrainShape::Mountain: {
            if (k >= 1.0f) return 0.0f;
            const float amount = saturate(v.noise);
            const float scale = 1.0f / std::max(std::min(f.hx, f.hz) * 0.25f, 1.0f);
            // a warped outline, so no mountain is a perfect cone
            const float warpX = (terrainNoise(x * scale * 0.5f + 7.0f, z * scale * 0.5f, v.seed + 3u) - 0.5f) * 2.0f;
            const float warpZ = (terrainNoise(x * scale * 0.5f, z * scale * 0.5f - 5.0f, v.seed + 4u) - 0.5f) * 2.0f;
            const float kw = std::clamp(k + (warpX * 0.6f + warpZ * 0.4f) * 0.14f * amount, 0.0f, 1.0f);
            const float b = 1.0f - kw;
            const float base = 0.62f * b * b + 0.38f * b;  // concave flanks, a defined peak
            // gullies running down from the peak between ridges
            const float theta = std::atan2(w / f.hz, u / f.hx);
            const float ridges = 5.0f + static_cast<float>(v.seed % 4u);
            const float g = std::pow(std::abs(std::cos(theta * ridges * 0.5f + warpZ * 1.8f + kw * 2.5f)), 0.6f);
            const float mid = smoothstep(0.04f, 0.3f, k) * (1.0f - smoothstep(0.7f, 1.0f, k));
            const float gullies = 1.0f - amount * 0.3f * (1.0f - g) * mid;
            // ridged detail, stronger higher up
            const float rd = 0.6f * ridged(x * scale * 1.6f, z * scale * 1.6f, v.seed) + 0.4f * ridged(x * scale * 3.9f, z * scale * 3.9f, v.seed + 9u);
            const float detail = 1.0f + amount * (0.1f + 0.15f * base) * (rd - 0.6f);
            return base * gullies * detail * smoothstep(1.0f, 0.88f, kw);
        }
        case TerrainShape::Crater: {
            if (k >= 1.0f) return 0.0f;
            const float bowl = k < 0.78f ? -(1.0f - (k / 0.78f) * (k / 0.78f)) : 0.0f;
            const float rim = 0.32f * std::exp(-((k - 0.8f) / 0.12f) * ((k - 0.8f) / 0.12f)) * smoothstep(1.0f, 0.88f, k);
            return (bowl + rim) * (1.0f + n * 0.4f * v.noise);
        }
        case TerrainShape::Ridge: {
            const float a = std::abs(u) / f.hx, along = std::abs(w) / f.hz;
            if (a >= 1.0f || along >= 1.0f) {
                weight = 0.0f;
                return 0.0f;
            }
            weight = 1.0f;
            const float crest = saturate(1.0f - a);
            const float p = crest * 0.5f + crest * crest * (3.0f - 2.0f * crest) * 0.5f;
            return p * (1.0f - smoothstep(0.6f, 1.0f, along)) * (1.0f + n * 0.5f * v.noise);
        }
        case TerrainShape::Valley: {
            const float a = std::abs(u) / f.hx, along = std::abs(w) / f.hz;
            if (a >= 1.0f || along >= 1.0f) {
                weight = 0.0f;
                return 0.0f;
            }
            weight = 1.0f;
            return -(1.0f - smoothstep(0.3f, 1.0f, a + n * 0.15f * v.noise)) * (1.0f - smoothstep(0.7f, 1.0f, along));
        }
        case TerrainShape::Noise: {
            const float d = footprintDistance(v, f, u, w);
            weight = smoothstep(0.0f, std::max(v.falloff, 0.5f), -d);
            const float inv = 1.0f / std::max(v.noiseScale, 0.5f);
            return (terrainNoise(x * inv, z * inv, v.seed * 13u + 3u) - 0.5f) * 2.0f * weight;
        }
        default: return 0.0f;
    }
}

// Applies one volume to `heights` (resolution^2) inside `rect`.
void applyHeights(const TerrainData& data, Vec3 origin, const PlacedVolume& pv, const TerrainRect& rect, std::vector<float>& heights,
                  float opacity) {
    const TerrainVolume& v = pv.volume;
    const TerrainShape shape = shapeOf(v);
    const Frame f(pv);
    const uint32_t n = data.resolution();
    const float cell = data.cellSize();
    const float strength = saturate(v.strength) * saturate(opacity);
    if (strength <= 0.0f || rect.empty()) return;
    const float base = pv.position.y - origin.y;  // the volume's level, terrain-local
    TerrainBlend blend = effectiveBlend(v);

    if (shape == TerrainShape::Smooth) {
        const int radius = std::clamp(static_cast<int>(std::lround(std::max(v.step, cell) / cell)), 1, 48);
        const TerrainRect area = rect.expanded(radius * 2).clamped(static_cast<int>(n), static_cast<int>(n));
        const int w = area.width(), h = area.height();
        std::vector<float> a(static_cast<size_t>(w) * h), b(a.size());
        for (int z = 0; z < h; ++z)
            for (int x = 0; x < w; ++x) a[static_cast<size_t>(z) * w + x] = heights[static_cast<size_t>(area.z0 + z) * n + static_cast<size_t>(area.x0 + x)];
        auto box = [&](std::vector<float>& src, std::vector<float>& dst, bool horizontal) {
            for (int z = 0; z < h; ++z)
                for (int x = 0; x < w; ++x) {
                    float sum = 0.0f;
                    int count = 0;
                    for (int k = -radius; k <= radius; ++k) {
                        const int sx = horizontal ? std::clamp(x + k, 0, w - 1) : x, sz = horizontal ? z : std::clamp(z + k, 0, h - 1);
                        sum += src[static_cast<size_t>(sz) * w + sx];
                        ++count;
                    }
                    dst[static_cast<size_t>(z) * w + x] = sum / static_cast<float>(count);
                }
        };
        for (int pass = 0; pass < 2; ++pass) {
            box(a, b, true);
            box(b, a, false);
        }
        for (int z = rect.z0; z < rect.z1; ++z)
            for (int x = rect.x0; x < rect.x1; ++x) {
                const float wx = origin.x + static_cast<float>(x) * cell, wz = origin.z + static_cast<float>(z) * cell;
                float u, ww;
                f.local(wx, wz, u, ww);
                const float m = smoothstep(0.0f, std::max(v.falloff, 0.5f), -footprintDistance(v, f, u, ww)) * strength;
                if (m <= 0.0f) continue;
                float& hv = heights[static_cast<size_t>(z) * n + static_cast<size_t>(x)];
                hv += (a[static_cast<size_t>(z - area.z0) * w + (x - area.x0)] - hv) * m;
            }
        return;
    }

    // roads / rivers: the nearest point of the spline for every sample (a distance raster)
    std::vector<float> dist, top;
    const float tanS = tanSlope(v);
    const float reach = embankmentReach(pv, origin.y + data.minHeight(), origin.y + data.maxHeight());
    if (isSpline(shape)) {
        const std::vector<Vec3> pts = splinePoints(pv, std::max(cell, 1.0f));
        if (pts.size() < 2) return;
        const int w = rect.width();
        dist.assign(static_cast<size_t>(w) * rect.height(), kInf);
        top.assign(dist.size(), 0.0f);
        const float half = std::max(v.width, 0.1f) * 0.5f;
        for (size_t i = 0; i + 1 < pts.size(); ++i) {
            const Vec3 a = pts[i], b = pts[i + 1];
            const float r = half + reach;
            const int x0 = std::max(rect.x0, static_cast<int>(std::floor((std::min(a.x, b.x) - r - origin.x) / cell)));
            const int x1 = std::min(rect.x1, static_cast<int>(std::ceil((std::max(a.x, b.x) + r - origin.x) / cell)) + 1);
            const int z0 = std::max(rect.z0, static_cast<int>(std::floor((std::min(a.z, b.z) - r - origin.z) / cell)));
            const int z1 = std::min(rect.z1, static_cast<int>(std::ceil((std::max(a.z, b.z) + r - origin.z) / cell)) + 1);
            const float ex = b.x - a.x, ez = b.z - a.z, len2 = std::max(ex * ex + ez * ez, 1e-8f);
            for (int z = z0; z < z1; ++z)
                for (int x = x0; x < x1; ++x) {
                    const float px = origin.x + static_cast<float>(x) * cell - a.x, pz = origin.z + static_cast<float>(z) * cell - a.z;
                    const float t = saturate((px * ex + pz * ez) / len2);
                    const float dx = px - ex * t, dz = pz - ez * t;
                    const float d = std::sqrt(dx * dx + dz * dz);
                    const size_t k = static_cast<size_t>(z - rect.z0) * w + static_cast<size_t>(x - rect.x0);
                    if (d < dist[k]) {
                        dist[k] = d;
                        top[k] = a.y + (b.y - a.y) * t - origin.y;
                    }
                }
        }
    }

    for (int z = rect.z0; z < rect.z1; ++z)
        for (int x = rect.x0; x < rect.x1; ++x) {
            const float wx = origin.x + static_cast<float>(x) * cell, wz = origin.z + static_cast<float>(z) * cell;
            float& hv = heights[static_cast<size_t>(z) * n + static_cast<size_t>(x)];
            const float h = hv;
            float u, w;
            f.local(wx, wz, u, w);
            float result = h;
            if (hasEmbankment(shape)) {
                float T = base, outside;
                if (isSpline(shape)) {
                    const size_t k = static_cast<size_t>(z - rect.z0) * rect.width() + static_cast<size_t>(x - rect.x0);
                    if (dist[k] >= kInf) continue;
                    outside = dist[k] - std::max(v.width, 0.1f) * 0.5f;
                    T = top[k];
                    if (shape == TerrainShape::River) T -= std::abs(v.size.y);
                } else {
                    outside = footprintDistance(v, f, u, w);
                    if (shape == TerrainShape::Ramp) T = base + v.size.y * saturate(w / (2.0f * f.hz) + 0.5f);
                }
                outside += edgeNoise(v, wx, wz) * v.noise * std::max(v.falloff, 2.0f);
                if (outside > reach) continue;
                const float k = std::max(v.falloff, 0.01f) * tanS * 0.5f;
                if (outside <= 0.0f) {
                    switch (blend) {
                        case TerrainBlend::Raise: result = std::max(h, T); break;
                        case TerrainBlend::Lower: result = std::min(h, T); break;
                        default: result = T; break;
                    }
                } else {
                    const float rise = outside * tanS;
                    switch (blend) {
                        case TerrainBlend::Raise: result = smax(h, T - rise, k); break;
                        case TerrainBlend::Lower: result = smin(h, T + rise, k); break;
                        default: result = smax(T - rise, smin(h, T + rise, k), k); break;
                    }
                }
            } else if (shape == TerrainShape::Terraces) {
                const float m = smoothstep(0.0f, std::max(v.falloff, 0.5f), -footprintDistance(v, f, u, w));
                if (m <= 0.0f) continue;
                const float s = std::max(v.step, 0.1f);
                const float q = (h - base) / s + edgeNoise(v, wx, wz) * v.noise * 0.3f;
                const float fl = std::floor(q), fr = q - fl;
                const float stepped = base + (fl + smoothstep(0.65f, 1.0f, fr)) * s;
                result = h + (stepped - h) * m;
            } else {
                float weight = 0.0f;
                const float p = profileOf(v, f, u, w, wx, wz, weight);
                if (weight <= 0.0f) continue;
                const float delta = v.size.y * p;
                switch (blend) {
                    case TerrainBlend::Set: {
                        const float m = smoothstep(0.0f, std::max(v.falloff, 0.5f), -footprintDistance(v, f, u, w));
                        result = h + (base + delta - h) * m;
                        break;
                    }
                    case TerrainBlend::Raise: result = std::max(h, base + delta); break;
                    case TerrainBlend::Lower: result = std::min(h, base + delta); break;
                    default: result = h + delta; break;
                }
            }
            hv = h + (result - h) * strength;
        }
}

// How much a volume paints at a world point (0..1).
float paintMaskAt(const PlacedVolume& pv, const Frame& f, float x, float z, const std::vector<Vec3>& spline) {
    const TerrainVolume& v = pv.volume;
    const TerrainShape shape = shapeOf(v);
    float outside;
    if (isSpline(shape)) {
        if (spline.size() < 2) return 0.0f;
        float best = kInf;
        for (size_t i = 0; i + 1 < spline.size(); ++i) {
            const Vec3 a = spline[i], b = spline[i + 1];
            const float ex = b.x - a.x, ez = b.z - a.z, len2 = std::max(ex * ex + ez * ez, 1e-8f);
            const float px = x - a.x, pz = z - a.z;
            const float t = saturate((px * ex + pz * ez) / len2);
            const float dx = px - ex * t, dz = pz - ez * t;
            best = std::min(best, dx * dx + dz * dz);
        }
        outside = std::sqrt(best) - std::max(v.width, 0.1f) * 0.5f;
    } else {
        float u, w;
        f.local(x, z, u, w);
        outside = footprintDistance(v, f, u, w);
    }
    outside += edgeNoise(pv.volume, x, z) * v.noise * std::max(v.falloff, 2.0f) * 0.5f;
    if (hasEmbankment(shape)) return 1.0f - smoothstep(0.0f, std::max(v.falloff * 0.5f, 0.5f), outside);
    return smoothstep(0.0f, std::max(v.falloff, 0.5f), -outside);
}

void applyPaint(const TerrainData& data, Vec3 origin, const PlacedVolume& pv, const TerrainRect& texels,
                std::array<std::vector<uint8_t>, TerrainData::kPlanes>& planes, float opacity) {
    const TerrainVolume& v = pv.volume;
    if (v.paintLayer < 0 || v.paintLayer >= static_cast<int32_t>(TerrainData::kMaxLayers) || v.paintStrength <= 0.0f || texels.empty()) return;
    const Frame f(pv);
    const uint32_t layer = static_cast<uint32_t>(v.paintLayer);
    const uint32_t pr = data.paintResolution();
    const float texel = data.size() / static_cast<float>(pr);
    const float amount = saturate(v.paintStrength) * saturate(opacity) * saturate(v.strength);
    // a coarser spline is enough for paint (it only decides the band)
    const std::vector<Vec3> spline = isSpline(shapeOf(v)) ? splinePoints(pv, std::max(texel * 2.0f, 1.0f)) : std::vector<Vec3>{};
    for (auto& p : planes)
        if (p.empty()) p.assign(size_t{pr} * pr * 4, 0);
    for (int z = texels.z0; z < texels.z1; ++z)
        for (int x = texels.x0; x < texels.x1; ++x) {
            const float wx = origin.x + (static_cast<float>(x) + 0.5f) * texel, wz = origin.z + (static_cast<float>(z) + 0.5f) * texel;
            const float a = paintMaskAt(pv, f, wx, wz, spline) * amount;
            if (a <= 0.0f) continue;
            const size_t i = (static_cast<size_t>(z) * pr + static_cast<size_t>(x)) * 4;
            for (uint32_t l = 0; l < TerrainData::kMaxLayers; ++l) {
                uint8_t& wv = planes[l / 4][i + l % 4];
                const float cur = static_cast<float>(wv);
                const float next = l == layer ? cur + (255.0f - cur) * a : cur * (1.0f - a);
                wv = static_cast<uint8_t>(std::lround(std::clamp(next, 0.0f, 255.0f)));
            }
        }
}

}  // namespace

// ================================================================================ public

EntityId volumeSplineEntity(const World& world, EntityId entity) {
    const ComponentId volumes = world.registry().idOf(kTerrainVolumeName);
    const auto* v = volumes == kInvalidComponent ? nullptr : static_cast<const TerrainVolume*>(world.get(volumes, entity));
    if (!v || !isSpline(shapeOf(*v))) return kInvalidEntity;
    for (const EntityId e : {v->spline, entity})
        if (e != kInvalidEntity && world.get<Spline>(e)) return e;
    return kInvalidEntity;
}

bool placeVolume(const World& world, EntityId entity, PlacedVolume& out) {
    const ComponentId volumes = world.registry().idOf(kTerrainVolumeName);
    const auto* v = volumes == kInvalidComponent ? nullptr : static_cast<const TerrainVolume*>(world.get(volumes, entity));
    const Transform* t = world.get<Transform>(entity);
    if (!v || !t) return false;
    out = {*v, t->position, yawOf(t->rotation), entity, {}};
    if (const EntityId spline = volumeSplineEntity(world, entity); spline != kInvalidEntity) out.path = placedSplineShape(world, spline);
    return true;
}

SplineShape volumePath(const PlacedVolume& pv) {
    if (!pv.path.points.empty()) return pv.path;
    SplineShape path;
    path.kind = SplineKind::UniformCatmullRom;
    const uint32_t n = std::min(pv.volume.pointCount, kVolumeMaxPoints);
    path.points.reserve(n);
    for (uint32_t i = 0; i < n; ++i) path.points.push_back({pv.position + pv.volume.points[i], 0.0f});
    return path;
}

VolumeBounds volumeBounds(const PlacedVolume& pv, float groundMin, float groundMax) {
    const TerrainVolume& v = pv.volume;
    const TerrainShape shape = shapeOf(v);
    const Frame f(pv);
    float reach = std::max(v.falloff, 0.0f) + 1.0f;
    if (hasEmbankment(shape)) reach = embankmentReach(pv, groundMin, groundMax) + 1.0f;
    if (shape == TerrainShape::Smooth) reach += std::max(v.step, 1.0f) * 2.0f;
    reach += v.noise * std::max(v.falloff, 2.0f);
    VolumeBounds b;
    if (isSpline(shape)) {
        b.minX = b.minZ = kInf;
        b.maxX = b.maxZ = -kInf;
        const std::vector<Vec3> extent = extentOf(pv);
        if (extent.empty()) return {pv.position.x, pv.position.z, pv.position.x, pv.position.z};
        for (const Vec3 p : extent) {
            b.minX = std::min(b.minX, p.x);
            b.maxX = std::max(b.maxX, p.x);
            b.minZ = std::min(b.minZ, p.z);
            b.maxZ = std::max(b.maxZ, p.z);
        }
        // Catmull-Rom overshoots a little: a fifth of the longest side more
        const float extra = std::max(b.maxX - b.minX, b.maxZ - b.minZ) * 0.2f + std::max(v.width, 0.1f) * 0.5f + reach;
        b.minX -= extra;
        b.minZ -= extra;
        b.maxX += extra;
        b.maxZ += extra;
        return b;
    }
    const float ex = std::abs(f.c) * f.hx + std::abs(f.s) * f.hz, ez = std::abs(f.s) * f.hx + std::abs(f.c) * f.hz;
    return {pv.position.x - ex - reach, pv.position.z - ez - reach, pv.position.x + ex + reach, pv.position.z + ez + reach};
}

TerrainRect samplesIn(const TerrainData& data, Vec3 origin, const VolumeBounds& b) {
    if (!data.valid()) return {};
    const float cell = data.cellSize();
    const TerrainRect r{static_cast<int>(std::floor((b.minX - origin.x) / cell)), static_cast<int>(std::floor((b.minZ - origin.z) / cell)),
                        static_cast<int>(std::ceil((b.maxX - origin.x) / cell)) + 1, static_cast<int>(std::ceil((b.maxZ - origin.z) / cell)) + 1};
    return r.clamped(static_cast<int>(data.resolution()), static_cast<int>(data.resolution()));
}

void sortVolumes(std::vector<PlacedVolume>& volumes) {
    std::stable_sort(volumes.begin(), volumes.end(), [](const PlacedVolume& a, const PlacedVolume& b) {
        if (a.volume.priority != b.volume.priority) return a.volume.priority < b.volume.priority;
        return a.id < b.id;
    });
}

void composeTerrain(TerrainData& data, Vec3 origin, const std::vector<PlacedVolume>& volumes, TerrainRect samples, const TerrainMaterial* material) {
    if (!data.valid() || data.runtimeOnly()) return;
    const int n = static_cast<int>(data.resolution());
    const TerrainRect rect = samples.clamped(n, n);
    if (rect.empty()) return;
    data.copyBaseToFinal(rect);
    const TerrainRect paint = data.paintRectOf(rect);
    const float groundMin = origin.y + data.minHeight(), groundMax = origin.y + data.maxHeight();
    for (const PlacedVolume& pv : volumes) {
        const VolumeBounds b = volumeBounds(pv, groundMin, groundMax);
        TerrainRect r = samplesIn(data, origin, b);
        r = {std::max(r.x0, rect.x0), std::max(r.z0, rect.z0), std::min(r.x1, rect.x1), std::min(r.z1, rect.z1)};
        if (r.empty()) continue;
        applyHeights(data, origin, pv, r, data.finalHeights(), 1.0f);
        TerrainRect pr = data.paintRectOf(r);
        pr = {std::max(pr.x0, paint.x0), std::max(pr.z0, paint.z0), std::min(pr.x1, paint.x1), std::min(pr.z1, paint.z1)};
        if (!pr.empty()) applyPaint(data, origin, pv, pr, data.finalPaint(), 1.0f);
    }
    if (material && material->usesMasks()) bakeMaskRules(data, origin, *material, paint);
    data.finalChanged(rect, paint);
}

void bakeMaskRules(TerrainData& data, Vec3 origin, const TerrainMaterial& material, const TerrainRect& texels) {
    const uint32_t pr = data.paintResolution();
    const TerrainRect t = texels.clamped(static_cast<int>(pr), static_cast<int>(pr));
    if (t.empty() || !data.valid()) return;
    const uint32_t count = static_cast<uint32_t>(std::min<size_t>(material.layers.size(), TerrainData::kMaxLayers));
    // the masks of the layers that read one (missing: ignored)
    std::vector<const TerrainMask*> masks(count, nullptr);
    bool any = false;
    for (uint32_t l = 0; l < count; ++l)
        if (material.layers[l].rule.usesMask()) {
            masks[l] = data.mask(material.layers[l].rule.mask);
            any = true;
        }
    if (!any) return;
    auto& planes = data.finalPaint();
    for (auto& plane : planes)
        if (plane.empty()) plane.assign(size_t{pr} * pr * 4, 0);
    const float texel = data.size() / static_cast<float>(pr);
    for (int z = t.z0; z < t.z1; ++z)
        for (int x = t.x0; x < t.x1; ++x) {
            const float lx = (static_cast<float>(x) + 0.5f) * texel, lz = (static_cast<float>(z) + 0.5f) * texel;
            const size_t at = static_cast<size_t>(z) * pr + static_cast<size_t>(x);
            float values[TerrainData::kMaxLayers];
            for (uint32_t l = 0; l < count; ++l) values[l] = masks[l] ? static_cast<float>(masks[l]->values[at]) / 255.0f : -1.0f;
            float rules[TerrainData::kMaxLayers];
            material.ruleWeights(data.height(lx, lz), data.normal(lx, lz), data.curvature(lx, lz), origin.x + lx, origin.z + lz, rules, values);
            bool shows = false;
            for (uint32_t l = 0; l < count; ++l) shows |= material.layers[l].rule.usesMask() && rules[l] > 0.002f;
            if (!shows) continue;  // the renderer's own rules are right here
            // painted over the rules (TerrainMaterial::layerWeights), then 255 in total
            float painted[TerrainData::kMaxLayers], sum = 0.0f;
            for (uint32_t l = 0; l < TerrainData::kMaxLayers; ++l) {
                painted[l] = l < count ? static_cast<float>(planes[l / 4][at * 4 + l % 4]) / 255.0f : 0.0f;
                sum += painted[l];
            }
            const float free = std::clamp(1.0f - sum, 0.0f, 1.0f), scale = sum > 1.0f ? 1.0f / sum : 1.0f;
            int total = 0, strongest = 0;
            uint8_t out[TerrainData::kMaxLayers] = {};
            for (uint32_t l = 0; l < count; ++l) {
                const float w = painted[l] * scale + free * rules[l];
                out[l] = static_cast<uint8_t>(std::lround(std::clamp(w, 0.0f, 1.0f) * 255.0f));
                total += out[l];
                if (out[l] > out[strongest]) strongest = static_cast<int>(l);
            }
            out[strongest] = static_cast<uint8_t>(std::clamp(out[strongest] + 255 - total, 0, 255));  // rounding: exactly covered
            for (uint32_t l = 0; l < TerrainData::kMaxLayers; ++l) planes[l / 4][at * 4 + l % 4] = out[l];
        }
}

TerrainRect stampVolume(TerrainData& data, Vec3 origin, const PlacedVolume& pv, float opacity) {
    if (!data.valid() || data.runtimeOnly()) return {};
    const TerrainRect r = samplesIn(data, origin, volumeBounds(pv, origin.y + data.minHeight(), origin.y + data.maxHeight()));
    if (r.empty()) return {};
    applyHeights(data, origin, pv, r, data.baseHeights(), opacity);
    applyPaint(data, origin, pv, data.paintRectOf(r), data.basePaint(), opacity);
    data.setDirty(true);
    return r;
}

std::vector<Vec3> volumeSpline(const PlacedVolume& volume, float spacing) { return splinePoints(volume, spacing); }

std::vector<Vec3> volumeOutline(const PlacedVolume& pv, int segments) {
    const TerrainShape shape = shapeOf(pv.volume);
    if (isSpline(shape)) return splinePoints(pv, 1.0f);
    const Frame f(pv);
    std::vector<Vec3> out;
    if (pv.volume.ellipse) {
        segments = std::max(segments, 8);
        for (int i = 0; i <= segments; ++i) {
            const float a = static_cast<float>(i) / static_cast<float>(segments) * 2.0f * kPi;
            out.push_back(f.world(std::cos(a) * f.hx, std::sin(a) * f.hz, f.cy));
        }
    } else {
        const float us[5] = {-f.hx, f.hx, f.hx, -f.hx, -f.hx}, ws[5] = {-f.hz, -f.hz, f.hz, f.hz, -f.hz};
        for (int i = 0; i < 5; ++i) out.push_back(f.world(us[i], ws[i], f.cy));
    }
    return out;
}

float volumeGrade(const PlacedVolume& pv) {
    const TerrainShape shape = shapeOf(pv.volume);
    if (shape == TerrainShape::Ramp) return std::atan2(std::abs(pv.volume.size.y), std::max(std::abs(pv.volume.size.z), 0.01f)) * 180.0f / kPi;
    if (!isSpline(shape)) return 0.0f;
    const std::vector<Vec3> pts = splinePoints(pv, 2.0f);
    float worst = 0.0f;
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        const float dxz = std::sqrt((pts[i + 1].x - pts[i].x) * (pts[i + 1].x - pts[i].x) + (pts[i + 1].z - pts[i].z) * (pts[i + 1].z - pts[i].z));
        if (dxz < 1e-3f) continue;
        worst = std::max(worst, std::atan2(std::abs(pts[i + 1].y - pts[i].y), dxz) * 180.0f / kPi);
    }
    return worst;
}

}  // namespace me
