#include "me/lightprobes/ProbeBake.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace me::lightprobes {
namespace {

using namespace raytracing;
using render::ProbeGrid;

constexpr float kReach = 2.0f;           // how far a probe looks around, in spacings: any point of a cell is nearer
constexpr float kInWall = 0.25f;         // a probe that sees this share of backs is inside something
constexpr float kMargin = 0.2f;          // spacings a probe keeps off surfaces, if it can
constexpr size_t kPortion = 1u << 17;    // probes in one job: its buffers stay small
static_assert(DistanceResult::kSide == ProbeGrid::kMapSide);

float luminance(Vec3 c) { return c.x * 0.2126f + c.y * 0.7152f + c.z * 0.0722f; }

struct Dims {
    int x, y, z;
    explicit Dims(const ProbeLayout& l) : x(static_cast<int>(l.bricks[0]) * 3 + 1), y(static_cast<int>(l.bricks[1]) * 3 + 1), z(static_cast<int>(l.bricks[2]) * 3 + 1) {}
    size_t at(int i, int j, int k) const { return static_cast<size_t>(i) + static_cast<size_t>(x) * (static_cast<size_t>(j) + static_cast<size_t>(y) * static_cast<size_t>(k)); }
    bool holds(int i, int j, int k) const { return i >= 0 && j >= 0 && k >= 0 && i < x && j < y && k < z; }
    size_t count() const { return static_cast<size_t>(x) * static_cast<size_t>(y) * static_cast<size_t>(z); }
};

constexpr int bitOf(int dx, int dy, int dz) { return (dx + 1) + 3 * (dy + 1) + 9 * (dz + 1); }

// Neighbours (at most one step apart each way) that see each other. Asked from both: a surface may be met from one side only.
bool sees(const std::vector<ProbeBake::Probe>& probes, const Dims& d, const int a[3], const int b[3]) {
    const int dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
    return ((probes[d.at(a[0], a[1], a[2])].around.free >> bitOf(dx, dy, dz)) & 1u) != 0 &&
           ((probes[d.at(b[0], b[1], b[2])].around.free >> bitOf(-dx, -dy, -dz)) & 1u) != 0;
}

// The probes around one inside a wall: true when they fall into groups that do not see each other, so on both sides of it.
bool onBothSides(const std::vector<ProbeBake::Probe>& probes, const Dims& d, int i, int j, int k) {
    int found[26][3], count = 0, group[26];
    for (int dz = -1; dz <= 1; ++dz)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                if (!d.holds(i + dx, j + dy, k + dz)) continue;
                const ProbeBake::Probe& p = probes[d.at(i + dx, j + dy, k + dz)];
                if (!p.wanted || p.inWall) continue;
                found[count][0] = i + dx;
                found[count][1] = j + dy;
                found[count][2] = k + dz;
                group[count] = count;
                ++count;
            }
    int groups = count;
    for (int a = 0; a < count; ++a)
        for (int b = a + 1; b < count; ++b) {
            if (group[a] == group[b]) continue;
            if (std::max({std::abs(found[a][0] - found[b][0]), std::abs(found[a][1] - found[b][1]), std::abs(found[a][2] - found[b][2])}) > 1) continue;
            if (!sees(probes, d, found[a], found[b])) continue;
            const int from = group[b], to = group[a];
            for (int c = 0; c < count; ++c)
                if (group[c] == from) group[c] = to;
            --groups;
        }
    return groups > 1;
}

