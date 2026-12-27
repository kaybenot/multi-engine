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

void ProbeTile::index(uint32_t tileBricks) {
    cover.assign(size_t{tileBricks} * tileBricks * tileBricks, 0);
    for (size_t i = 0; i < bricks.size(); ++i) {
        const Brick& b = bricks[i];
        const uint32_t covers = 1u << b.level;
        for (uint32_t z = b.z; z < std::min(b.z + covers, tileBricks); ++z)
            for (uint32_t y = b.y; y < std::min(b.y + covers, tileBricks); ++y)
                for (uint32_t x = b.x; x < std::min(b.x + covers, tileBricks); ++x) cover[x + tileBricks * (y + size_t{tileBricks} * z)] = static_cast<uint32_t>(i) + 1;
    }
}

bool ProbeTile::valid(uint32_t tileBricks, size_t suns) const {
    if (!(scale > 0.0f) || !std::isfinite(scale)) return false;
    if (light.size() != bricks.size() * size_t{kLightValues} || visibility.size() % kMapTexels != 0 || corners.size() % kBrickProbes != 0) return false;
    if (cover.size() != size_t{tileBricks} * tileBricks * tileBricks) return false;
    if (followsDay() ? lamps.size() != light.size() || response.size() != bricks.size() * (3 + suns) * kResponseBytes || responseScale.size() != bricks.size() * (3 + suns)
                     : !lamps.empty() || !responseScale.empty())
        return false;
    const size_t maps = visibility.size() / kMapTexels, lists = corners.size() / kBrickProbes;
    return std::all_of(corners.begin(), corners.end(), [&](const Corner& c) { return (c.map < maps || c.map >= kOpen) && lengthSq(c.moved) <= 3.0f; }) &&
           std::all_of(bricks.begin(), bricks.end(), [&](const Brick& b) {
               const uint32_t covers = b.level < 10 ? 1u << b.level : 0u;
               return covers != 0 && covers <= tileBricks && ((b.x | b.y | b.z) & (covers - 1)) == 0 && b.x < tileBricks && b.y < tileBricks && b.z < tileBricks &&
                      (b.guarded >> kBrickCells) == 0 && (b.probes < lists || (b.guarded == 0 && b.probes == kNone));
           });
}

uint64_t ProbeGrid::bytes() const {
    uint64_t sum = 0;
    for (const auto& t : tiles) sum += t ? t->bytes() : 0;
    return sum;
}
size_t ProbeGrid::brickCount() const {
    size_t sum = 0;
    for (const auto& t : tiles) sum += t ? t->bricks.size() : 0;
    return sum;
}

bool ProbeGrid::valid() const {
    if (!(spacing > 0.0f) || !std::isfinite(spacing) || !std::has_single_bit(tileBricks) || tileBricks > kMostTileBricks) return false;
    constexpr uint32_t kMost = 1u << 20;  // (what the table's floats can count)
    if (bricksX > kMost || bricksY > kMost || bricksZ > kMost || uint64_t{tilesX()} * tilesY() * tilesZ() > (1u << 22)) return false;
    return tiles.empty() || tiles.size() == tileCount();
}

// ================================================================================== the light of the day

std::vector<Vec3> spreadSuns(uint32_t count, Vec3 present) {
    std::vector<Vec3> out(count);
    for (uint32_t i = 0; i < count; ++i) {  // (a spiral with as much sky around every one of them)
        const float y = 1.0f - (static_cast<float>(i) + 0.5f) / static_cast<float>(count), r = std::sqrt(1.0f - y * y), turn = static_cast<float>(i) * 2.39996323f;
        out[i] = {std::cos(turn) * r, y, std::sin(turn) * r};
    }
    if (count > 0 && present.y > 0.0f) {
        present = normalize(present);
        *std::max_element(out.begin(), out.end(), [&](Vec3 a, Vec3 b) { return dot(a, present) < dot(b, present); }) = present;
    }
    return out;
}

