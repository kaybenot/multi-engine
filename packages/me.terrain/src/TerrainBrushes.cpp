#include "me/terrain/TerrainBrushes.h"

#include <algorithm>
#include <cmath>

#include "me/terrain/TerrainMaterial.h"

namespace me {
namespace {

constexpr float kPi = 3.14159265358979f;

float saturate(float x) { return std::clamp(x, 0.0f, 1.0f); }
float smoothstep(float a, float b, float x) {
    const float t = saturate((x - a) / (b - a));
    return t * t * (3.0f - 2.0f * t);
}

struct Rng {
    uint32_t s;
    explicit Rng(uint32_t seed) : s(seed * 747796405u + 2891336453u) {}
    float next() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return static_cast<float>(s & 0xFFFFFF) / 16777216.0f;
    }
};

// Rotation and scale of the brush around its center: local meters -> brush space -1..1.
struct BrushFrame {
    float cx, cz, inv, c, s;
    BrushFrame(const Brush& b, float x, float z) : cx(x), cz(z), inv(2.0f / std::max(b.size, 0.01f)) {
        const float a = -b.rotation * kPi / 180.0f;
        c = std::cos(a);
        s = std::sin(a);
    }
    void uv(float x, float z, float& u, float& v) const {
        const float dx = (x - cx) * inv, dz = (z - cz) * inv;
        u = dx * c - dz * s;
        v = dx * s + dz * c;
    }
};

float softEdge(float r, float hardness) { return 1.0f - smoothstep(std::clamp(hardness, 0.0f, 0.98f), 1.0f, r); }

// bilinear base height (cells) and its gradient (meters per cell)
void heightGradient(const std::vector<float>& h, uint32_t n, float x, float z, float& height, float& gx, float& gz) {
    const int ix = std::clamp(static_cast<int>(x), 0, static_cast<int>(n) - 2), iz = std::clamp(static_cast<int>(z), 0, static_cast<int>(n) - 2);
    const float tx = x - static_cast<float>(ix), tz = z - static_cast<float>(iz);
    const size_t i = static_cast<size_t>(iz) * n + static_cast<size_t>(ix);
    const float a = h[i], b = h[i + 1], c = h[i + n], d = h[i + n + 1];
    gx = (b - a) * (1.0f - tz) + (d - c) * tz;
    gz = (c - a) * (1.0f - tx) + (d - b) * tx;
    height = a * (1 - tx) * (1 - tz) + b * tx * (1 - tz) + c * (1 - tx) * tz + d * tx * tz;
}

void addAt(std::vector<float>& h, uint32_t n, float x, float z, float amount) {
    const int ix = std::clamp(static_cast<int>(x), 0, static_cast<int>(n) - 2), iz = std::clamp(static_cast<int>(z), 0, static_cast<int>(n) - 2);
    const float tx = x - static_cast<float>(ix), tz = z - static_cast<float>(iz);
    const size_t i = static_cast<size_t>(iz) * n + static_cast<size_t>(ix);
    h[i] += amount * (1 - tx) * (1 - tz);
    h[i + 1] += amount * tx * (1 - tz);
    h[i + n] += amount * (1 - tx) * tz;
    h[i + n + 1] += amount * tx * tz;
}

void hydraulic(TerrainData& data, const Brush& b, const BrushFrame& f, const TerrainRect& rect, float dt) {
    std::vector<float>& h = data.baseHeights();
    const uint32_t n = data.resolution();
    const float cell = data.cellSize();
    const float area = static_cast<float>(rect.width() * rect.height());
    const int drops = std::clamp(static_cast<int>(area * saturate(b.strength) * dt * 6.0f), 1, 6000);
    static uint32_t counter = 0;
    Rng rng(b.seed + (++counter) * 9781u);
    constexpr float inertia = 0.05f, capacityFactor = 4.0f, minCapacity = 0.01f, depositRate = 0.3f, erodeRate = 0.3f, evaporate = 0.02f,
                    gravity = 4.0f;
    const float lo = static_cast<float>(std::max(rect.x0, 1)), hiX = static_cast<float>(std::min(rect.x1, static_cast<int>(n) - 1) - 1);
    const float loZ = static_cast<float>(std::max(rect.z0, 1)), hiZ = static_cast<float>(std::min(rect.z1, static_cast<int>(n) - 1) - 1);
    for (int d = 0; d < drops; ++d) {
        float x = lo + rng.next() * (hiX - lo), z = loZ + rng.next() * (hiZ - loZ);
        float u, v;
        f.uv(x * cell, z * cell, u, v);
        const float weight = brushMask(b, u, v);
        if (weight <= 0.0f || rng.next() > weight) continue;
        float dx = 0, dz = 0, speed = 1.0f, water = 1.0f, sediment = 0.0f;
        for (int life = 0; life < 40; ++life) {
            float height, gx, gz;
            heightGradient(h, n, x, z, height, gx, gz);
            dx = dx * inertia - gx * (1.0f - inertia);
            dz = dz * inertia - gz * (1.0f - inertia);
            const float len = std::sqrt(dx * dx + dz * dz);
            if (len < 1e-6f) break;
            dx /= len;
            dz /= len;
            const float nx = x + dx, nz = z + dz;
            if (nx < lo || nx > hiX || nz < loZ || nz > hiZ) break;
            float newHeight, ngx, ngz;
            heightGradient(h, n, nx, nz, newHeight, ngx, ngz);
            const float dh = newHeight - height;  // meters
            const float capacity = std::max(-dh / cell * speed * water * capacityFactor, minCapacity) * cell * 0.25f;
            if (sediment > capacity || dh > 0.0f) {
                const float deposit = dh > 0.0f ? std::min(dh, sediment) : (sediment - capacity) * depositRate;
                sediment -= deposit;
                addAt(h, n, x, z, deposit);
            } else {
                const float erode = std::min((capacity - sediment) * erodeRate, -dh) * weight;
                addAt(h, n, x, z, -erode);
                sediment += erode;
            }
            speed = std::sqrt(std::max(0.0f, speed * speed - dh / cell * gravity));
            water *= 1.0f - evaporate;
            x = nx;
            z = nz;
        }
    }
}

void thermal(TerrainData& data, const Brush& b, const BrushFrame& f, const TerrainRect& rect, float dt) {
    std::vector<float>& h = data.baseHeights();
    const uint32_t n = data.resolution();
    const float cell = data.cellSize();
    const float limit = std::tan(std::clamp(b.talus, 5.0f, 85.0f) * kPi / 180.0f) * cell;
    const int iterations = std::clamp(static_cast<int>(1.0f + saturate(b.strength) * dt * 40.0f), 1, 6);
    const int dxs[4] = {1, -1, 0, 0}, dzs[4] = {0, 0, 1, -1};
    for (int it = 0; it < iterations; ++it)
        for (int z = std::max(rect.z0, 1); z < std::min(rect.z1, static_cast<int>(n) - 1); ++z)
            for (int x = std::max(rect.x0, 1); x < std::min(rect.x1, static_cast<int>(n) - 1); ++x) {
                float u, v;
                f.uv(static_cast<float>(x) * cell, static_cast<float>(z) * cell, u, v);
                const float m = brushMask(b, u, v) * saturate(b.strength);
                if (m <= 0.0f) continue;
                float& hv = h[static_cast<size_t>(z) * n + static_cast<size_t>(x)];
                for (int k = 0; k < 4; ++k) {
                    float& hn = h[static_cast<size_t>(z + dzs[k]) * n + static_cast<size_t>(x + dxs[k])];
                    const float diff = hv - hn;
                    if (diff > limit) {
                        const float move = (diff - limit) * 0.25f * m;
                        hv -= move;
                        hn += move;
                    }
                }
            }
}

}  // namespace

