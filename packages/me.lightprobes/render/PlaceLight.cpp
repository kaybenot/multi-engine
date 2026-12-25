#include "PlaceLight.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace me::lightprobes {
namespace {

using namespace render;

float smooth(float v, float from, float to) {
    const float t = std::clamp((v - from) / (to - from), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
float luminance(Vec3 c) { return c.x * 0.2126f + c.y * 0.7152f + c.z * 0.0722f; }

// What a surface facing `n` gets, in proportion: exact for a bright ground under a dimmer sky, where ProbeSample::on(), made for
// single bright directions, says too much from above.
Vec3 facing(const ProbeSample& s, Vec3 n) {
    const Vec3 v = s.light + s.along[0] * n.x + s.along[1] * n.y + s.along[2] * n.z;
    return {std::max(v.x, 0.0f), std::max(v.y, 0.0f), std::max(v.z, 0.0f)};
}

// The part of a volume near a place, in another light.
bool relitNear(const ProbeVolume& v, const DistantLight& day, const WorldPosition& center, float radius, ProbeVolume& out) {
    const ProbeGrid& g = *v.grid;
    auto grid = std::make_shared<ProbeGrid>(g);
    grid->source = nullptr;
    grid->tiles.assign(g.tileCount(), nullptr);
    const float side = g.spacing * 3.0f * static_cast<float>(g.tileBricks);
    const Vec3 at = rotate(conjugate(v.rotation), center - v.corner);
    DistantLight local = day;
    local.toSun = rotate(conjugate(v.rotation), day.toSun);
    bool any = false;
    for (uint32_t i = 0; i < g.tileCount(); ++i) {
        const Vec3 low = Vec3{static_cast<float>(i % g.tilesX()), static_cast<float>(i / g.tilesX() % g.tilesY()), static_cast<float>(i / (g.tilesX() * g.tilesY()))} * side;
        const auto apart = [&](float p, float from) { return std::max({from - p, p - from - side, 0.0f}); };
        const float x = apart(at.x, low.x), y = apart(at.y, low.y), z = apart(at.z, low.z);
        if (x * x + y * y + z * z > radius * radius) continue;
        const std::shared_ptr<const ProbeTile> tile = g.tile(i);
        if (!tile) continue;
        any = true;
        if (!tile->followsDay()) {
            grid->tiles[i] = tile;
            continue;
        }
        RelitTile lit = relight(g, *tile, local);
        auto copy = std::make_shared<ProbeTile>(*tile);
        copy->light = std::move(lit.light);
        copy->scale = lit.scale;
        copy->lamps.clear();
        copy->response.clear();
        copy->responseScale.clear();
        copy->index(g.tileBricks);
        grid->tiles[i] = std::move(copy);
    }
    out = v;
    out.range = out.blendDistance = 0.0f;
    out.strength = 1.0f;
    out.grid = std::move(grid);
    return any;
}

}  // namespace

PlaceLight::PlaceLight(const std::vector<ProbeVolume>& around, const DistantLight& day, const WorldPosition& center, float radius, const Quat& axes) : day_(day), turned_(axes) {
    day_.toSun = normalize(day.toSun);
    DistantLight white, black;
    white.up = white.horizon = {1, 1, 1};
    white.toSun = day.toSun;
    black.toSun = day.toSun;
    for (const ProbeVolume& v : around) {
        if (!v.grid || !v.grid->valid()) continue;
        ProbeVolume lit, under, none;
        if (!relitNear(v, day, center, radius, lit)) continue;
        relitNear(v, white, center, radius, under);
        relitNear(v, black, center, radius, none);
        lit_.push_back(std::move(lit));
        white_.push_back(std::move(under));
        lamps_.push_back(std::move(none));
        any_ = true;
    }
    const Vec3 ways[6] = {{0, 1, 0}, {0, -1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}};
    for (int i = 0; i < 6; ++i) {
        axes_[i] = rotate(axes, ways[i]);
        bare_[i] = open(axes_[i]);
    }
    usual_ = day_;
    usual_.toSun = rotate(conjugate(axes), day_.toSun);
    for (float up = 0.0f; up <= radius; up += std::max(radius * 0.125f, 0.25f))
        if (DistantLight known; ask(center + Vec3{0, up, 0}, {}, known)) {
            usual_ = known;
            break;
        }
}

Vec3 PlaceLight::open(Vec3 normal) const {
    // (the sky's gradient over the half sphere: 128 directions spread evenly)
    constexpr int kDirections = 128;
    Vec3 sum;
    float weight = 0.0f;
    for (int i = 0; i < kDirections; ++i) {
        const float y = 1.0f - 2.0f * (static_cast<float>(i) + 0.5f) / kDirections, r = std::sqrt(1.0f - y * y), a = 2.39996323f * static_cast<float>(i);
        const Vec3 d{r * std::cos(a), y, r * std::sin(a)};
        const float cosine = dot(d, normal);
        if (cosine <= 0.0f) continue;
        const Vec3 sky = y >= 0.0f ? day_.horizon * (1.0f - y) + day_.up * y : day_.horizon * (1.0f + y) + day_.down * -y;
        sum = sum + sky * cosine;
        weight += cosine;
    }
    return sum * (1.0f / weight);
}

DistantLight PlaceLight::at(const WorldPosition& place, Vec3 way) const {
    DistantLight out;
    return ask(place, way, out) ? out : usual_;
}

bool PlaceLight::ask(const WorldPosition& place, Vec3 way, DistantLight& out) const {
    const ProbeSample lit = sampleProbes(lit_, place, {});
    if (!(lit.weight > 0.05f)) return false;
    out = day_;
    out.toSun = rotate(conjugate(turned_), day_.toSun);
    // What comes from a direction there, by what a surface facing it gets: less than under the bare sky, a share of the sky's;
    // more, the rest on top (a lamp in front of the window, a wall in the sun).
    const auto from = [&](Vec3 normal, Vec3 bare, Vec3 sky) {
        const Vec3 known = facing(lit, normal) + bare * (1.0f - lit.weight);
        const auto one = [](float s, float b, float k) { return k <= b ? (b > 0.0f ? s * std::max(k, 0.0f) / b : 0.0f) : s + (k - b); };
        return Vec3{one(sky.x, bare.x, known.x), one(sky.y, bare.y, known.y), one(sky.z, bare.z, known.z)};
    };
    out.up = from(axes_[0], bare_[0], day_.up);
    out.down = from(axes_[1], bare_[1], day_.down);
    out.horizon = (from(axes_[2], bare_[2], day_.horizon) + from(axes_[3], bare_[3], day_.horizon) + from(axes_[4], bare_[4], day_.horizon) + from(axes_[5], bare_[5], day_.horizon)) * 0.25f;
    if (const float one = std::sqrt(lengthSq(way)); one > 1e-3f) {
        // (between the four sides, the bare sky is as at them)
        const Vec3 n = way * (1.0f / one);
        const float side = n.x * n.x + n.z * n.z, share = std::min(one, 1.0f);
        const Vec3 bare = bare_[2] * side + (n.y > 0.0f ? bare_[0] : bare_[1]) * (1.0f - side);
        out.horizon = out.horizon * (1.0f - share) + from(rotate(turned_, n), bare, day_.horizon) * share;
    }
    // The sun, by how much of the sky around it can be seen from there.
    const Vec3 toSun = day_.toSun;
    const float seen = luminance(facing(sampleProbes(white_, place, {}), toSun)) - luminance(facing(sampleProbes(lamps_, place, {}), toSun));
    const float all = std::max(0.5f + 0.5f * toSun.y, 0.05f);  // of a white sky over a black ground
    out.sun = day_.sun * (1.0f - lit.weight * (1.0f - smooth(seen / (all * lit.weight), 0.3f, 0.8f)));
    return true;
}

std::shared_ptr<const ProbeGrid> lightPrefab(const ProbeVolume& prefab, const PlaceLight& place) {
    const ProbeGrid& g = *prefab.grid;
    auto out = std::make_shared<ProbeGrid>(g);
    out->source = nullptr;
    out->suns.clear();
    out->tiles.assign(g.tileCount(), nullptr);
    const float side = g.spacing * 3.0f * static_cast<float>(g.tileBricks);
    // Which way each of its places gets light from the sides: a room with one window that of the window alone.
    DistantLight sides, none;
    sides.horizon = {1, 1, 1};
    std::vector<ProbeVolume> lit(1), dark(1);
    const float all = std::sqrt(lengthSq(g.size()));
    relitNear(prefab, sides, prefab.corner, all, lit[0]);
    relitNear(prefab, none, prefab.corner, all, dark[0]);
    const auto way = [&](Vec3 local) {
        const WorldPosition at = prefab.corner + rotate(prefab.rotation, local);
        const ProbeSample a = sampleProbes(lit, at, {}), b = sampleProbes(dark, at, {});
        const float light = luminance(a.light) - luminance(b.light);
        if (!(light > 1e-5f)) return Vec3{};
        const Vec3 along{luminance(a.along[0] - b.along[0]), luminance(a.along[1] - b.along[1]), luminance(a.along[2] - b.along[2])};
        return rotate(conjugate(prefab.rotation), along) * (1.0f / light);
    };
    for (uint32_t i = 0; i < g.tileCount(); ++i) {
        if (!g.has(i)) continue;
        const std::shared_ptr<const ProbeTile> tile = g.tile(i);
        if (!tile) return nullptr;
        if (!tile->followsDay()) {
            out->tiles[i] = tile;
            continue;
        }
        const Vec3 low = Vec3{static_cast<float>(i % g.tilesX()), static_cast<float>(i / g.tilesX() % g.tilesY()), static_cast<float>(i / (g.tilesX() * g.tilesY()))} * side;
        RelitTile lit = relight(g, *tile, [&](Vec3 at) { return place.at(prefab.corner + rotate(prefab.rotation, low + at), way(low + at)); });
        auto copy = std::make_shared<ProbeTile>(*tile);
        copy->light = std::move(lit.light);
        copy->scale = lit.scale;
        copy->lamps.clear();
        copy->response.clear();
        copy->responseScale.clear();
        out->tiles[i] = std::move(copy);
    }
    return out;
}

}  // namespace me::lightprobes