/// Moves the probes that stand right at a surface off it. (All a map holds of a wall 2 cm away is a cliff between two texels:
/// which side of it a place is on gets lost.)
std::vector<uint32_t> moveOffSurfaces(std::vector<ProbeBake::Probe>& probes, const std::vector<uint32_t>& of) {
    constexpr uint32_t kSide = DistanceResult::kSide;
    Vec3 directions[kSide * kSide];
    for (uint32_t i = 0; i < kSide * kSide; ++i)
        directions[i] = octaDirection(static_cast<float>(i % kSide) / (kSide - 1), static_cast<float>(i / kSide) / (kSide - 1));
    struct Step {
        Vec3 way;
        float length;
    };
    std::vector<Step> steps;  // short ones first
    for (const float length : {0.1f, 0.2f, 0.3f})
        for (int i = 0; i < 27; ++i)
            if (i != 13) steps.push_back({normalize(Vec3{static_cast<float>(i % 3 - 1), static_cast<float>(i / 3 % 3 - 1), static_cast<float>(i / 9 - 1)}), length});
    std::vector<uint32_t> moved;
    for (const uint32_t at : of) {
        ProbeBake::Probe& p = probes[at];
        Vec3 met[kSide * kSide];  // where the ways end
        float distance[kSide * kSide], clear = 1e30f;
        for (uint32_t i = 0; i < kSide * kSide; ++i) {
            const Vec3 d = directions[i];
            distance[i] = 1.0f / (std::max(p.around.nearness[i], 1e-3f) * (std::abs(d.x) + std::abs(d.y) + std::abs(d.z)));
            met[i] = d * distance[i];
            clear = std::min(clear, distance[i]);
        }
        if (clear >= kMargin) continue;
        float best = clear + 0.02f;
        for (const Step& s : steps) {
            float room = 1e30f;
            for (uint32_t i = 0; i < kSide * kSide && room > best; ++i) {
                room = std::min(room, std::sqrt(lengthSq(met[i] - s.way * s.length)));
                if (dot(directions[i], s.way) > 0.95f && distance[i] < s.length + best) room = 0.0f;  // (nothing in the way there)
            }
            if (room <= best) continue;
            best = room;
            p.moved = s.way * s.length;
            if (best >= kMargin) break;
        }
        if (lengthSq(p.moved) > 0.0f) moved.push_back(at);
    }
    return moved;
}

}  // namespace

ProbeLayout probeLayout(Vec3 size, float spacing) {
    ProbeLayout l;
    const float brick = std::max(spacing, 1e-3f) * 3.0f;
    const float s[3] = {size.x, size.y, size.z};
    float covered[3];
    for (int a = 0; a < 3; ++a) {
        l.bricks[a] = static_cast<uint32_t>(std::clamp(std::ceil(std::abs(s[a]) / brick - 1e-3f), 1.0f, 1e6f));
        covered[a] = static_cast<float>(l.bricks[a]) * brick;
    }
    l.size = {covered[0], covered[1], covered[2]};
    l.corner = l.size * -0.5f;
    return l;
}

// ================================================================================ packing

