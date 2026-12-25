#include "me/render/ProbeGrid.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace me::render {

uint16_t toHalf(float value) {
    const uint32_t bits = std::bit_cast<uint32_t>(value);
    const uint16_t sign = static_cast<uint16_t>((bits >> 16) & 0x8000u);
    const float size = std::abs(value);
    if (!(size < 65520.0f)) return static_cast<uint16_t>(sign | (std::isnan(value) ? 0u : 0x7BFFu));  // (the largest number, never infinity)
    if (size < 6.1035156e-5f) return static_cast<uint16_t>(sign | static_cast<uint16_t>(size * 16777216.0f + 0.5f));
    const uint32_t rounded = (bits & 0x7FFFFFFFu) + 0x1000u;
    return static_cast<uint16_t>(sign | ((rounded - 0x38000000u) >> 13));
}
float fromHalf(uint16_t h) {
    const uint32_t sign = (h & 0x8000u) << 16, exponent = (h >> 10) & 31u, mantissa = h & 1023u;
    if (exponent == 0) return (sign ? -1.0f : 1.0f) * static_cast<float>(mantissa) * 5.9604645e-8f;
    if (exponent == 31) return std::bit_cast<float>(sign | 0x7F800000u | (mantissa << 13));
    return std::bit_cast<float>(sign | ((exponent + 112) << 23) | (mantissa << 13));
}

bool ProbeGrid::valid() const {
    if (!(spacing > 0.0f) || !(scale > 0.0f) || !std::isfinite(spacing) || !std::isfinite(scale)) return false;
    if (uint64_t{bricksX} * bricksY * bricksZ > (1u << 24)) return false;  // (what the table's floats can count)
    if (light.size() != bricks.size() * size_t{kLightValues} || visibility.size() % kMapTexels != 0 || corners.size() % kBrickProbes != 0) return false;
    const size_t maps = visibility.size() / kMapTexels, lists = corners.size() / kBrickProbes;
    return std::all_of(corners.begin(), corners.end(), [&](const Corner& c) { return (c.map < maps || c.map >= kOpen) && lengthSq(c.moved) <= 3.0f; }) &&
           std::all_of(bricks.begin(), bricks.end(), [&](const Brick& b) {
               return b.x < bricksX && b.y < bricksY && b.z < bricksZ && b.level < 10 && (b.guarded >> kBrickCells) == 0 &&
                      (b.probes < lists || (b.guarded == 0 && b.probes == kNone));
           });
}

// ================================================================================== reading a grid on the CPU
// The same steps as meProbeVolume() of shaders/lib/me_probes.slang.