void packShare(const float (&rgb)[3], uint8_t* bytes) {
    const float most = std::max({rgb[0], rgb[1], rgb[2], 0.0f});
    int exponent = 0;
    if (most > 0.0f) std::frexp(most, &exponent);           // most < 2^exponent
    exponent = std::clamp(exponent, -15, 1);                // (1: what rounds up to 1)
    const float scale = std::ldexp(511.0f, -exponent);
    uint32_t bits = static_cast<uint32_t>(exponent + 15) << 27;
    for (int c = 0; c < 3; ++c) bits |= std::min(static_cast<uint32_t>(std::max(rgb[c], 0.0f) * scale + 0.5f), 511u) << (9 * c);
    for (int b = 0; b < 4; ++b) bytes[b] = static_cast<uint8_t>(bits >> (8 * b));
}
void unpackShare(const uint8_t* bytes, float (&rgb)[3]) {
    const uint32_t bits = bytes[0] | uint32_t{bytes[1]} << 8 | uint32_t{bytes[2]} << 16 | uint32_t{bytes[3]} << 24;
    const float scale = std::ldexp(1.0f / 511.0f, static_cast<int>(bits >> 27) - 15);
    for (int c = 0; c < 3; ++c) rgb[c] = static_cast<float>((bits >> (9 * c)) & 511u) * scale;
}

void sunWeights(const std::vector<Vec3>& suns, Vec3 toSun, std::vector<float>& weights) {
    weights.assign(suns.size(), 0.0f);
    if (suns.empty()) return;
    // How far they are apart: halfway to its neighbour a sun has half the say, and where one of them stands it has all of it.
    float apart = 0.0f;
    for (size_t i = 0; i < suns.size(); ++i) {
        float nearest = -1.0f;
        for (size_t k = 0; k < suns.size(); ++k)
            if (k != i) nearest = std::max(nearest, dot(suns[i], suns[k]));
        apart += suns.size() > 1 ? 1.0f - nearest : 1.0f;
    }
    const float sharp = 2.5f / std::max(apart / static_cast<float>(suns.size()), 1e-4f);
    float most = -1.0f, sum = 0.0f;
    for (const Vec3 s : suns) most = std::max(most, dot(s, toSun));
    for (size_t i = 0; i < suns.size(); ++i) sum += weights[i] = std::exp((dot(suns[i], toSun) - most) * sharp) / (std::max(1.0f - dot(suns[i], toSun), 0.0f) * sharp + 1e-4f);
    const float up = std::clamp((toSun.y + 0.1f) * 10.0f, 0.0f, 1.0f);  // (below the horizon there is none: gone within 6 degrees)
    for (float& w : weights) w *= up / sum;
}

namespace {

template <class LightAt>
RelitTile relightWith(const ProbeGrid& grid, const ProbeTile& tile, LightAt&& lightAt) {
    RelitTile out;
    if (!tile.followsDay() || tile.lamps.size() != tile.bricks.size() * size_t{ProbeTile::kLightValues}) {
        out.light = tile.light;
        out.scale = tile.scale;
        return out;
    }
    const size_t sources = 3 + grid.suns.size();
    std::vector<float> values(tile.lamps.size());
    float brightest = 0.0f;
    for (size_t b = 0; b < tile.bricks.size(); ++b) {
        const ProbeTile::Brick& brick = tile.bricks[b];
        const float step = grid.spacing * static_cast<float>(1u << brick.level);
        for (uint32_t i = 0; i < ProbeTile::kBrickProbes; ++i) {
            const Vec3* colors = lightAt(Vec3{static_cast<float>(brick.x), static_cast<float>(brick.y), static_cast<float>(brick.z)} * (3.0f * grid.spacing) +
                                         Vec3{static_cast<float>(i & 3), static_cast<float>((i >> 2) & 3), static_cast<float>(i >> 4)} * step);
            float v[12] = {};
            for (size_t s = 0; s < sources; ++s) {
                const Vec3 c = colors[s] * tile.responseScale[b * sources + s];
                if (c.x + c.y + c.z <= 0.0f) continue;
                const uint8_t* r = tile.response.data() + (b * sources + s) * ProbeTile::kResponseBytes + size_t{i} * 7;
                float q[3];
                unpackShare(r, q);
                const float l0[3] = {q[0] * c.x, q[1] * c.y, q[2] * c.z};
                for (int k = 0; k < 3; ++k) v[k] += l0[k];
                for (int a = 0; a < 3; ++a) {
                    const float share = (static_cast<float>(r[4 + a]) - 128.0f) * (2.0f / 127.0f);
                    for (int k = 0; k < 3; ++k) v[3 + a * 3 + k] += l0[k] * share;
                }
            }
            for (uint32_t k = 0; k < 12; ++k) {
                const size_t at = b * ProbeTile::kLightValues + (size_t{k / 4} * 64 + i) * 4 + k % 4;
                values[at] = fromHalf(tile.lamps[at]) * tile.scale + v[k];
                brightest = std::max(brightest, std::abs(values[at]));
            }
        }
    }
    out.scale = brightest > 30000.0f ? brightest / 30000.0f : 1.0f;
    out.light.resize(values.size());
    const float over = 1.0f / out.scale;
    for (size_t i = 0; i < values.size(); ++i) out.light[i] = toHalf(values[i] * over);
    return out;
}

void colorsOf(const ProbeGrid& grid, const DistantLight& light, std::vector<float>& weights, std::vector<Vec3>& colors) {
    sunWeights(grid.suns, light.toSun, weights);
    colors.assign({light.up, light.horizon, light.down});
    for (const float w : weights) colors.push_back(light.sun * w);
}

}  // namespace