std::shared_ptr<ProbeGrid> packProbes(const ProbeLayout& layout, float spacing, std::vector<ProbeBake::Probe>& probes, ProbeBake::Stats* stats) {
    using Probe = ProbeBake::Probe;
    const Dims d(layout);
    auto grid = std::make_shared<ProbeGrid>();
    grid->spacing = spacing;
    grid->bricksX = layout.bricks[0];
    grid->bricksY = layout.bricks[1];
    grid->bricksZ = layout.bricks[2];

    // Probes inside walls: do their neighbours stand on both sides? Then the light of the nearest ones around them, ring by
    // ring (three rings: filtering never reads farther from a place in the air).
    std::vector<uint8_t> between(probes.size(), 0), lit(probes.size(), 0);
    std::vector<uint32_t> dark;
    for (int k = 0; k < d.z; ++k)
        for (int j = 0; j < d.y; ++j)
            for (int i = 0; i < d.x; ++i) {
                const size_t at = d.at(i, j, k);
                const Probe& p = probes[at];
                lit[at] = p.wanted && !p.inWall;
                if (!p.wanted || !p.inWall) continue;
                between[at] = onBothSides(probes, d, i, j, k);
                dark.push_back(static_cast<uint32_t>(at));
            }
    for (int ring = 0; ring < 3 && !dark.empty(); ++ring) {
        std::vector<uint32_t> found, left;
        for (const uint32_t at : dark) {
            const int i = static_cast<int>(at) % d.x, j = static_cast<int>(at) / d.x % d.y, k = static_cast<int>(at) / d.x / d.y;
            Vec3 l0, l1[3];
            float total = 0.0f;
            for (int dz = -1; dz <= 1; ++dz)
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (!d.holds(i + dx, j + dy, k + dz)) continue;
                        const size_t n = d.at(i + dx, j + dy, k + dz);
                        if (!lit[n]) continue;
                        const float w = 1.0f / static_cast<float>(dx * dx + dy * dy + dz * dz);
                        l0 = l0 + probes[n].l0 * w;
                        for (int a = 0; a < 3; ++a) l1[a] = l1[a] + probes[n].l1[a] * w;
                        total += w;
                    }
            if (total <= 0.0f) {
                left.push_back(at);
                continue;
            }
            probes[at].l0 = l0 * (1.0f / total);
            for (int a = 0; a < 3; ++a) probes[at].l1[a] = l1[a] * (1.0f / total);
            found.push_back(at);
        }
        for (const uint32_t at : found) lit[at] = 1;  // (after the ring: the order of the probes does not matter)
        dark = std::move(left);
    }

    float brightest = 0.0f;
    for (size_t i = 0; i < probes.size(); ++i)
        if (lit[i])
            for (const Vec3 v : {probes[i].l0, probes[i].l1[0], probes[i].l1[1], probes[i].l1[2]})
                brightest = std::max({brightest, std::abs(v.x), std::abs(v.y), std::abs(v.z)});
    grid->scale = brightest > 30000.0f ? brightest / 30000.0f : 1.0f;

    std::vector<uint32_t> mapOf(probes.size(), ProbeGrid::kNone);  // per probe: its map, once some brick needed it
    ProbeBake::Stats made;
    for (uint32_t bz = 0; bz < layout.bricks[2]; ++bz)
        for (uint32_t by = 0; by < layout.bricks[1]; ++by)
            for (uint32_t bx = 0; bx < layout.bricks[0]; ++bx) {
                const int o[3] = {static_cast<int>(bx) * 3, static_cast<int>(by) * 3, static_cast<int>(bz) * 3};
                const auto probeAt = [&](uint32_t i) { return d.at(o[0] + static_cast<int>(i & 3), o[1] + static_cast<int>((i >> 2) & 3), o[2] + static_cast<int>(i >> 4)); };
                bool any = false;
                for (uint32_t i = 0; i < 64 && !any; ++i) any = probes[probeAt(i)].wanted && !probes[probeAt(i)].inWall;
                if (!any) continue;
                ProbeGrid::Brick brick{bx, by, bz, 0, 0, ProbeGrid::kNone};
                for (int cz = 0; cz < 3; ++cz)
                    for (int cy = 0; cy < 3; ++cy)
                        for (int cx = 0; cx < 3; ++cx) {
                            bool guarded = false;
                            int seen[8][3], count = 0;
                            for (int i = 0; i < 8 && !guarded; ++i) {
                                const int c[3] = {o[0] + cx + (i & 1), o[1] + cy + ((i >> 1) & 1), o[2] + cz + (i >> 2)};
                                const size_t at = d.at(c[0], c[1], c[2]);
                                if (!probes[at].wanted) guarded = true;  // what lies there is not known
                                else if (probes[at].inWall) guarded = between[at] != 0;
                                else {
                                    for (int b = 0; b < count && !guarded; ++b) guarded = !sees(probes, d, seen[b], c);
                                    std::copy(c, c + 3, seen[count++]);
                                }
                            }
                            // (nothing but wall: nobody looks there)
                            if (guarded) brick.guarded |= 1u << (cx + 3 * cy + 9 * cz), ++made.guardedCells;
                        }
                if (brick.guarded) {
                    brick.probes = static_cast<uint32_t>(grid->corners.size() / ProbeGrid::kBrickProbes);
                    for (uint32_t i = 0; i < 64; ++i) {
                        const size_t at = probeAt(i);
                        const Probe& p = probes[at];
                        uint32_t map = !p.wanted ? ProbeGrid::kUnknown : !p.inWall ? 0 : between[at] ? ProbeGrid::kInWall : ProbeGrid::kOpen;
                        if (map == 0) {
                            // (only what a guarded cell asks for)
                            const uint32_t x = i & 3, y = (i >> 2) & 3, z = i >> 4;
                            bool asked = false;
                            for (uint32_t c = 0; c < 8 && !asked; ++c) {
                                const uint32_t cx = x - (c & 1), cy = y - ((c >> 1) & 1), cz = z - (c >> 2);
                                asked = cx < 3 && cy < 3 && cz < 3 && ((brick.guarded >> (cx + 3 * cy + 9 * cz)) & 1u);
                            }
                            if (!asked) map = ProbeGrid::kOpen;
                            else if (mapOf[at] != ProbeGrid::kNone) map = mapOf[at];
                            else {
                                map = mapOf[at] = static_cast<uint32_t>(grid->visibility.size() / ProbeGrid::kMapTexels);
                                for (const float near : p.around.nearness) grid->visibility.push_back(render::toHalf(near));
                            }
                        }
                        grid->corners.push_back({map, map < ProbeGrid::kOpen ? p.moved : Vec3{}});
                    }
                }
                const size_t first = grid->light.size();
                grid->light.resize(first + ProbeGrid::kLightValues);
                const float over = 1.0f / grid->scale;
                for (uint32_t i = 0; i < 64; ++i) {
                    const Probe& p = probes[probeAt(i)];
                    const float v[12] = {p.l0.x, p.l0.y, p.l0.z, p.l1[0].x, p.l1[0].y, p.l1[0].z, p.l1[1].x, p.l1[1].y, p.l1[1].z, p.l1[2].x, p.l1[2].y, p.l1[2].z};
                    for (uint32_t k = 0; k < 12; ++k) grid->light[first + (size_t{k / 4} * 64 + i) * 4 + k % 4] = render::toHalf(v[k] * over);
                }
                grid->bricks.push_back(brick);
            }
    made.bricks = static_cast<uint32_t>(grid->bricks.size());
    for (const Probe& p : probes) made.probes += p.wanted, made.inWalls += p.wanted && p.inWall;
    if (stats) {
        const float noise = stats->noise;
        *stats = made;
        stats->noise = noise;
    }
    return grid;
}