const char* brushToolName(BrushTool tool) {
    switch (tool) {
        case BrushTool::Raise: return "Raise";
        case BrushTool::Lower: return "Lower";
        case BrushTool::Smooth: return "Smooth";
        case BrushTool::Flatten: return "Flatten";
        case BrushTool::SetHeight: return "Set Height";
        case BrushTool::Noise: return "Noise";
        case BrushTool::Terrace: return "Terrace";
        case BrushTool::Erosion: return "Erosion";
        case BrushTool::Thermal: return "Thermal Erosion";
        case BrushTool::Paint: return "Paint Layer";
        case BrushTool::RestoreAuto: return "Restore Rules";
        case BrushTool::Holes: return "Holes";
        default: return "?";
    }
}

const char* brushMaskName(BrushMask mask) {
    switch (mask) {
        case BrushMask::Soft: return "Soft";
        case BrushMask::Hard: return "Hard";
        case BrushMask::Square: return "Square";
        case BrushMask::Noise: return "Noise";
        case BrushMask::Rocky: return "Rocky";
        case BrushMask::Ring: return "Ring";
        case BrushMask::Streaks: return "Streaks";
        case BrushMask::Dots: return "Dots";
        case BrushMask::Texture: return "Texture";
        default: return "?";
    }
}

float brushMask(const Brush& b, float u, float v) {
    const float r = std::sqrt(u * u + v * v);
    const float noiseScale = 1.0f / std::max(b.noiseScale / std::max(b.size, 0.01f), 0.02f);
    switch (b.mask) {
        case BrushMask::Hard: return r < 1.0f ? 1.0f - smoothstep(0.9f, 1.0f, r) : 0.0f;
        case BrushMask::Square: {
            const float d = std::max(std::abs(u), std::abs(v));
            return d < 1.0f ? softEdge(d, b.hardness) : 0.0f;
        }
        case BrushMask::Noise: {
            if (r >= 1.0f) return 0.0f;
            const float nz = terrainNoise(u * noiseScale + 11.0f, v * noiseScale - 3.0f, b.seed);
            return softEdge(r, b.hardness) * smoothstep(0.38f, 0.62f, nz);
        }
        case BrushMask::Rocky: {
            if (r >= 1.0f) return 0.0f;
            const float nz = terrainNoise(u * noiseScale * 1.5f, v * noiseScale * 1.5f, b.seed + 5u);
            return softEdge(r, b.hardness) * (1.0f - std::abs(nz * 2.0f - 1.0f));
        }
        case BrushMask::Ring: return r < 1.0f ? std::exp(-((r - 0.72f) / 0.14f) * ((r - 0.72f) / 0.14f)) * softEdge(r, 0.85f) : 0.0f;
        case BrushMask::Streaks: {
            if (r >= 1.0f) return 0.0f;
            const float wobble = terrainNoise(u * 2.0f, v * 2.0f, b.seed + 9u) * 3.0f;
            return softEdge(r, b.hardness) * (0.5f + 0.5f * std::sin(u * 14.0f + wobble));
        }
        case BrushMask::Dots: {
            if (r >= 1.0f) return 0.0f;
            const float nz = terrainNoise(u * noiseScale * 2.0f + 40.0f, v * noiseScale * 2.0f, b.seed + 21u);
            return softEdge(r, b.hardness) * smoothstep(0.6f, 0.7f, nz);
        }
        case BrushMask::Texture: {
            if (!b.customMask || b.customSize < 2 || b.customMask->size() < size_t{b.customSize} * b.customSize) return softEdge(r, b.hardness);
            if (std::abs(u) >= 1.0f || std::abs(v) >= 1.0f) return 0.0f;
            const float fx = (u * 0.5f + 0.5f) * static_cast<float>(b.customSize - 1), fz = (v * 0.5f + 0.5f) * static_cast<float>(b.customSize - 1);
            const int x0 = static_cast<int>(fx), z0 = static_cast<int>(fz);
            const int x1 = std::min(x0 + 1, static_cast<int>(b.customSize) - 1), z1 = std::min(z0 + 1, static_cast<int>(b.customSize) - 1);
            const float tx = fx - static_cast<float>(x0), tz = fz - static_cast<float>(z0);
            auto at = [&](int x, int z) { return static_cast<float>((*b.customMask)[static_cast<size_t>(z) * b.customSize + static_cast<size_t>(x)]) / 255.0f; };
            const float top = at(x0, z0) + (at(x1, z0) - at(x0, z0)) * tx, bottom = at(x0, z1) + (at(x1, z1) - at(x0, z1)) * tx;
            return top + (bottom - top) * tz;
        }
        case BrushMask::Soft:
        default: return r < 1.0f ? softEdge(r, b.hardness) : 0.0f;
    }
}

