#include "ProbeField.h"

#include <algorithm>
#include <atomic>
#include <cmath>

namespace me::lightprobes {
namespace {

using namespace raytracing;
using namespace render;

constexpr size_t kAtOnce = 12;       // bakes of tiles: each has one portion of work on the card or waits for the processor, so several keep it busy
constexpr float kPortion = 0.5f;     // of a frame's time on the card
constexpr float kIdle = 2.0f;        // s a region stays without a camera
constexpr uint64_t kFieldIds = 0x50F1'E1D0'0000'0000ull;

std::atomic<uint64_t> g_generations{0};  // (a renderer tells volumes of all worlds apart by it)

int64_t tileOf(double v, double side) { return static_cast<int64_t>(std::floor(v / side)); }

}  // namespace

std::unique_ptr<ProbeField> ProbeField::create(rhi::Device& device, const std::string& shaderDirectory, std::string* error, PathTracer::Choice choice) {
    std::unique_ptr<ProbeField> f(new ProbeField());
    const rhi::AsyncPipelines async(device);  // (the first time, a driver works on them for half a second: a game goes on meanwhile)
    f->tracer_ = PathTracer::create(device, shaderDirectory, choice, error);
    if (!f->tracer_) return nullptr;
    f->distances_ = DistanceTracer::create(device, shaderDirectory, f->tracer_->method(), error);
    if (!f->distances_) return nullptr;
    return f;
}

ProbeField::~ProbeField() = default;

void ProbeField::update(const World& world, std::span<const WorldPosition> cameras, const ProbeFieldSettings& given, const DistantLight& day, float seconds) {
    ProbeFieldSettings s = given;
    const auto sane = [](float v, float fallback, float least) { return std::isfinite(v) ? std::max(v, least) : fallback; };
    s.spacing = sane(s.spacing, 2.0f, 0.1f);
    s.range = sane(s.range, 64.0f, s.spacing);
    s.height = sane(s.height, 32.0f, s.spacing);
    s.reach = sane(s.reach, 16.0f, 0.0f);
    s.gpuMs = sane(s.gpuMs, 1.5f, 0.05f);
    s.samples = std::max(s.samples, 1u);
    intensity_ = sane(s.intensity, 1.0f, 0.0f);
    range_ = s.range;
    priority_ = s.priority;

    // A sun that stands still is one direction, exactly. Once it moves, the light is kept for places all over the sky.
    if (!sunKnown_) {
        firstSun_ = day.toSun;
        sunKnown_ = true;
    } else if (!sunMoves_ && dot(firstSun_, day.toSun) < 0.99985f) {  // 1 degree
        sunMoves_ = true;
    }

    // Cameras that stand close together share a region.
    for (auto& r : regions_) r->idle += seconds;
    const float near = s.range * 0.25f;
    for (const WorldPosition& c : cameras) {
        Region* best = nullptr;
        float distance = near * near;
        for (auto& r : regions_)
            if (const float d = distanceSq(r->camera, c); d <= distance) {
                best = r.get();
                distance = d;
            }
        if (!best) {  // one whose camera jumped takes its light along where it still fits
            for (auto& r : regions_)
                if (r->idle > 0.0f && !best) best = r.get();
        }
        if (!best) {
            regions_.push_back(std::make_unique<Region>());
            best = regions_.back().get();
            best->live = std::make_unique<lightbaking::LiveScene>(tracer_->needsTrees());
        }
        if (best->idle > 0.0f || best->generations.empty()) best->camera = c;
        best->idle = 0.0f;
    }
    std::erase_if(regions_, [](const auto& r) { return r->idle > kIdle; });
    pace_->frame(s.gpuMs);
    for (auto& r : regions_)
        if (r->idle == 0.0f) updateRegion(world, *r, s, day, seconds);
}

void ProbeField::updateRegion(const World& world, Region& r, const ProbeFieldSettings& s, const DistantLight& day, float seconds) {
    // the world
    lightbaking::LiveSceneSettings live;
    live.range = s.range * 1.25f + 24.0f;  // (its place moves on in steps of a quarter)
    live.groundCell = std::max(1.0f, s.spacing);
    live.detail = s.spacing * 0.1f;
    live.without = s.without;
    r.live->update(world, r.camera, live, seconds);
    if (lightbaking::LiveScene::Result found; r.live->take(found)) {
        if (s.skyOnly) found.data.lights.clear();
        r.lit = !found.data.lights.empty() || !found.data.emitters.empty();
        r.instances = found.instances;
        r.lamps = found.lamps;
        if (auto scene = tracer_->createScene(std::move(found.data), &error_)) {
            r.scene = std::move(scene);
            r.origin = found.origin;
        }
        for (const lightbaking::WorldBox& box : found.changed)
            for (Generation& g : r.generations) {
                const double side = g.side();
                const auto touches = [&](const Key& k, float reach) {
                    const auto apart = [&](int64_t tile, double lo, double hi) { return std::max({static_cast<double>(tile) * side - hi, lo - static_cast<double>(tile + 1) * side, 0.0}); };
                    const double x = apart(std::get<2>(k), box.min.exactX(), box.max.exactX()), y = apart(std::get<1>(k), box.min.exactY(), box.max.exactY()),
                                 z = apart(std::get<0>(k), box.min.exactZ(), box.max.exactZ());
                    return x * x + y * y + z * z <= static_cast<double>(reach) * reach;
                };
                for (auto& [key, tile] : g.tiles) {
                    if (!touches(key, s.reach)) continue;
                    tile.stale = true;
                    tile.near |= touches(key, 0.0f);
                }
                for (Baking& b : r.baking) {
                    if (b.generation != g.id || !touches(b.key, s.reach)) continue;
                    b.stale = true;
                    b.near |= touches(b.key, 0.0f);
                }
            }
    }

    // the tiles
    const bool spread = !s.skyOnly && sunMoves_ && s.suns > 0;
    if (r.generations.empty() || r.generations.back().spacing != s.spacing || r.generations.back().skyOnly != s.skyOnly || r.generations.back().spread != spread) {
        Generation g;
        g.id = ++g_generations;
        g.spacing = s.spacing;
        g.skyOnly = s.skyOnly;
        g.spread = spread;
        if (spread) g.suns = spreadSuns(s.suns, firstSun_);
        else if (!s.skyOnly) g.suns = {firstSun_};
        // one that has nothing yet need not be kept; of the others the one before
        if (!r.generations.empty() && !r.generations.back().grid) r.generations.pop_back();
        while (r.generations.size() > 1) r.generations.erase(r.generations.begin());
        r.generations.push_back(std::move(g));
        for (Baking& b : r.baking) b.drop = b.generation != r.generations.back().id;
    }
    for (Generation& g : r.generations) arrange(r, g, s);
    Generation& g = r.generations.back();
    for (Baking& b : r.baking) {
        if (b.drop || !b.bake->update()) continue;
        b.drop = true;
        if (!b.bake->grid()) {
            error_ = b.bake->error();
            continue;
        }
        Tile& t = g.tiles[b.key];
        t.tile = b.bake->grid()->tiles.empty() ? nullptr : b.bake->grid()->tiles.front();
        t.stale = b.stale;  // (it shows the world of before, but nearer than what was there)
        t.near = b.near;
        g.dirty = true;
        ++baked_;
    }
    std::erase_if(r.baking, [](const Baking& b) { return b.drop; });
    if (tracer_->failed() || distances_->failed()) error_ = "the shaders that trace rays do not compile on this graphics card";
    if (r.scene && tracer_->ready() && distances_->ready())
        while (r.baking.size() < kAtOnce && startBake(r, g, s, day)) {}
    for (Generation& each : r.generations)
        if (each.dirty) rebuild(each);
    if (r.generations.size() > 1 && g.tiles.size() == size_t{g.count[0]} * g.count[1] * g.count[2]) r.generations.erase(r.generations.begin());
}

// The grid moves along with the camera, by whole tiles; what is no longer in it is forgotten.
void ProbeField::arrange(Region& r, Generation& g, const ProbeFieldSettings& s) {
    const double side = g.side();
    const auto low = [&](double at, float range) { return tileOf(at - range, side); };
    const auto many = [&](float range) { return static_cast<uint32_t>(std::ceil(2.0 * range / side)) + 1; };
    const Key first{low(r.camera.exactZ(), s.range), low(r.camera.exactY(), s.height), low(r.camera.exactX(), s.range)};
    const uint32_t wide = many(s.range), high = many(s.height);
    if (first == g.first && g.count[0] == wide && g.count[1] == high) return;
    g.first = first;
    g.count[0] = g.count[2] = wide;
    g.count[1] = high;
    g.dirty = true;
    const auto outside = [&](const Key& k) {
        const int64_t x = std::get<2>(k) - std::get<2>(first), y = std::get<1>(k) - std::get<1>(first), z = std::get<0>(k) - std::get<0>(first);
        return x < 0 || y < 0 || z < 0 || x >= wide || y >= high || z >= wide;
    };
    std::erase_if(g.tiles, [&](const auto& t) { return outside(t.first); });
    for (Baking& b : r.baking)
        if (b.generation == g.id && outside(b.key)) b.drop = true;
}

bool ProbeField::startBake(Region& r, Generation& g, const ProbeFieldSettings& s, const DistantLight& day) {
    // The nearest without light first; where the world changed, light that is there but wrong counts as a bit farther away.
    const double side = g.side();
    Key best{};
    double score = 1e300;
    for (uint32_t z = 0; z < g.count[2]; ++z)
        for (uint32_t y = 0; y < g.count[1]; ++y)
            for (uint32_t x = 0; x < g.count[0]; ++x) {
                const Key k{std::get<0>(g.first) + z, std::get<1>(g.first) + y, std::get<2>(g.first) + x};
                const auto apart = [&](int64_t tile, double at) { return std::max({static_cast<double>(tile) * side - at, at - static_cast<double>(tile + 1) * side, 0.0}); };
                const double dx = apart(std::get<2>(k), r.camera.exactX()), dy = apart(std::get<1>(k), r.camera.exactY()), dz = apart(std::get<0>(k), r.camera.exactZ());
                double far = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (const auto t = g.tiles.find(k); t != g.tiles.end()) {
                    if (!t->second.stale) continue;
                    if (!t->second.near) far += s.reach;
                }
                if (far >= score) continue;
                bool running = false;
                for (const Baking& b : r.baking) running |= b.key == k && b.generation == g.id;
                if (running) continue;
                best = k;
                score = far;
            }
    if (score == 1e300) return false;

    ProbeBakeSettings b;
    const WorldPosition middle = WorldPosition::at((static_cast<double>(std::get<2>(best)) + 0.5) * side, (static_cast<double>(std::get<1>(best)) + 0.5) * side,
                                                   (static_cast<double>(std::get<0>(best)) + 0.5) * side);
    b.center = middle - r.origin;
    b.size = Vec3{1, 1, 1} * g.side();
    b.spacing = g.spacing;
    b.widest = g.spacing * static_cast<float>(kTileBricks);
    b.tileBricks = kTileBricks;
    b.samples = r.lit ? s.samples : 1;
    b.bounces = s.skyOnly ? std::min(s.bounces, 2u) : s.bounces;
    b.portionMs = s.gpuMs * kPortion;
    b.pace = pace_;
    b.followDay = true;
    b.suns = g.suns;
    b.daySamples = s.skyOnly ? std::min(s.samples, 32u) : s.samples;
    b.day = day;
    for (int i = 0; i < 3; ++i) b.place[i] = (i == 0 ? std::get<2>(best) : i == 1 ? std::get<1>(best) : std::get<0>(best)) * kTileBricks * 3;
    Baking work;
    work.key = best;
    work.generation = g.id;
    work.bake = ProbeBake::create(*tracer_, *distances_, r.scene, b, &error_);
    if (!work.bake) return false;
    if (const auto t = g.tiles.find(best); t != g.tiles.end()) t->second.stale = t->second.near = false;  // (it is on its way)
    r.baking.push_back(std::move(work));
    return true;
}

void ProbeField::rebuild(Generation& g) {
    g.dirty = false;
    auto grid = std::make_shared<ProbeGrid>();
    grid->spacing = g.spacing;
    grid->tileBricks = kTileBricks;
    grid->bricksX = g.count[0] * kTileBricks;
    grid->bricksY = g.count[1] * kTileBricks;
    grid->bricksZ = g.count[2] * kTileBricks;
    grid->suns = g.suns;
    grid->tiles.resize(grid->tileCount());
    bool any = false;
    for (const auto& [k, t] : g.tiles) {
        const auto x = static_cast<size_t>(std::get<2>(k) - std::get<2>(g.first)), y = static_cast<size_t>(std::get<1>(k) - std::get<1>(g.first)),
                   z = static_cast<size_t>(std::get<0>(k) - std::get<0>(g.first));
        grid->tiles[x + g.count[0] * (y + g.count[1] * z)] = t.tile;
        any |= t.tile != nullptr;
    }
    g.grid = any ? std::move(grid) : nullptr;
}

void ProbeField::collect(std::vector<ProbeVolume>& out) const {
    for (const auto& r : regions_)
        for (size_t i = 0; i < r->generations.size(); ++i) {
            const Generation& g = r->generations[i];
            if (!g.grid) continue;
            const double side = g.side();
            ProbeVolume v;
            v.grid = g.grid;
            v.corner = WorldPosition::at(static_cast<double>(std::get<2>(g.first)) * side, static_cast<double>(std::get<1>(g.first)) * side, static_cast<double>(std::get<0>(g.first)) * side);
            v.strength = intensity_;
            v.priority = priority_ - static_cast<int>(r->generations.size() - 1 - i);
            v.range = range_;
            v.id = kFieldIds + g.id;
            out.push_back(std::move(v));
        }
}

ProbeField::Stats ProbeField::stats() const {
    Stats s;
    s.baked = baked_;
    s.regions = regions_.size();
    size_t wanted = 0;
    for (const auto& r : regions_) {
        s.instances += r->instances;
        s.lamps += r->lamps;
        s.baking += r->baking.size();
        if (r->scene) s.sceneBytes += r->scene->gpuBytes();
        if (r->generations.empty()) continue;
        const Generation& g = r->generations.back();
        const size_t all = size_t{g.count[0]} * g.count[1] * g.count[2];
        wanted += all;
        s.tiles += g.tiles.size();
        s.missing += all - g.tiles.size();
        for (const auto& [k, t] : g.tiles) s.stale += t.stale;
        for (const Generation& each : r->generations)
            if (each.grid) s.probeBytes += each.grid->bytes();
    }
    s.progress = wanted ? static_cast<float>(s.tiles) / static_cast<float>(wanted) : 0.0f;
    return s;
}

}  // namespace me::lightprobes