// ================================================================================ ProbeBake

std::unique_ptr<ProbeBake> ProbeBake::create(PathTracer& tracer, DistanceTracer& distances, std::shared_ptr<RayScene> scene, const ProbeBakeSettings& settings,
                                             std::string* error) {
    const auto no = [&](const char* why) {
        if (error) *error = why;
        return nullptr;
    };
    if (!scene) return no("no scene");
    if (!(settings.spacing > 0.0f) || !std::isfinite(settings.spacing) || !std::isfinite(lengthSq(settings.size))) return no("the spacing of the probes must be more than 0");
    std::unique_ptr<ProbeBake> bake(new ProbeBake(tracer, distances, std::move(scene), settings));
    ProbeLayout& l = bake->layout_;
    l = probeLayout(settings.size, settings.spacing);
    // (the renderer counts bricks in floats; the memory of a bake: 250 bytes a probe)
    if (uint64_t{l.bricks[0]} * l.bricks[1] * l.bricks[2] > (1u << 24) || l.probes() > (1u << 28))
        return no("too many probes for one volume: a wider spacing, or several volumes");
    const Dims d(l);
    bake->probes_.resize(d.count());
    for (int a = 0; a < 3; ++a) bake->axes_[a] = rotate(settings.rotation, Vec3{a == 0 ? 1.0f : 0.0f, a == 1 ? 1.0f : 0.0f, a == 2 ? 1.0f : 0.0f});
    if (settings.everywhere)
        for (Probe& p : bake->probes_) p.wanted = true;
    else {
        const Quat back = conjugate(settings.rotation);
        for (const ProbeBakeSettings::Point& point : settings.points) {
            const Vec3 at = (rotate(back, point.position - settings.center) - l.corner) * (1.0f / settings.spacing);
            const float range = std::max(point.range, 0.0f) / settings.spacing;
            const auto lo = [](float v) { return static_cast<int>(std::clamp(std::floor(v), 0.0f, 1e6f)); };
            const auto hi = [](float v, int most) { return static_cast<int>(std::clamp(std::ceil(v), -1.0f, static_cast<float>(most - 1))); };
            for (int k = lo(at.z - range - 1); k <= hi(at.z + range + 1, d.z); ++k)
                for (int j = lo(at.y - range - 1); j <= hi(at.y + range + 1, d.y); ++j)
                    for (int i = lo(at.x - range - 1); i <= hi(at.x + range + 1, d.x); ++i) {
                        const Vec3 to = Vec3{static_cast<float>(i), static_cast<float>(j), static_cast<float>(k)} - at;
                        // (always the 8 around the point, however short its range)
                        const bool corner = std::max({std::abs(to.x), std::abs(to.y), std::abs(to.z)}) < 1.0f;
                        if (corner || lengthSq(to) <= range * range) bake->probes_[d.at(i, j, k)].wanted = true;
                    }
        }
    }
    for (size_t i = 0; i < bake->probes_.size(); ++i)
        if (bake->probes_[i].wanted) bake->places_.push_back(static_cast<uint32_t>(i));
    return bake;
}