BrushResult brushArea(const TerrainData& data, const Brush& b, float x, float z) {
    BrushResult r;
    if (!data.valid()) return r;
    // rotated square brushes reach the corners: sqrt(2) of the radius
    const float reach = b.size * 0.5f * (b.mask == BrushMask::Square || b.mask == BrushMask::Texture ? 1.4143f : 1.0f);
    const float cell = data.cellSize();
    const int n = static_cast<int>(data.resolution());
    r.heights = TerrainRect{static_cast<int>(std::floor((x - reach) / cell)) - 1, static_cast<int>(std::floor((z - reach) / cell)) - 1,
                            static_cast<int>(std::ceil((x + reach) / cell)) + 2, static_cast<int>(std::ceil((z + reach) / cell)) + 2}
                    .clamped(n, n);
    if (b.tool == BrushTool::Paint || b.tool == BrushTool::RestoreAuto) {
        const float texel = data.size() / static_cast<float>(data.paintResolution());
        const int pn = static_cast<int>(data.paintResolution());
        r.paint = TerrainRect{static_cast<int>(std::floor((x - reach) / texel)) - 1, static_cast<int>(std::floor((z - reach) / texel)) - 1,
                              static_cast<int>(std::ceil((x + reach) / texel)) + 1, static_cast<int>(std::ceil((z + reach) / texel)) + 1}
                      .clamped(pn, pn);
        r.heights = {};
    }
    return r;
}