namespace {

/// The octahedral map's texel coordinates (0..1) of a direction; meProbeOcta().
void octa(Vec3 d, float& u, float& v) {
    const float over = 1.0f / (std::abs(d.x) + std::abs(d.y) + std::abs(d.z));
    float x = d.x * over, y = d.y * over;
    if (d.z < 0.0f) {
        const float a = (1.0f - std::abs(y)) * (x >= 0.0f ? 1.0f : -1.0f), b = (1.0f - std::abs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
        x = a;
        y = b;
    }
    u = x * 0.5f + 0.5f;
    v = y * 0.5f + 0.5f;
}

float channel(float l0, Vec3 l1, Vec3 n) {
    if (l0 <= 1e-9f) return 0.0f;
    const float size = std::sqrt(lengthSq(l1));
    if (size <= 1e-9f) return l0;
    const float share = std::min(size * 0.5f / l0, 0.9999f), q = std::clamp(0.5f + 0.5f * dot(l1, n) / size, 0.0f, 1.0f);
    const float power = 1.0f + 2.0f * share, even = (1.0f - share) / (1.0f + share);
    return l0 * (even + (1.0f - even) * (power + 1.0f) * std::pow(q, power));
}

// Adds what one volume knows about a place in it (m from its first probe, in its axes); what it adds is in its axes too.
void addVolume(const ProbeGrid& grid, Vec3 local, Vec3 normal, float blendDistance, float strength, ProbeSample& sum) {
    const float cells[3] = {static_cast<float>(grid.bricksX * 3), static_cast<float>(grid.bricksY * 3), static_cast<float>(grid.bricksZ * 3)};
    float g[3] = {local.x / grid.spacing, local.y / grid.spacing, local.z / grid.spacing};
    const float n[3] = {normal.x, normal.y, normal.z}, offset = lengthSq(normal) * ProbeGrid::kOffSurface;
    float edge = 1e30f;
    for (int a = 0; a < 3; ++a) edge = std::min({edge, g[a], cells[a] - g[a]});
    if (!(edge >= 0.0f)) return;
    uint32_t at[3];
    for (int a = 0; a < 3; ++a) {
        g[a] = std::clamp(g[a] + n[a] * ProbeGrid::kOffSurface, 0.0f, cells[a] - 1e-3f);
        at[a] = static_cast<uint32_t>(g[a]) / 3;
    }
    const auto brick = std::find_if(grid.bricks.begin(), grid.bricks.end(), [&](const ProbeGrid::Brick& b) {
        const uint32_t covers = 1u << b.level;
        return at[0] - b.x < covers && at[1] - b.y < covers && at[2] - b.z < covers;
    });
    if (brick == grid.bricks.end()) return;
    const uint32_t origin[3] = {brick->x, brick->y, brick->z};
    float b[3], f[3];
    uint32_t c[3];
    for (int a = 0; a < 3; ++a) {
        b[a] = std::min((g[a] - static_cast<float>(origin[a] * 3)) / static_cast<float>(1u << brick->level), 2.9999f);
        c[a] = static_cast<uint32_t>(b[a]);
        f[a] = b[a] - static_cast<float>(c[a]);
    }
    const bool guarded = (brick->guarded >> (c[0] + 3 * c[1] + 9 * c[2])) & 1u;
    const uint16_t* light = grid.light.data() + static_cast<size_t>(brick - grid.bricks.begin()) * ProbeGrid::kLightValues;
    float values[12] = {}, total = 0.0f, known = 0.0f;
    for (uint32_t i = 0; i < 8; ++i) {
        const uint32_t q[3] = {c[0] + (i & 1), c[1] + ((i >> 1) & 1), c[2] + (i >> 2)};
        float w = 1.0f;
        for (int a = 0; a < 3; ++a) w *= q[a] > c[a] ? f[a] : 1.0f - f[a];
        const uint32_t probe = q[0] + 4 * q[1] + 16 * q[2];
        float weight = w;
        if (guarded) {
            if (w < 1e-7f) continue;
            const ProbeGrid::Corner& corner = grid.corners[size_t{brick->probes} * ProbeGrid::kBrickProbes + probe];
            const uint32_t of = corner.map;
            if (of == ProbeGrid::kUnknown) continue;
            if (of == ProbeGrid::kInWall) weight = w * 1e-26f;
            else if (of != ProbeGrid::kOpen) {
                Vec3 to{b[0] - static_cast<float>(q[0]), b[1] - static_cast<float>(q[1]), b[2] - static_cast<float>(q[2])};
                to = to - corner.moved;
                const float far = std::sqrt(lengthSq(to));
                to = far > 1e-4f ? to * (1.0f / far) : Vec3{0, 0, 1};
                float u, v;
                octa(to, u, v);
                const uint16_t* map = grid.visibility.data() + size_t{of} * ProbeGrid::kMapTexels;
                constexpr uint32_t last = ProbeGrid::kMapSide - 1;
                const float x = u * static_cast<float>(last), y = v * static_cast<float>(last);
                const uint32_t tx = std::min(static_cast<uint32_t>(x), last - 1), ty = std::min(static_cast<uint32_t>(y), last - 1);
                const float fx = x - static_cast<float>(tx), fy = y - static_cast<float>(ty);
                const auto texel = [&](uint32_t i0, uint32_t i1) { return fromHalf(map[size_t{i1} * ProbeGrid::kMapSide + i0]); };
                const float near = (texel(tx, ty) * (1 - fx) + texel(tx + 1, ty) * fx) * (1 - fy) + (texel(tx, ty + 1) * (1 - fx) + texel(tx + 1, ty + 1) * fx) * fy;
                const float behind = std::max((std::abs(to.x) + std::abs(to.y) + std::abs(to.z)) * far * near - 1.0f, 0.0f);
                const float under = std::max((to.x * n[0] + to.y * n[1] + to.z * n[2]) * far - offset, 0.0f);
                weight = w * std::exp(-std::min((behind + under) * ProbeGrid::kHides, 50.0f));
            }
        }
        known += w;
        total += weight;
        for (uint32_t part = 0; part < 3; ++part)
            for (uint32_t k = 0; k < 4; ++k) values[part * 4 + k] += fromHalf(light[(size_t{part} * 64 + probe) * 4 + k]) * weight;
    }
    if (total <= 0.0f) return;
    const float fade = blendDistance > 0.0f ? std::clamp(edge * grid.spacing / blendDistance, 0.0f, 1.0f) : 1.0f;
    const float take = (1.0f - sum.weight) * known * fade, k = take * strength * grid.scale / total;
    sum.light = sum.light + Vec3{values[0], values[1], values[2]} * k;
    sum.along[0] = sum.along[0] + Vec3{values[3], values[4], values[5]} * k;
    sum.along[1] = sum.along[1] + Vec3{values[6], values[7], values[8]} * k;
    sum.along[2] = sum.along[2] + Vec3{values[9], values[10], values[11]} * k;
    sum.weight += take;
}

}  // namespace

Vec3 ProbeSample::on(Vec3 n) const {
    return {channel(light.x, {along[0].x, along[1].x, along[2].x}, n), channel(light.y, {along[0].y, along[1].y, along[2].y}, n),
            channel(light.z, {along[0].z, along[1].z, along[2].z}, n)};
}

ProbeSample sampleProbes(const std::vector<ProbeVolume>& volumes, const WorldPosition& position, Vec3 normal) {
    std::vector<const ProbeVolume*> order;
    for (const ProbeVolume& v : volumes)
        if (v.grid && v.strength >= 0.0f) order.push_back(&v);
    std::stable_sort(order.begin(), order.end(), [](const ProbeVolume* a, const ProbeVolume* b) { return probeVolumeBefore(*a, *b); });
    ProbeSample sum;
    for (const ProbeVolume* v : order) {
        const Quat back = conjugate(v->rotation);
        ProbeSample one;
        one.weight = sum.weight;
        addVolume(*v->grid, rotate(back, position - v->corner), rotate(back, normal), v->blendDistance, v->strength, one);
        // the light's directions: from the volume's axes into the world's
        const Vec3 axes[3] = {rotate(v->rotation, {1, 0, 0}), rotate(v->rotation, {0, 1, 0}), rotate(v->rotation, {0, 0, 1})};
        sum.light = sum.light + one.light;
        for (int a = 0; a < 3; ++a) {
            sum.along[0] = sum.along[0] + one.along[a] * axes[a].x;
            sum.along[1] = sum.along[1] + one.along[a] * axes[a].y;
            sum.along[2] = sum.along[2] + one.along[a] * axes[a].z;
        }
        sum.weight = one.weight;
        if (sum.weight > 0.999f) break;
    }
    return sum;
}

bool probeVolumeBefore(const ProbeVolume& a, const ProbeVolume& b) {
    if (a.priority != b.priority) return a.priority > b.priority;
    if (a.grid->spacing != b.grid->spacing) return a.grid->spacing < b.grid->spacing;
    const Vec3 x = a.grid->size(), y = b.grid->size();
    return x.x * x.y * x.z < y.x * y.y * y.z;
}

}  // namespace me::render