ProbeBake::~ProbeBake() {
    if (moving_.valid()) moving_.wait();
    if (packing_.valid()) packing_.wait();
}

bool ProbeBake::fail(std::string why) {
    error_ = std::move(why);
    stage_ = Stage::Done;
    distanceJob_.reset();
    lightJob_.reset();
    return true;
}

float ProbeBake::progress() const {
    const auto share = [&](float running) { return places_.empty() ? 1.0f : (static_cast<float>(next_) + static_cast<float>(running_) * running) / static_cast<float>(places_.size()); };
    switch (stage_) {
        case Stage::Distances: return 0.06f * share(distanceJob_ ? distanceJob_->progress() : 0.0f);
        case Stage::Moving: return 0.06f;
        case Stage::MovedDistances: return 0.06f + 0.04f * share(distanceJob_ ? distanceJob_->progress() : 0.0f);
        case Stage::Light: return 0.1f + 0.88f * share(lightJob_ ? lightJob_->progress() : 0.0f);
        case Stage::Packing: return 0.98f;
        case Stage::Done: break;
    }
    return 1.0f;
}

void ProbeBake::takeDistances() {
    const std::vector<DistanceResult> results = distanceJob_->results();
    for (size_t i = 0; i < results.size(); ++i) {
        Probe& p = probes_[places_[next_ + i]];
        const bool inWall = static_cast<float>(results[i].back) / 65535.0f > kInWall;
        if (stage_ == Stage::Distances) {
            p.around = results[i];
            p.inWall = inWall;
        } else if (inWall) p.moved = {};  // (through something thin that no ray met)
        else std::copy(std::begin(results[i].nearness), std::end(results[i].nearness), p.around.nearness);  // (`free` is about the places in the grid)
    }
    distanceJob_.reset();
}

void ProbeBake::takeLight() {
    const std::vector<TraceResult> results = lightJob_->results();
    for (size_t i = 0; i < results.size(); ++i) {
        Probe& p = probes_[places_[next_ + i]];
        const TraceResult& r = results[i];
        p.l0 = r.light;
        for (int a = 0; a < 3; ++a) p.l1[a] = (r.along[0] * axes_[a].x + r.along[1] * axes_[a].y + r.along[2] * axes_[a].z) * 2.0f;
        const float light = luminance(r.light);
        if (light > 1e-4f) stats_.noise = std::max(stats_.noise, r.noise / light);
    }
    lightJob_.reset();
}