BrushResult applyBrush(TerrainData& data, const Brush& b, float x, float z, float dt) {
    BrushResult area = brushArea(data, b, x, z);
    if (!data.valid() || data.runtimeOnly() || (area.heights.empty() && area.paint.empty())) return {};
    const BrushFrame f(b, x, z);
    const uint32_t n = data.resolution();
    const float cell = data.cellSize();
    const float strength = saturate(b.strength);
    dt = std::clamp(dt, 0.0f, 0.1f);
    std::vector<float>& h = data.baseHeights();
    const TerrainRect& r = area.heights;
    auto each = [&](auto&& fn) {
        for (int sz = r.z0; sz < r.z1; ++sz)
            for (int sx = r.x0; sx < r.x1; ++sx) {
                float u, v;
                f.uv(static_cast<float>(sx) * cell, static_cast<float>(sz) * cell, u, v);
                const float m = brushMask(b, u, v);
                if (m > 0.0f) fn(h[static_cast<size_t>(sz) * n + static_cast<size_t>(sx)], m, sx, sz);
            }
    };
    const float rate = std::max(b.size, 4.0f) * 0.35f;  // meters per second at full strength
    switch (b.tool) {
        case BrushTool::Raise:
        case BrushTool::Lower: {
            const float sign = (b.tool == BrushTool::Raise) != b.invert ? 1.0f : -1.0f;
            each([&](float& hv, float m, int, int) { hv += sign * m * strength * strength * rate * dt; });
            break;
        }
        case BrushTool::Smooth: {
            const int radius = std::clamp(static_cast<int>(std::lround(b.size * 0.04f / cell)), 1, 8);
            const TerrainRect src = r.expanded(radius).clamped(static_cast<int>(n), static_cast<int>(n));
            const int w = src.width(), hh = src.height();
            std::vector<float> a(static_cast<size_t>(w) * hh), t(a.size());
            for (int sz = 0; sz < hh; ++sz)
                for (int sx = 0; sx < w; ++sx) a[static_cast<size_t>(sz) * w + sx] = h[static_cast<size_t>(src.z0 + sz) * n + static_cast<size_t>(src.x0 + sx)];
            for (int sz = 0; sz < hh; ++sz)
                for (int sx = 0; sx < w; ++sx) {
                    float sum = 0;
                    for (int k = -radius; k <= radius; ++k) sum += a[static_cast<size_t>(sz) * w + std::clamp(sx + k, 0, w - 1)];
                    t[static_cast<size_t>(sz) * w + sx] = sum / static_cast<float>(radius * 2 + 1);
                }
            for (int sz = 0; sz < hh; ++sz)
                for (int sx = 0; sx < w; ++sx) {
                    float sum = 0;
                    for (int k = -radius; k <= radius; ++k) sum += t[static_cast<size_t>(std::clamp(sz + k, 0, hh - 1)) * w + sx];
                    a[static_cast<size_t>(sz) * w + sx] = sum / static_cast<float>(radius * 2 + 1);
                }
            const float k = saturate(strength * dt * 10.0f);
            each([&](float& hv, float m, int sx, int sz) {
                const float blurred = a[static_cast<size_t>(sz - src.z0) * w + (sx - src.x0)];
                if (b.invert) hv += (hv - blurred) * m * k * 0.5f;  // sharpen
                else hv += (blurred - hv) * m * k;
            });
            break;
        }
        case BrushTool::Flatten:
        case BrushTool::SetHeight: {
            const float k = b.tool == BrushTool::SetHeight ? strength : saturate(strength * dt * 8.0f);
            each([&](float& hv, float m, int, int) {
                if ((b.flatten == FlattenMode::RaiseOnly && hv >= b.targetHeight) || (b.flatten == FlattenMode::LowerOnly && hv <= b.targetHeight)) return;
                hv += (b.targetHeight - hv) * m * k;
            });
            break;
        }
        case BrushTool::Noise: {
            const float inv = 1.0f / std::max(b.noiseScale, 0.5f);
            const float sign = b.invert ? -1.0f : 1.0f;
            each([&](float& hv, float m, int sx, int sz) {
                const float nz = terrainNoise(static_cast<float>(sx) * cell * inv, static_cast<float>(sz) * cell * inv, b.seed * 3u + 17u);
                hv += sign * (nz - 0.5f) * 2.0f * m * strength * rate * dt * 0.6f;
            });
            break;
        }
        case BrushTool::Terrace: {
            const float s = std::max(b.terraceStep, 0.1f);
            const float k = saturate(strength * dt * 6.0f);
            each([&](float& hv, float m, int, int) {
                const float q = hv / s, fl = std::floor(q);
                hv += ((fl + smoothstep(0.7f, 1.0f, q - fl)) * s - hv) * m * k;
            });
            break;
        }
        case BrushTool::Erosion: hydraulic(data, b, f, r, dt); break;
        case BrushTool::Thermal: thermal(data, b, f, r, dt); break;
        case BrushTool::Holes:
            each([&](float&, float m, int sx, int sz) {
                if (m > 0.5f) data.holes()[static_cast<size_t>(sz) * n + static_cast<size_t>(sx)] = b.invert ? 0 : 1;
            });
            break;
        case BrushTool::Paint:
        case BrushTool::RestoreAuto: {
            const TerrainRect& p = area.paint;
            const uint32_t pr = data.paintResolution();
            const float texel = data.size() / static_cast<float>(pr);
            const float k = saturate(strength * dt * 6.0f);
            auto& planes = data.basePaint();
            for (auto& plane : planes)
                if (plane.empty()) plane.assign(size_t{pr} * pr * 4, 0);
            const uint32_t layer = std::min(b.layer, TerrainData::kMaxLayers - 1);
            for (int sz = p.z0; sz < p.z1; ++sz)
                for (int sx = p.x0; sx < p.x1; ++sx) {
                    const float lx = (static_cast<float>(sx) + 0.5f) * texel, lz = (static_cast<float>(sz) + 0.5f) * texel;
                    float u, v;
                    f.uv(lx, lz, u, v);
                    float a = brushMask(b, u, v) * k;
                    if (a <= 0.0f) continue;
                    if (b.tool == BrushTool::Paint && (b.filterSlope || b.filterHeight)) {
                        if (b.filterHeight) {
                            const float hv = data.height(lx, lz);
                            a *= smoothstep(b.heightMin - 1.0f, b.heightMin + 1.0f, hv) * (1.0f - smoothstep(b.heightMax - 1.0f, b.heightMax + 1.0f, hv));
                        }
                        if (b.filterSlope) {
                            const float slope = std::acos(std::clamp(data.normal(lx, lz).y, -1.0f, 1.0f)) * 180.0f / kPi;
                            a *= smoothstep(b.slopeMin - 2.0f, b.slopeMin + 2.0f, slope) * (1.0f - smoothstep(b.slopeMax - 2.0f, b.slopeMax + 2.0f, slope));
                        }
                        if (a <= 0.0f) continue;
                    }
                    const size_t i = (static_cast<size_t>(sz) * pr + static_cast<size_t>(sx)) * 4;
                    if (b.tool == BrushTool::RestoreAuto || b.invert) {
                        for (uint32_t l = 0; l < TerrainData::kMaxLayers; ++l) {
                            if (b.tool == BrushTool::Paint && l != layer) continue;
                            uint8_t& wv = planes[l / 4][i + l % 4];
                            wv = static_cast<uint8_t>(std::lround(static_cast<float>(wv) * (1.0f - a)));
                        }
                        continue;
                    }
                    // towards `paintTarget` of this layer: the others make room
                    const float target = saturate(b.paintTarget) * 255.0f;
                    uint8_t& own = planes[layer / 4][i + layer % 4];
                    const float cur = static_cast<float>(own);
                    if (cur >= target) {
                        own = static_cast<uint8_t>(std::lround(cur + (target - cur) * a));
                        continue;
                    }
                    const float next = cur + (target - cur) * a;
                    float others = 0.0f;
                    for (uint32_t l = 0; l < TerrainData::kMaxLayers; ++l)
                        if (l != layer) others += planes[l / 4][i + l % 4];
                    const float room = std::max(255.0f - next, 0.0f);
                    const float scale = others > room && others > 0.0f ? room / others : 1.0f;
                    for (uint32_t l = 0; l < TerrainData::kMaxLayers; ++l) {
                        if (l == layer) continue;
                        uint8_t& wv = planes[l / 4][i + l % 4];
                        wv = static_cast<uint8_t>(std::lround(static_cast<float>(wv) * scale));
                    }
                    own = static_cast<uint8_t>(std::lround(next));
                }
            break;
        }
        default: return {};
    }
    data.setDirty(true);
    return area;
}