RelitTile relight(const ProbeGrid& grid, const ProbeTile& tile, const DistantLight& light) {
    std::vector<float> weights;
    std::vector<Vec3> colors;
    colorsOf(grid, light, weights, colors);
    return relightWith(grid, tile, [&](Vec3) { return colors.data(); });
}
RelitTile relight(const ProbeGrid& grid, const ProbeTile& tile, const std::function<DistantLight(Vec3 at)>& at) {
    std::vector<float> weights;
    std::vector<Vec3> colors;
    return relightWith(grid, tile, [&](Vec3 p) {
        colorsOf(grid, at(p), weights, colors);
        return colors.data();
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
void addVolume(const ProbeGrid& grid, Vec3 local, Vec3 normal, Vec3 toViewer, float blendDistance, float strength, ProbeSample& sum) {
    const float cells[3] = {static_cast<float>(grid.bricksX * 3), static_cast<float>(grid.bricksY * 3), static_cast<float>(grid.bricksZ * 3)};
    float g[3] = {local.x / grid.spacing, local.y / grid.spacing, local.z / grid.spacing};
    // (as far as the viewer sees it, the air before it is free: that tells the sides of thin and folded things apart)
    const float free = std::sqrt(lengthSq(toViewer));
    const Vec3 view = free > 1e-6f ? toViewer * (std::min(free / grid.spacing, ProbeGrid::kToViewer) / free) : Vec3{};
    const float n[3] = {normal.x, normal.y, normal.z}, offset = lengthSq(normal) * ProbeGrid::kOffSurface + dot(view, normal);
    float edge = 1e30f;
    for (int a = 0; a < 3; ++a) edge = std::min({edge, g[a], cells[a] - g[a]});
    if (!(edge >= 0.0f)) return;
    uint32_t at[3], in[3];  // its smallest brick: in the grid, in its tile
    for (int a = 0; a < 3; ++a) {
        g[a] = std::clamp(g[a] + n[a] * ProbeGrid::kOffSurface + (a == 0 ? view.x : a == 1 ? view.y : view.z), 0.0f, cells[a] - 1e-3f);
        at[a] = static_cast<uint32_t>(g[a]) / 3;
        in[a] = at[a] % grid.tileBricks;
    }
    const uint32_t side = grid.tileBricks;
    const std::shared_ptr<const ProbeTile> held = grid.tile(at[0] / side + grid.tilesX() * (at[1] / side + grid.tilesY() * (at[2] / side)));
    if (!held || held->cover.size() != size_t{side} * side * side) return;
    const ProbeTile& tile = *held;
    const uint32_t found = tile.cover[in[0] + side * (in[1] + size_t{side} * in[2])];
    if (found == 0) return;
    const ProbeTile::Brick* brick = &tile.bricks[found - 1];
    const uint32_t origin[3] = {at[0] - in[0] + brick->x, at[1] - in[1] + brick->y, at[2] - in[2] + brick->z};
    float b[3], f[3];
    uint32_t c[3];
    for (int a = 0; a < 3; ++a) {
        b[a] = std::min((g[a] - static_cast<float>(origin[a] * 3)) / static_cast<float>(1u << brick->level), 2.9999f);
        c[a] = static_cast<uint32_t>(b[a]);
        f[a] = b[a] - static_cast<float>(c[a]);
    }
    const bool guarded = (brick->guarded >> (c[0] + 3 * c[1] + 9 * c[2])) & 1u;
    const uint16_t* light = tile.light.data() + size_t{found - 1} * ProbeGrid::kLightValues;
    float values[12] = {}, total = 0.0f, known = 0.0f;
    for (uint32_t i = 0; i < 8; ++i) {
        const uint32_t q[3] = {c[0] + (i & 1), c[1] + ((i >> 1) & 1), c[2] + (i >> 2)};
        float w = 1.0f;
        for (int a = 0; a < 3; ++a) w *= q[a] > c[a] ? f[a] : 1.0f - f[a];
        const uint32_t probe = q[0] + 4 * q[1] + 16 * q[2];
        float weight = w;
        if (guarded) {
            if (w < 1e-7f) continue;
            const ProbeGrid::Corner& corner = tile.corners[size_t{brick->probes} * ProbeGrid::kBrickProbes + probe];
            const uint32_t of = corner.map;
            if (of == ProbeTile::kUnknown) continue;
            if (of == ProbeTile::kInWall) weight = w * 1e-26f;
            else if (of != ProbeTile::kOpen) {
                Vec3 to{b[0] - static_cast<float>(q[0]), b[1] - static_cast<float>(q[1]), b[2] - static_cast<float>(q[2])};
                to = to - corner.moved;
                const float far = std::sqrt(lengthSq(to));
                to = far > 1e-4f ? to * (1.0f / far) : Vec3{0, 0, 1};
                float u, v;
                octa(to, u, v);
                const uint16_t* map = tile.visibility.data() + size_t{of} * ProbeGrid::kMapTexels;
                constexpr uint32_t last = ProbeGrid::kMapSide - 1;
                const float x = u * static_cast<float>(last), y = v * static_cast<float>(last);
                const uint32_t tx = std::min(static_cast<uint32_t>(x), last - 1), ty = std::min(static_cast<uint32_t>(y), last - 1);
                const float fx = x - static_cast<float>(tx), fy = y - static_cast<float>(ty);
                const auto texel = [&](uint32_t i0, uint32_t i1) { return fromHalf(map[size_t{i1} * ProbeGrid::kMapSide + i0]); };
                const float near = (texel(tx, ty) * (1 - fx) + texel(tx + 1, ty) * fx) * (1 - fy) + (texel(tx, ty + 1) * (1 - fx) + texel(tx + 1, ty + 1) * fx) * fy;
                const float behind = std::max((std::abs(to.x) + std::abs(to.y) + std::abs(to.z)) * far * near - 1.0f, 0.0f);
                const float under = std::max((to.x * n[0] + to.y * n[1] + to.z * n[2]) * far - offset, 0.0f);
                weight = w * std::exp(-std::min((behind + under) * ProbeTile::kHides, 50.0f));
            }
        }
        known += w;
        total += weight;
        for (uint32_t part = 0; part < 3; ++part)
            for (uint32_t k = 0; k < 4; ++k) values[part * 4 + k] += fromHalf(light[(size_t{part} * 64 + probe) * 4 + k]) * weight;
    }
    if (total <= 0.0f) return;
    const float fade = blendDistance > 0.0f ? std::clamp(edge * grid.spacing / blendDistance, 0.0f, 1.0f) : 1.0f;
    const float take = (1.0f - sum.weight) * known * fade, k = take * strength * tile.scale / total;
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

ProbeSample sampleProbes(const std::vector<ProbeVolume>& volumes, const WorldPosition& position, Vec3 normal, Vec3 toViewer) {
    std::vector<const ProbeVolume*> order;
    for (const ProbeVolume& v : volumes)
        if (v.grid && v.strength >= 0.0f) order.push_back(&v);
    std::stable_sort(order.begin(), order.end(), [](const ProbeVolume* a, const ProbeVolume* b) { return probeVolumeBefore(*a, *b); });
    ProbeSample sum;
    for (const ProbeVolume* v : order) {
        const Quat back = conjugate(v->rotation);
        ProbeSample one;
        one.weight = sum.weight;
        addVolume(*v->grid, rotate(back, position - v->corner), rotate(back, normal), rotate(back, toViewer), v->blendDistance, v->strength, one);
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