bool ProbeBake::update() {
    if (stage_ == Stage::Done) return true;
    std::string why;
    const Dims d(layout_);
    const auto placeOf = [&](uint32_t at) {
        const Vec3 local = layout_.corner + Vec3{static_cast<float>(at % static_cast<uint32_t>(d.x)), static_cast<float>(at / static_cast<uint32_t>(d.x) % static_cast<uint32_t>(d.y)),
                                                 static_cast<float>(at / static_cast<uint32_t>(d.x) / static_cast<uint32_t>(d.y))} * settings_.spacing + probes_[at].moved * settings_.spacing;
        return settings_.center + rotate(settings_.rotation, local);
    };
    if (stage_ == Stage::Moving) {
        if (moving_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        places_ = moving_.get();
        next_ = 0;
        stage_ = Stage::MovedDistances;
    }
    if (stage_ == Stage::Distances || stage_ == Stage::MovedDistances) {
        if (distanceJob_) {
            if (!distanceJob_->update()) return false;
            takeDistances();
            next_ += running_;
        }
        running_ = std::min(kPortion, places_.size() - next_);
        if (running_ > 0) {
            std::vector<DistancePlace> places;
            places.reserve(running_);
            for (size_t i = 0; i < running_; ++i) places.push_back({placeOf(places_[next_ + i]), settings_.spacing});
            DistanceSettings s;
            std::copy(axes_, axes_ + 3, s.axes);
            s.reach = kReach;
            s.portionMs = settings_.portionMs;
            distanceJob_ = distances_.createJob(scene_, places, s, &why);
            return distanceJob_ ? false : fail(why);
        }
        next_ = 0;
        if (stage_ == Stage::Distances) {
            std::erase_if(places_, [&](uint32_t at) { return probes_[at].inWall; });
            lit_ = std::move(places_);
            stage_ = Stage::Moving;
            moving_ = std::async(std::launch::async, [this] { return moveOffSurfaces(probes_, lit_); });
            return false;
        }
        places_ = std::move(lit_);
        stage_ = Stage::Light;
    }
    if (stage_ == Stage::Light) {
        if (lightJob_) {
            if (!lightJob_->update()) return false;
            takeLight();
            next_ += running_;
        }
        running_ = std::min(kPortion, places_.size() - next_);
        if (running_ > 0) {
            std::vector<Receiver> receivers;
            receivers.reserve(running_);
            for (size_t i = 0; i < running_; ++i) receivers.push_back({placeOf(places_[next_ + i]), Receiver::Kind::Probe, {0, 1, 0}, places_[next_ + i]});
            TraceSettings s;
            s.samples = std::max(settings_.samples, 1u);
            s.bounces = std::max(settings_.bounces, 1u);
            s.portionMs = settings_.portionMs;
            lightJob_ = tracer_.createJob(scene_, receivers, s, &why);
            return lightJob_ ? false : fail(why);
        }
        stage_ = Stage::Packing;
        packing_ = std::async(std::launch::async, [layout = layout_, spacing = settings_.spacing, probes = std::move(probes_), stats = stats_]() mutable {
            Packed out;
            out.stats = stats;
            out.grid = packProbes(layout, spacing, probes, &out.stats);
            return out;
        });
    }
    if (packing_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
    Packed packed = packing_.get();
    grid_ = std::move(packed.grid);
    stats_ = packed.stats;
    stage_ = Stage::Done;
    return true;
}

void ProbeBake::finish() {
    while (!update()) {
        if (distanceJob_) distanceJob_->finish();
        else if (lightJob_) lightJob_->finish();
        else if (moving_.valid()) moving_.wait();
        else if (packing_.valid()) packing_.wait();
    }
}

}  // namespace me::lightprobes