BrushResult applyRamp(TerrainData& data, Vec3 a, Vec3 b, float width, float hardness, float strength) {
    BrushResult res;
    if (!data.valid() || data.runtimeOnly()) return res;
    const float half = std::max(width, 0.1f) * 0.5f;
    const float cell = data.cellSize();
    const int n = static_cast<int>(data.resolution());
    res.heights = TerrainRect{static_cast<int>(std::floor((std::min(a.x, b.x) - half) / cell)) - 1,
                              static_cast<int>(std::floor((std::min(a.z, b.z) - half) / cell)) - 1,
                              static_cast<int>(std::ceil((std::max(a.x, b.x) + half) / cell)) + 2,
                              static_cast<int>(std::ceil((std::max(a.z, b.z) + half) / cell)) + 2}
                      .clamped(n, n);
    const float ex = b.x - a.x, ez = b.z - a.z, len2 = std::max(ex * ex + ez * ez, 1e-6f);
    std::vector<float>& h = data.baseHeights();
    for (int z = res.heights.z0; z < res.heights.z1; ++z)
        for (int x = res.heights.x0; x < res.heights.x1; ++x) {
            const float px = static_cast<float>(x) * cell - a.x, pz = static_cast<float>(z) * cell - a.z;
            const float t = (px * ex + pz * ez) / len2;
            if (t < -0.02f || t > 1.02f) continue;
            const float dx = px - ex * saturate(t), dz = pz - ez * saturate(t);
            const float d = std::sqrt(dx * dx + dz * dz) / half;
            const float m = (1.0f - smoothstep(std::clamp(hardness, 0.0f, 0.98f), 1.0f, d)) * saturate(strength);
            if (m <= 0.0f) continue;
            float& hv = h[static_cast<size_t>(z) * static_cast<size_t>(n) + static_cast<size_t>(x)];
            hv += (a.y + (b.y - a.y) * saturate(t) - hv) * m;
        }
    data.setDirty(true);
    return res;
}

}  // namespace me
