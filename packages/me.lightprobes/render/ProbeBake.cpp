#include "me/lightprobes/ProbeBake.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <mutex>
#include <thread>
#include <tuple>
#include <unordered_map>

#include "me/core/JobSystem.h"

namespace me::lightprobes {
namespace {

using namespace raytracing;
using render::ProbeGrid;
using render::ProbeTile;

constexpr float kReach = 2.0f;           // how far a probe looks around, in spacings: any point of a cell is nearer
constexpr float kInWall = 0.25f;         // a probe that sees this share of backs is inside something
constexpr float kDeepInside = 0.6f;      // the same for one that sees nothing but backs, far away
constexpr float kMargin = 0.2f;          // spacings a probe keeps off surfaces, if it can
constexpr size_t kDistancePortion = 1u << 14, kLightPortion = 1u << 16;  // probes in one job: its buffers stay small
constexpr uint32_t kSide = DistanceResult::kSide, kTexels = kSide * kSide;
constexpr uint32_t kMostLevel = 6;       // (ProbeGrid::kMostTileBricks)
constexpr uint32_t kNone = UINT32_MAX;
static_assert(kSide == ProbeGrid::kMapSide);

float luminance(Vec3 c) { return c.x * 0.2126f + c.y * 0.7152f + c.z * 0.0722f; }

constexpr int bitOf(int dx, int dy, int dz) { return (dx + 1) + 3 * (dy + 1) + 9 * (dz + 1); }

// A place in the grid: of a probe counted in the closest probes, of a brick in the smallest bricks.
struct Place {
    int32_t x = 0, y = 0, z = 0;
    Place operator+(Place o) const { return {x + o.x, y + o.y, z + o.z}; }
    Place operator*(int32_t k) const { return {x * k, y * k, z * k}; }
    uint64_t key() const { return static_cast<uint64_t>(x) | (static_cast<uint64_t>(y) << 21) | (static_cast<uint64_t>(z) << 42); }
};
struct Mix {
    size_t operator()(uint64_t k) const {
        k ^= k >> 31;
        k *= 0x9E3779B97F4A7C15ull;
        return static_cast<size_t>(k ^ (k >> 29));
    }
};
using Places = std::unordered_map<uint64_t, uint32_t, Mix>;

struct Leaf {  // a brick
    Place at;
    uint32_t level = 0;
};

// What a probe gets of one source of distant light.
struct Answer {
    float l0[3] = {}, l1[3] = {};  // L1: of the luminance
    float noise = 0.0f, paths = 0.0f;
};

struct Sample {
    Place at;
    uint8_t level = 0;
    bool wanted = false, inWall = false;
    bool rough = false;     // what is around it is more than one flat surface: its bricks are too coarse
    bool lit = false;       // its light is known
    uint32_t free = 0;      // DistanceResult::free
    uint32_t map = kNone;   // of Work::maps; none: nothing is near
    Vec3 moved;
    float noise = 0.0f;                   // of `light`, and of the lamps' alone
    float lampNoise = 0.0f, paths = 0.0f;
    ProbeBake::Light light;
};

const Vec3* directionsOfMap() {
    static const std::vector<Vec3> all = [] {
        std::vector<Vec3> d(kTexels);
        for (uint32_t i = 0; i < kTexels; ++i) d[i] = octaDirection(static_cast<float>(i % kSide) / (kSide - 1), static_cast<float>(i / kSide) / (kSide - 1));
        return d;
    }();
    return all.data();
}

// Where the ways of a map end, in spacings.
void placesMet(const DistanceResult& r, Vec3 (&met)[kTexels], float (&distance)[kTexels]) {
    const Vec3* directions = directionsOfMap();
    for (uint32_t i = 0; i < kTexels; ++i) {
        const Vec3 d = directions[i];
        distance[i] = 1.0f / (std::max(r.nearness[i], 1e-3f) * (std::abs(d.x) + std::abs(d.y) + std::abs(d.z)));
        met[i] = d * distance[i];
    }
}

// Where a probe that stands right at a surface is measured instead: a little off it. (All a map holds of a wall 2 cm away is a
// cliff between two texels: which side of it a place is on gets lost.)
Vec3 offSurfaces(const Vec3 (&met)[kTexels], const float (&distance)[kTexels]) {
    struct Step {
        Vec3 way;
        float length;
    };
    static const std::vector<Step> steps = [] {  // short ones first
        std::vector<Step> all;
        for (const float length : {0.1f, 0.2f, 0.3f})
            for (int i = 0; i < 27; ++i)
                if (i != 13) all.push_back({normalize(Vec3{static_cast<float>(i % 3 - 1), static_cast<float>(i / 3 % 3 - 1), static_cast<float>(i / 9 - 1)}), length});
        return all;
    }();
    const Vec3* directions = directionsOfMap();
    const float clear = *std::min_element(std::begin(distance), std::end(distance));
    Vec3 moved;
    if (clear >= kMargin) return moved;
    float best = clear + 0.02f;
    for (const Step& s : steps) {
        float room = 1e30f;
        for (uint32_t i = 0; i < kTexels && room > best; ++i) {
            room = std::min(room, std::sqrt(lengthSq(met[i] - s.way * s.length)));
            if (dot(directions[i], s.way) > 0.95f && distance[i] < s.length + best) room = 0.0f;  // (nothing in the way there)
        }
        if (room <= best) continue;
        best = room;
        moved = s.way * s.length;
        if (best >= kMargin) break;
    }
    return moved;
}

// What stands within about a cell is more than one flat surface: corners, posts, furniture. (One flat surface, a floor or a
// meadow, is no reason for closer probes: the maps hold it exactly.)
bool roughAround(const Vec3 (&met)[kTexels], const float (&distance)[kTexels]) {
    constexpr float kNear = 1.2f, kFlat = 0.25f;
    Vec3 middle;
    int count = 0;
    float nearest = 1e30f;
    for (uint32_t i = 0; i < kTexels; ++i) {
        nearest = std::min(nearest, distance[i]);
        if (distance[i] < kNear) middle = middle + met[i], ++count;
    }
    if (count == 0) return false;
    if (count < 4) return nearest < 0.8f;
    middle = middle * (1.0f / static_cast<float>(count));
    float c[3][3] = {};
    for (uint32_t i = 0; i < kTexels; ++i) {
        if (distance[i] >= kNear) continue;
        const Vec3 d = met[i] - middle;
        const float v[3] = {d.x, d.y, d.z};
        for (int a = 0; a < 3; ++a)
            for (int b = 0; b < 3; ++b) c[a][b] += v[a] * v[b];
    }
    // The way in which they are spread least: the largest of (trace - c).
    const float trace = c[0][0] + c[1][1] + c[2][2];
    Vec3 n = std::abs(middle.x) + std::abs(middle.y) + std::abs(middle.z) > 1e-3f ? normalize(middle) : Vec3{0.6f, 0.7f, 0.4f};
    for (int k = 0; k < 24; ++k) {
        const Vec3 next{trace * n.x - (c[0][0] * n.x + c[0][1] * n.y + c[0][2] * n.z), trace * n.y - (c[1][0] * n.x + c[1][1] * n.y + c[1][2] * n.z),
                        trace * n.z - (c[2][0] * n.x + c[2][1] * n.y + c[2][2] * n.z)};
        if (!(lengthSq(next) > 1e-12f)) return false;
        n = normalize(next);
    }
    for (uint32_t i = 0; i < kTexels; ++i)
        if (distance[i] < kNear && std::abs(dot(met[i] - middle, n)) > kFlat) return true;
    return false;
}

uint32_t mixed(uint64_t v) { return static_cast<uint32_t>(Mix{}(v) >> 7); }

}  // namespace

// ================================================================================ Work

struct ProbeBake::Work {
    ProbeBakeSettings settings;
    ProbeLayout layout;
    Vec3 axes[3];
    uint32_t most = 0;       // the largest level
    uint32_t tileBricks = 8;
    size_t answersEach = 0;  // sources of distant light: 0, or the sky's three colors and the suns

    std::vector<Sample> samples;
    Places at[kMostLevel + 1];             // per level: which sample stands where
    std::vector<Light> lamps;              // per sample, when it follows the day
    std::vector<Answer> answers;           // per sample answersEach
    std::vector<uint16_t> maps;            // kTexels half floats each
    std::mutex mutex;                      // maps and `moved`, while several portions are looked at
    std::vector<Leaf> leaves;
    Places leafAt[kMostLevel + 1];
    std::vector<uint32_t> traced;          // which of `dark` get paths now
    std::vector<std::vector<uint32_t>> again;  // per kind of light: which of them get more in the next round
    float usualLight = 0.0f;               // the average of those
    std::vector<uint32_t> fresh, moved, dark;  // samples that were not looked at yet; those moved off surfaces; those without light
    std::atomic<int> busy = 0;             // pieces of work on other threads
    std::shared_ptr<ProbeGrid> grid;
    Stats stats;

    Vec3 positionOf(const Sample& s) const {
        const float step = settings.spacing * static_cast<float>(1u << s.level);
        const Vec3 local = layout.corner + Vec3{static_cast<float>(s.at.x), static_cast<float>(s.at.y), static_cast<float>(s.at.z)} * settings.spacing + s.moved * step;
        return settings.center + rotate(settings.rotation, local);
    }
    uint32_t seedOf(const Sample& s) const {
        const auto part = [](int64_t v) { return static_cast<uint64_t>(v) & 0x1FFFFFu; };
        return mixed(part(settings.place[0] + s.at.x) | (part(settings.place[1] + s.at.y) << 21) | (part(settings.place[2] + s.at.z) << 42));
    }
    uint32_t find(uint32_t level, Place p) const {
        if (p.x < 0 || p.y < 0 || p.z < 0) return kNone;
        const auto it = at[level].find(p.key());
        return it == at[level].end() ? kNone : it->second;
    }
    // The brick over a smallest brick; none: kNone.
    uint32_t leafOver(Place p) const {
        if (p.x < 0 || p.y < 0 || p.z < 0) return kNone;
        for (uint32_t l = 0; l <= most; ++l) {
            const int32_t mask = ~((1 << l) - 1);
            if (const auto it = leafAt[l].find(Place{p.x & mask, p.y & mask, p.z & mask}.key()); it != leafAt[l].end()) return it->second;
        }
        return kNone;
    }

    // ---------------------------------------------------------------- probes placed by hand
    Vec3 inGrid(Vec3 position) const { return (rotate(conjugate(settings.rotation), position - settings.center) - layout.corner) * (1.0f / settings.spacing); }
    std::vector<std::pair<Vec3, float>> points;  // in the closest probes
    bool wantedAt(Place p, uint32_t level) const {
        if (settings.everywhere) return true;
        const float step = static_cast<float>(1u << level);
        for (const auto& [at2, range] : points) {
            const Vec3 to = Vec3{static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)} - at2;
            // (always the 8 around the point, however short its range)
            if (std::max({std::abs(to.x), std::abs(to.y), std::abs(to.z)}) < step || lengthSq(to) <= range * range) return true;
        }
        return false;
    }
    bool wantedBrick(const Leaf& b) const {
        if (settings.everywhere) return true;
        const float side = 3.0f * static_cast<float>(1u << b.level);
        const Vec3 lo = Vec3{static_cast<float>(b.at.x), static_cast<float>(b.at.y), static_cast<float>(b.at.z)} * 3.0f;
        for (const auto& [p, range] : points) {
            const Vec3 near{std::clamp(p.x, lo.x, lo.x + side), std::clamp(p.y, lo.y, lo.y + side), std::clamp(p.z, lo.z, lo.z + side)};
            const float reach = range + 1.7321f;
            if (lengthSq(near - p) <= reach * reach) return true;
        }
        return false;
    }

    // ---------------------------------------------------------------- bricks
    void addLeaf(const Leaf& b) {
        if (b.at.x >= static_cast<int32_t>(layout.bricks[0]) || b.at.y >= static_cast<int32_t>(layout.bricks[1]) || b.at.z >= static_cast<int32_t>(layout.bricks[2])) return;
        if (!wantedBrick(b)) return;
        leafAt[b.level].emplace(b.at.key(), static_cast<uint32_t>(leaves.size()));
        leaves.push_back(b);
    }
    // Makes the probes of bricks that do not have theirs yet.
    void addSamples(size_t firstLeaf) {
        for (size_t i = firstLeaf; i < leaves.size(); ++i) {
            const Leaf b = leaves[i];
            const int32_t step = 1 << b.level;
            for (int32_t k = 0; k < 64; ++k) {
                Sample s;
                s.at = b.at * 3 + Place{k & 3, (k >> 2) & 3, k >> 4} * step;
                s.level = static_cast<uint8_t>(b.level);
                const auto [it, added] = at[b.level].emplace(s.at.key(), static_cast<uint32_t>(samples.size()));
                if (!added) continue;
                s.wanted = wantedAt(s.at, b.level);
                // the same place was measured for a larger brick: its light is known
                if (b.level < most)
                    if (const uint32_t o = find(b.level + 1, s.at); o != kNone && samples[o].lit && !samples[o].inWall && lengthSq(samples[o].moved) == 0.0f) {
                        s.lit = true;
                        s.light = samples[o].light;
                        s.noise = samples[o].noise;
                        s.lampNoise = samples[o].lampNoise;
                        if (answersEach) {
                            lamps.push_back(lamps[o]);
                            for (size_t a = 0; a < answersEach; ++a) answers.push_back(answers[o * answersEach + a]);
                        }
                    }
                if (!s.lit && answersEach) {
                    lamps.emplace_back();
                    answers.resize(answers.size() + answersEach);
                }
                if (s.wanted) fresh.push_back(static_cast<uint32_t>(samples.size()));
                samples.push_back(s);
            }
        }
    }
    void begin() {
        for (const ProbeBakeSettings::Point& p : settings.points) points.emplace_back(inGrid(p.position), std::max(p.range, 0.0f) / settings.spacing);
        const int32_t side = 1 << most;
        for (int32_t z = 0; z < static_cast<int32_t>(layout.bricks[2]); z += side)
            for (int32_t y = 0; y < static_cast<int32_t>(layout.bricks[1]); y += side)
                for (int32_t x = 0; x < static_cast<int32_t>(layout.bricks[0]); x += side) addLeaf({{x, y, z}, most});
        addSamples(0);
    }

    // ---------------------------------------------------------------- what the GPU found
    void takeDistances(const std::vector<uint32_t>& of, std::vector<DistanceResult>& results, bool again) {
        fitDistances(results);
        std::vector<uint32_t> off;
        std::vector<uint16_t> texels;
        std::vector<uint32_t> owners;
        for (size_t i = 0; i < results.size(); ++i) {
            Sample& s = samples[of[i]];
            const DistanceResult& r = results[i];
            const bool inWall = static_cast<float>(r.back) / 65535.0f > kInWall;
            if (again && inWall) {  // (through something thin that no ray met)
                s.moved = {};
                continue;
            }
            Vec3 met[kTexels];
            float distance[kTexels];
            placesMet(r, met, distance);
            if (!again) {
                s.inWall = inWall;
                s.free = r.free;  // (about the places in the grid)
                // (one inside a slab sees its other side, which may be nobody's business: onBothSides() tells)
                s.rough = s.level > 0 && !inWall && roughAround(met, distance);
                if (!inWall) {
                    s.moved = offSurfaces(met, distance);
                    if (lengthSq(s.moved) > 0.0f) off.push_back(of[i]);
                }
            }
            if (inWall || *std::min_element(std::begin(distance), std::end(distance)) > kReach * 0.97f) continue;
            owners.push_back(of[i]);
            for (const float near : r.nearness) texels.push_back(render::toHalf(near));
        }
        const std::scoped_lock lock(mutex);
        moved.insert(moved.end(), off.begin(), off.end());
        for (size_t i = 0; i < owners.size(); ++i) {
            uint32_t& map = samples[owners[i]].map;
            if (map == kNone) {
                map = static_cast<uint32_t>(maps.size() / kTexels);
                maps.resize(maps.size() + kTexels);
            }
            std::copy_n(texels.begin() + static_cast<std::ptrdiff_t>(i * kTexels), kTexels, maps.begin() + static_cast<std::ptrdiff_t>(size_t{map} * kTexels));
        }
    }
    void listDark() {
        rounds = 0;
        dark.clear();
        for (const uint32_t i : fresh) {
            Sample& s = samples[i];
            s.lit = s.lit && !s.inWall && lengthSq(s.moved) == 0.0f;
            if (s.lit || s.inWall) continue;
            dark.push_back(i);
            s.paths = s.lampNoise = 0.0f;  // (what it took over from a larger brick was measured elsewhere)
            for (size_t a = 0; a < answersEach; ++a) answers[i * answersEach + a] = {};
        }
    }
    Light lightOf(const TraceResult& r) const {
        Light l;
        l.l0 = r.light;
        for (int a = 0; a < 3; ++a) l.l1[a] = (r.along[0] * axes[a].x + r.along[1] * axes[a].y + r.along[2] * axes[a].z) * 2.0f;
        return l;
    }
    // One kind of light (0: the scene's own lamps, or all there is; then the distant sources) at the probes `traced`, a portion of
    // them, with `count` paths more than they had.
    void takeLight(size_t first, const std::vector<TraceResult>& results, size_t kind, uint32_t count) {
        const float now = static_cast<float>(count);
        for (size_t i = 0; i < results.size(); ++i) {
            const uint32_t at2 = traced[first + i];
            const TraceResult& r = results[i];
            const Light l = lightOf(r);
            if (kind == 0) {
                Sample& s = samples[at2];
                Light& to = answersEach ? lamps[at2] : s.light;
                const float k = now / (s.paths + now), rest = 1.0f - k;
                to.l0 = to.l0 * rest + l.l0 * k;
                for (int a = 0; a < 3; ++a) to.l1[a] = to.l1[a] * rest + l.l1[a] * k;
                s.lampNoise = std::hypot(s.lampNoise * rest, r.noise * k);
                s.paths += now;
                if (r.back > kDeepInside) s.inWall = true;
            } else {
                Answer& to = answers[at2 * answersEach + kind - 1];
                const float k = now / (to.paths + now), rest = 1.0f - k;
                const float l0[3] = {l.l0.x, l.l0.y, l.l0.z};
                for (int a = 0; a < 3; ++a) {
                    to.l0[a] = to.l0[a] * rest + l0[a] * k;
                    to.l1[a] = to.l1[a] * rest + luminance(l.l1[a]) * k;
                }
                to.noise = std::hypot(to.noise * rest, r.noise * k);
                to.paths += now;
            }
        }
    }
    // ---------------------------------------------------------------- which probes see each other
    // Neighbours of one level (at most one step apart each way). Asked from both: a surface may be met from one side only.
    bool sees(uint32_t a, uint32_t b) const {
        const Sample &p = samples[a], &q = samples[b];
        const int dx = (q.at.x - p.at.x) >> p.level, dy = (q.at.y - p.at.y) >> p.level, dz = (q.at.z - p.at.z) >> p.level;
        return ((p.free >> bitOf(dx, dy, dz)) & 1u) != 0 && ((q.free >> bitOf(-dx, -dy, -dz)) & 1u) != 0;
    }
    template <class F>
    void around(const Sample& s, F&& f) const {
        const int32_t step = 1 << s.level;
        for (int dz = -1; dz <= 1; ++dz)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    if (dx || dy || dz)
                        if (const uint32_t n = find(s.level, s.at + Place{dx, dy, dz} * step); n != kNone) f(n, dx, dy, dz);
    }
    // Every kind was traced: what the probes get of all of them today.
    void addLight(const std::vector<Vec3>& colors) {
        for (const uint32_t i : dark) {
            Sample& s = samples[i];
            s.lit = true;
            s.noise = s.lampNoise;
            if (answersEach) s.light = lamps[i];
            for (size_t k = 0; k < answersEach; ++k) {
                const Answer& a = answers[i * answersEach + k];
                const Vec3 c = colors[k], l0{a.l0[0] * c.x, a.l0[1] * c.y, a.l0[2] * c.z};
                const float whole = luminance({a.l0[0], a.l0[1], a.l0[2]});
                s.light.l0 = s.light.l0 + l0;
                for (int d = 0; d < 3 && whole > 0.0f; ++d) s.light.l1[d] = s.light.l1[d] + l0 * (a.l1[d] / whole);
                s.noise = std::hypot(s.noise, a.noise * luminance(c));
            }
        }
        double sum = 0.0;
        for (const uint32_t i : dark) sum += static_cast<double>(luminance(samples[i].light.l0));
        usualLight = dark.empty() ? 0.0f : static_cast<float>(sum / static_cast<double>(dark.size()));
    }
    std::vector<Vec3> colorsNow() const {
        std::vector<Vec3> colors;
        if (!answersEach) return colors;
        const render::DistantLight& day = settings.day;
        std::vector<float> weights;
        render::sunWeights(settings.suns, day.toSun, weights);
        colors = {day.up, day.horizon, day.down};
        for (const float k : weights) colors.push_back(day.sun * k);
        return colors;
    }
    // One kind of light at a probe, all of its numbers in the order of pack().
    struct Part {
        float* v[4] = {};  // three each; the lamps' L1 is in color, that of the others the luminance: v[1] only
        float noise = 0.0f;
        float bright() const { return luminance({v[0][0], v[0][1], v[0][2]}); }
    };
    Part part(uint32_t i, size_t kind) {
        Part p;
        if (kind == 0) {
            Light& l = answersEach ? lamps[i] : samples[i].light;
            p.v[0] = &l.l0.x;
            for (int a = 0; a < 3; ++a) p.v[a + 1] = &l.l1[a].x;
            p.noise = samples[i].lampNoise;
        } else {
            Answer& a = answers[i * answersEach + kind - 1];
            p.v[0] = a.l0;
            p.v[1] = a.l1;
            p.noise = a.noise;
        }
        return p;
    }
    // Calls f(another, how much it counts) for the probes around one that it sees and whose light is known; and for itself.
    template <class F>
    void company(uint32_t i, F&& f) const {
        f(i, 1.0f);
        around(samples[i], [&](uint32_t n, int dx, int dy, int dz) {
            if (samples[n].lit && !samples[n].inWall && sees(i, n)) f(n, 1.0f / static_cast<float>(dx * dx + dy * dy + dz * dz));
        });
    }
    // The probes whose light of a kind is still too uncertain: in dark places a few paths bring all of it, and neighbours come out
    // red, green and black. A probe that found none of them knows nothing of its error, so its neighbours are asked too. Its share
    // in the light of today counts, and four times less what it is by itself (another hour of the day). Down to a hundred thousandth
    // of what is usual: eyes and exposure get used to the dark.
    void findNoisy(bool again2) {
        const std::vector<Vec3> colors = colorsNow();
        again.assign(1 + answersEach, {});
        JobSystem::instance().parallelFor(again.size(), 1, [&](size_t begin2, size_t end, unsigned) {
            for (size_t kind = begin2; kind < end; ++kind) {
                const float strength = kind ? luminance(colors[kind - 1]) : 1.0f, least = usualLight * 1e-5f;
                for (const uint32_t i : dark) {
                    if (samples[i].inWall) continue;
                    float error = 0.0f, own = 0.0f, all = 0.0f, total = 0.0f, most2 = 0.0f;
                    company(i, [&](uint32_t n, float w) {
                        const Part p = part(n, kind);
                        error += p.noise * p.noise * w;
                        own += p.bright() * w;
                        most2 = std::max(most2, p.bright());
                        all += luminance(samples[n].light.l0) * w;
                        total += w;
                    });
                    // (where nobody found any light it may still be there: one path that brings a tenth of what is usual. A second round
                    // tells; places that are shut off get no more)
                    const float paths = kind ? answers[i * answersEach + kind - 1].paths : samples[i].paths;
                    const float unseen = most2 > 0.0f || !again2 ? 0.1f * usualLight / std::max(paths, 1.0f) : 0.0f;
                    const float off = std::max(std::sqrt(error / total) * strength, unseen);
                    const bool noisy = off > settings.noise * (all / total + least) || off > 4.0f * settings.noise * (own / total * strength + least);
                    if (noisy) again[kind].push_back(i);
                }
            }
        });
    }
    // What is still uncertain leans on the probes around it, the more its own error is of how much they really differ.
    void share() {
        std::vector<float> all;
        for (size_t kind = 0; kind <= answersEach; ++kind) {
            const size_t many = kind ? 6 : 12;
            all.assign(dark.size() * many, 0.0f);
            JobSystem::instance().parallelFor(dark.size(), 256, [&](size_t begin2, size_t end, unsigned) {
                for (size_t k = begin2; k < end; ++k) {
                    const uint32_t i = dark[k];
                    const Part own = part(i, kind);
                    float* to = &all[k * many];
                    for (size_t c = 0; c < many; ++c) to[c] = own.v[c / 3][c % 3];
                    if (samples[i].inWall) continue;
                    float mean[12] = {}, error = 0.0f, square = 0.0f, bright = 0.0f, total = 0.0f;
                    company(i, [&](uint32_t n, float w) {
                        const Part p = part(n, kind);
                        for (size_t c = 0; c < many; ++c) mean[c] += p.v[c / 3][c % 3] * w;
                        const float b = p.bright();
                        bright += b * w;
                        square += b * b * w;
                        error += p.noise * p.noise * w;
                        total += w;
                    });
                    bright /= total;
                    error = std::max(error / total, own.noise * own.noise);
                    if (!(error > 4e-4f * bright * bright)) continue;  // (2 %)
                    const float apart = std::max(square / total - bright * bright - error, 0.0f), lean = error / (error + apart);
                    for (size_t c = 0; c < many; ++c) to[c] += (mean[c] / total - to[c]) * lean;
                }
            });
            for (size_t k = 0; k < dark.size(); ++k) {
                const Part own = part(dark[k], kind);
                for (size_t c = 0; c < many; ++c) own.v[c / 3][c % 3] = all[k * many + c];
            }
        }
    }
    // Every kind of light was traced once more. `refine`: is it enough, or who needs more?
    bool refine = false;
    uint32_t rounds = 0;
    void endRound() {
        addLight(colorsNow());
        again.clear();
        if (refine) findNoisy(rounds > 0);
        ++rounds;
        if (std::any_of(again.begin(), again.end(), [](const auto& list) { return !list.empty(); })) return;
        again.clear();
        share();
        addLight(colorsNow());
    }

    // The probes around one inside a wall: true when they fall into groups that do not see each other, so on both sides of it.
    bool onBothSides(const Sample& s) const {
        uint32_t found[26];
        int offsets[26][3], count = 0, group[26];
        around(s, [&](uint32_t n, int dx, int dy, int dz) {
            if (!samples[n].wanted || samples[n].inWall) return;
            found[count] = n;
            offsets[count][0] = dx;
            offsets[count][1] = dy;
            offsets[count][2] = dz;
            group[count] = count;
            ++count;
        });
        int groups = count;
        for (int a = 0; a < count; ++a)
            for (int b = a + 1; b < count; ++b) {
                if (group[a] == group[b]) continue;
                if (std::max({std::abs(offsets[a][0] - offsets[b][0]), std::abs(offsets[a][1] - offsets[b][1]), std::abs(offsets[a][2] - offsets[b][2])}) > 1) continue;
                if (!sees(found[a], found[b])) continue;
                const int from = group[b], to = group[a];
                for (int c = 0; c < count; ++c)
                    if (group[c] == from) group[c] = to;
                --groups;
            }
        return groups > 1;
    }
    std::vector<uint8_t> between;  // per sample inside a wall: what is around it is not one place, so what it took over from there is nobody's
    std::vector<float> levels;     // per sample 1 + answersEach: how bright each kind of light is there
    std::vector<float> usual;      // the same over all of them
    // The probes around one inside something are not alike: the sunlit side of a pillar and its shaded one see each other past it,
    // and have different light for all that.
    bool betweenLights(uint32_t i) const {
        const size_t kinds = usual.size();
        for (size_t k = 0; k < kinds; ++k) {
            float least = 1e30f, most2 = 0.0f;
            around(samples[i], [&](uint32_t n, int, int, int) {
                if (!samples[n].wanted || samples[n].inWall) return;
                least = std::min(least, levels[n * kinds + k]);
                most2 = std::max(most2, levels[n * kinds + k]);
            });
            if (most2 - least > 0.75f * most2 + 0.05f * usual[k]) return true;
        }
        return false;
    }
    bool guardedCell(uint32_t level, Place lo) const {
        uint32_t seen[8];
        int count = 0;
        for (int i = 0; i < 8; ++i) {
            const uint32_t n = find(level, lo + Place{i & 1, (i >> 1) & 1, i >> 2} * (1 << level));
            if (n == kNone || !samples[n].wanted) return true;  // what lies there is not known
            if (samples[n].inWall) {
                if (between[n]) return true;
                continue;
            }
            for (int b = 0; b < count; ++b)
                if (!sees(seen[b], n)) return true;
            seen[count++] = n;
        }
        return false;
    }

    // ---------------------------------------------------------------- closer probes where they are needed
    bool tooCoarse(const Leaf& b, float usual) const {
        uint32_t s[64];
        uint32_t wantedOnes = 0;
        for (int32_t k = 0; k < 64; ++k) {
            s[k] = find(b.level, b.at * 3 + Place{k & 3, (k >> 2) & 3, k >> 4} * (1 << b.level));
            const Sample& p = samples[s[k]];
            wantedOnes += p.wanted;
            if (p.wanted && p.rough) return true;
        }
        if (wantedOnes < 64) return true;  // (the edge of what was asked for)
        for (int32_t k = 0; k < 64; ++k) {
            const Sample& p = samples[s[k]];
            if (p.inWall) {
                if (onBothSides(p)) return true;
                continue;
            }
            const int32_t c[3] = {k & 3, (k >> 2) & 3, k >> 4}, stride[3] = {1, 4, 16};
            for (int a = 0; a < 3; ++a) {
                if (c[a] == 3) continue;
                const uint32_t n1 = s[k + stride[a]];
                const Sample& q = samples[n1];
                if (q.inWall) continue;
                if (!sees(s[k], n1)) return true;  // something thin between two places in the air
                if (c[a] == 2) continue;
                const uint32_t n2 = s[k + 2 * stride[a]];
                const Sample& r = samples[n2];
                if (r.inWall || !sees(n1, n2)) continue;
                // What reading between probes is off by: an eighth of how much the light bends from one to the next.
                const auto bend = [](Vec3 x, Vec3 y, Vec3 z) { return std::abs(luminance(x) - 2.0f * luminance(y) + luminance(z)) * 0.125f; };
                float off = bend(p.light.l0, q.light.l0, r.light.l0);
                for (int l = 0; l < 3; ++l) off = std::max(off, 0.5f * bend(p.light.l1[l], q.light.l1[l], r.light.l1[l]));
                const float here = std::max({luminance(p.light.l0), luminance(q.light.l0), luminance(r.light.l0)});
                if (off > settings.tolerance * (here + usual * 0.05f) + std::max({p.noise, q.noise, r.noise})) return true;
            }
        }
        return false;
    }
    // Divides the bricks that need it and those that would stand beside one of a quarter their size: `fresh` is what is new.
    void choose() {
        fresh.clear();
        moved.clear();
        if (most == 0) return;
        double sum = 0.0;
        size_t lit = 0;
        for (const Sample& s : samples)
            if (s.lit && !s.inWall) sum += static_cast<double>(luminance(s.light.l0)), ++lit;
        const float usual = lit ? static_cast<float>(sum / static_cast<double>(lit)) : 0.0f;
        std::vector<uint8_t> divide(leaves.size(), 0);
        JobSystem::instance().parallelFor(leaves.size(), 32, [&](size_t begin2, size_t end, unsigned) {
            for (size_t i = begin2; i < end; ++i) divide[i] = leaves[i].level > 0 && tooCoarse(leaves[i], usual);
        });
        std::vector<Leaf> next;
        bool any = std::find(divide.begin(), divide.end(), 1) != divide.end();
        if (!any) return;
        while (any) {
            next.clear();
            for (size_t i = 0; i < leaves.size(); ++i) {
                const Leaf b = leaves[i];
                if (!divide[i]) {
                    next.push_back(b);
                    continue;
                }
                const int32_t half = 1 << (b.level - 1);
                for (int c = 0; c < 8; ++c) next.push_back({b.at + Place{c & 1, (c >> 1) & 1, c >> 2} * half, b.level - 1});
            }
            leaves.clear();
            for (Places& p : leafAt) p.clear();
            for (const Leaf& b : next) addLeaf(b);
            // neighbours differ by one level at most: the light goes over into coarser probes step by step
            divide.assign(leaves.size(), 0);
            any = false;
            for (const Leaf& b : leaves) {
                const int32_t size = 1 << b.level;
                for (int n = 0; n < 27; ++n) {
                    const uint32_t o = n == 13 ? kNone : leafOver(b.at + Place{n % 3 - 1, n / 3 % 3 - 1, n / 9 - 1} * size);
                    if (o != kNone && leaves[o].level > b.level + 1) divide[o] = 1, any = true;
                }
            }
        }
        addSamples(0);  // (only places that have no probe of that level yet)
    }

    // ---------------------------------------------------------------- packing
    void pack();
};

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

uint32_t widestLevel(float spacing, float widest) {
    uint32_t level = 0;
    while (level < kMostLevel && spacing * static_cast<float>(2u << level) <= widest * 1.001f) ++level;
    return level;
}

void ProbeBake::Work::pack() {
    const size_t kLight = 12, day = answersEach ? 12 + answersEach * 6 : 0, each = kLight + day;
    // Everything a probe holds in one row: the light, that of the lamps, the answers to distant light.
    std::vector<float> values(samples.size() * each, 0.0f);
    const auto put = [](float* to, const Light& l) {
        const float v[12] = {l.l0.x, l.l0.y, l.l0.z, l.l1[0].x, l.l1[0].y, l.l1[0].z, l.l1[1].x, l.l1[1].y, l.l1[1].z, l.l1[2].x, l.l1[2].y, l.l1[2].z};
        std::copy(v, v + 12, to);
    };
    std::vector<uint8_t> known(samples.size(), 0);
    between.assign(samples.size(), 0);
    std::vector<uint32_t> inside;
    // (probes of bricks that were divided: only what the bricks that are left stand on counts)
    std::vector<uint8_t> used(samples.size(), 0);
    for (const Leaf& b : leaves)
        for (int32_t k = 0; k < 64; ++k) used[find(b.level, b.at * 3 + Place{k & 3, (k >> 2) & 3, k >> 4} * (1 << b.level))] = 1;
    for (uint32_t i = 0; i < samples.size(); ++i) {
        const Sample& s = samples[i];
        known[i] = s.wanted && !s.inWall;
        if (known[i]) {
            put(&values[i * each], s.light);
            if (day) {
                put(&values[i * each + 12], lamps[i]);
                for (size_t a = 0; a < answersEach; ++a) {
                    const Answer& r = answers[i * answersEach + a];
                    std::copy(r.l0, r.l0 + 3, &values[i * each + 24 + a * 6]);
                    std::copy(r.l1, r.l1 + 3, &values[i * each + 24 + a * 6 + 3]);
                }
            }
        } else if (s.wanted && used[i]) inside.push_back(i);
        if (used[i]) stats.probes += s.wanted, stats.inWalls += s.wanted && s.inWall;
        if (s.wanted && !s.inWall && luminance(s.light.l0) > 1e-4f) stats.noise = std::max(stats.noise, s.noise / luminance(s.light.l0));
    }
    // Probes inside walls: do their neighbours stand on both sides? Then the light of the nearest ones around them, ring by
    // ring (three rings: filtering never reads farther from a place in the air).
    for (const uint32_t i : inside) between[i] = onBothSides(samples[i]);
    for (int ring = 0; ring < 3 && !inside.empty(); ++ring) {
        std::vector<uint32_t> found, left;
        for (const uint32_t i : inside) {
            float total = 0.0f;
            float* to = &values[i * each];
            around(samples[i], [&](uint32_t n, int dx, int dy, int dz) {
                if (!known[n]) return;
                const float w = 1.0f / static_cast<float>(dx * dx + dy * dy + dz * dz);
                for (size_t k = 0; k < each; ++k) to[k] += values[n * each + k] * w;
                total += w;
            });
            if (total > 0.0f)
                for (size_t k = 0; k < each; ++k) to[k] /= total;
            (total > 0.0f ? found : left).push_back(i);
        }
        for (const uint32_t i : found) known[i] = 1;  // (after the ring: the order of the probes does not matter)
        inside = std::move(left);
    }
    const size_t kinds = 1 + answersEach;
    levels.resize(samples.size() * kinds);
    usual.assign(kinds, 0.0f);
    size_t lit = 0;
    for (size_t i = 0; i < samples.size(); ++i) {
        const float* v = &values[i * each];
        for (size_t k = 0; k < kinds; ++k) {
            const float* c = k > 0 ? v + 24 + (k - 1) * 6 : answersEach ? v + 12 : v;
            levels[i * kinds + k] = luminance({c[0], c[1], c[2]});
        }
        if (!known[i] || samples[i].inWall) continue;
        ++lit;
        for (size_t k = 0; k < kinds; ++k) usual[k] += levels[i * kinds + k];
    }
    for (float& u : usual) u /= static_cast<float>(std::max<size_t>(lit, 1));
    for (uint32_t i = 0; i < samples.size(); ++i)
        if (used[i] && samples[i].wanted && samples[i].inWall && !between[i]) between[i] = betweenLights(i);
    // Where a brick stands beside a coarser one, their light must be the same on the side they share: the closer probes there
    // take what is read between the others. From the coarsest down, so that a corner of three sizes agrees too.
    if (most > 0) {
        std::vector<uint32_t> byLevel[kMostLevel + 1];
        for (uint32_t i = 0; i < samples.size(); ++i)
            if (used[i]) byLevel[samples[i].level].push_back(i);
        for (uint32_t level = most; level-- > 0;)
            for (const uint32_t i : byLevel[level]) {
                const Place p = samples[i].at;
                const int32_t size = 3 << level;
                if (p.x % size && p.y % size && p.z % size) continue;  // inside its brick
                uint32_t coarse = kNone;
                for (int o = 0; o < 8; ++o) {
                    const auto brick = [](int32_t v, int back) { return v - back < 0 ? -1 : (v - back) / 3; };
                    const uint32_t l = leafOver({brick(p.x, o & 1), brick(p.y, (o >> 1) & 1), brick(p.z, o >> 2)});
                    if (l != kNone && leaves[l].level > level && (coarse == kNone || leaves[l].level > leaves[coarse].level)) coarse = l;
                }
                if (coarse == kNone) continue;
                const Leaf& b = leaves[coarse];
                const int32_t step = 1 << b.level;
                const Place in = p + b.at * -3;
                const Place cell{std::min(in.x / step, 2), std::min(in.y / step, 2), std::min(in.z / step, 2)};
                if (guardedCell(b.level, b.at * 3 + cell * step)) continue;
                const float f[3] = {static_cast<float>(in.x - cell.x * step) / static_cast<float>(step), static_cast<float>(in.y - cell.y * step) / static_cast<float>(step),
                                    static_cast<float>(in.z - cell.z * step) / static_cast<float>(step)};
                std::vector<float> sum(each, 0.0f);
                for (int c = 0; c < 8; ++c) {
                    const float w = (c & 1 ? f[0] : 1 - f[0]) * ((c >> 1) & 1 ? f[1] : 1 - f[1]) * (c >> 2 ? f[2] : 1 - f[2]);
                    if (w <= 0.0f) continue;
                    const uint32_t n = find(b.level, b.at * 3 + (cell + Place{c & 1, (c >> 1) & 1, c >> 2}) * step);
                    for (size_t k = 0; k < each; ++k) sum[k] += values[n * each + k] * w;
                }
                std::copy(sum.begin(), sum.end(), values.begin() + static_cast<std::ptrdiff_t>(i * each));
            }
    }

    grid = std::make_shared<ProbeGrid>();
    grid->spacing = settings.spacing;
    grid->bricksX = layout.bricks[0];
    grid->bricksY = layout.bricks[1];
    grid->bricksZ = layout.bricks[2];
    grid->tileBricks = tileBricks;
    if (answersEach)
        for (const Vec3 s : settings.suns) grid->suns.push_back(normalize(Vec3{dot(s, axes[0]), dot(s, axes[1]), dot(s, axes[2])}));
    grid->tiles.resize(grid->tileCount());
    const auto side = static_cast<int32_t>(tileBricks);
    std::vector<std::vector<Leaf>> ofTile(grid->tiles.size());
    for (const Leaf& b : leaves)
        ofTile[static_cast<size_t>(b.at.x / side) + size_t{grid->tilesX()} * (static_cast<size_t>(b.at.y / side) + size_t{grid->tilesY()} * static_cast<size_t>(b.at.z / side))].push_back(b);
    std::vector<uint32_t> mapOf(samples.size(), kNone), mapIn(samples.size(), kNone);  // per probe: its map in the tile it was last asked for
    for (size_t t = 0; t < ofTile.size(); ++t) {
        std::sort(ofTile[t].begin(), ofTile[t].end(), [](const Leaf& a, const Leaf& b) { return std::tie(a.at.z, a.at.y, a.at.x) < std::tie(b.at.z, b.at.y, b.at.x); });
        auto tile = std::make_shared<ProbeTile>();
        std::vector<uint32_t> ids;  // 64 per brick
        for (const Leaf& b : ofTile[t]) {
            const Place o = b.at * 3;
            const int32_t step = 1 << b.level;
            uint32_t s[64];
            bool any = false;
            for (int32_t k = 0; k < 64; ++k) {
                s[k] = find(b.level, o + Place{k & 3, (k >> 2) & 3, k >> 4} * step);
                any |= samples[s[k]].wanted && !samples[s[k]].inWall;
            }
            if (!any) continue;
            ProbeTile::Brick brick{static_cast<uint32_t>(b.at.x % side), static_cast<uint32_t>(b.at.y % side), static_cast<uint32_t>(b.at.z % side), b.level, 0, ProbeTile::kNone};
            for (int32_t c = 0; c < 27; ++c)  // (nothing but wall: nobody looks there)
                if (guardedCell(b.level, o + Place{c % 3, c / 3 % 3, c / 9} * step)) brick.guarded |= 1u << c, ++stats.guardedCells;
            if (brick.guarded) {
                brick.probes = static_cast<uint32_t>(tile->corners.size() / ProbeTile::kBrickProbes);
                for (uint32_t k = 0; k < 64; ++k) {
                    const Sample& p = samples[s[k]];
                    uint32_t map = !p.wanted ? ProbeTile::kUnknown : !p.inWall ? 0 : between[s[k]] ? ProbeTile::kInWall : ProbeTile::kOpen;
                    if (map == 0) {
                        // (only what a guarded cell asks for)
                        const uint32_t x = k & 3, y = (k >> 2) & 3, z = k >> 4;
                        bool asked = false;
                        for (uint32_t c = 0; c < 8 && !asked; ++c) {
                            const uint32_t cx = x - (c & 1), cy = y - ((c >> 1) & 1), cz = z - (c >> 2);
                            asked = cx < 3 && cy < 3 && cz < 3 && ((brick.guarded >> (cx + 3 * cy + 9 * cz)) & 1u);
                        }
                        if (!asked || p.map == kNone) map = ProbeTile::kOpen;  // (nothing is near it: it sees everything)
                        else if (mapIn[s[k]] == t) map = mapOf[s[k]];
                        else {
                            mapIn[s[k]] = static_cast<uint32_t>(t);
                            map = mapOf[s[k]] = static_cast<uint32_t>(tile->visibility.size() / ProbeTile::kMapTexels);
                            const auto from = maps.begin() + static_cast<std::ptrdiff_t>(size_t{p.map} * kTexels);
                            tile->visibility.insert(tile->visibility.end(), from, from + kTexels);
                        }
                    }
                    tile->corners.push_back({map, map < ProbeTile::kOpen ? p.moved : Vec3{}});
                }
            }
            ++stats.levels[b.level];
            tile->bricks.push_back(brick);
            ids.insert(ids.end(), s, s + 64);
        }
        if (tile->bricks.empty()) continue;
        stats.bricks += static_cast<uint32_t>(tile->bricks.size());
        float brightest = 0.0f;
        for (const uint32_t i : ids)
            for (size_t k = 0; k < (day ? 24u : 12u); ++k) brightest = std::max(brightest, std::abs(values[i * each + k]));
        tile->scale = brightest > 30000.0f ? brightest / 30000.0f : 1.0f;
        const float over = 1.0f / tile->scale;
        const auto store = [&](std::vector<uint16_t>& to, size_t from) {
            to.resize(tile->bricks.size() * ProbeTile::kLightValues);
            for (size_t n = 0; n < ids.size(); ++n)
                for (size_t k = 0; k < 12; ++k) to[n / 64 * ProbeTile::kLightValues + (k / 4 * 64 + n % 64) * 4 + k % 4] = render::toHalf(values[ids[n] * each + from + k] * over);
        };
        store(tile->light, 0);
        if (day) {
            store(tile->lamps, 12);
            tile->response.resize(tile->bricks.size() * answersEach * ProbeTile::kResponseBytes);
            tile->responseScale.resize(tile->bricks.size() * answersEach);
            for (size_t n = 0; n < tile->responseScale.size(); ++n) {
                const size_t b = n / answersEach, from = 24 + n % answersEach * 6;
                float& most2 = tile->responseScale[n];
                for (size_t k = 0; k < 64; ++k)
                    for (size_t c = 0; c < 3; ++c) most2 = std::max(most2, values[ids[b * 64 + k] * each + from + c]);
                for (size_t k = 0; k < 64; ++k) {
                    const float* v = &values[ids[b * 64 + k] * each + from];
                    uint8_t* to = &tile->response[n * ProbeTile::kResponseBytes + k * 7];
                    const float over2 = most2 > 0.0f ? 1.0f / most2 : 0.0f;
                    render::packShare({v[0] * over2, v[1] * over2, v[2] * over2}, to);
                    const float whole = luminance({v[0], v[1], v[2]});
                    for (size_t a = 0; a < 3; ++a)
                        to[4 + a] = static_cast<uint8_t>(128.5f + std::clamp(whole > 1e-12f ? v[3 + a] / whole : 0.0f, -2.0f, 2.0f) * 63.5f);
                }
            }
        }
        tile->index(tileBricks);
        grid->tiles[t] = std::move(tile);
    }
}

std::shared_ptr<ProbeGrid> packProbes(const ProbeLayout& layout, float spacing, const std::vector<ProbeBake::Probe>& probes, ProbeBake::Stats* stats) {
    ProbeBake::Work w;
    w.settings.spacing = spacing;
    w.layout = layout;
    w.axes[0] = {1, 0, 0};
    w.axes[1] = {0, 1, 0};
    w.axes[2] = {0, 0, 1};
    w.begin();
    const size_t nx = layout.bricks[0] * size_t{3} + 1, ny = layout.bricks[1] * size_t{3} + 1;
    for (Sample& s : w.samples) {
        const ProbeBake::Probe& p = probes[static_cast<size_t>(s.at.x) + nx * (static_cast<size_t>(s.at.y) + ny * static_cast<size_t>(s.at.z))];
        s.wanted = p.wanted;
        s.inWall = p.inWall;
        s.free = p.around.free;
        s.moved = p.moved;
        s.light = p;
        s.lit = true;
        s.map = static_cast<uint32_t>(w.maps.size() / kTexels);
        for (const float near : p.around.nearness) w.maps.push_back(render::toHalf(near));
    }
    w.pack();
    if (stats) *stats = w.stats;
    return w.grid;
}

// ================================================================================ ProbeBake

ProbeBake::ProbeBake(PathTracer& tracer, DistanceTracer& distances, std::shared_ptr<RayScene> scene, const ProbeBakeSettings& settings)
    : tracer_(tracer), distances_(distances), scene_(std::move(scene)), work_(std::make_shared<Work>()) {
    work_->settings = settings;
}
ProbeBake::~ProbeBake() = default;  // (what other threads still do holds on to the work)

std::unique_ptr<ProbeBake> ProbeBake::create(PathTracer& tracer, DistanceTracer& distances, std::shared_ptr<RayScene> scene, const ProbeBakeSettings& settings,
                                             std::string* error) {
    const auto no = [&](const char* why) {
        if (error) *error = why;
        return nullptr;
    };
    if (!scene) return no("no scene");
    if (!(settings.spacing > 0.0f) || !std::isfinite(settings.spacing) || !std::isfinite(lengthSq(settings.size))) return no("the spacing of the probes must be more than 0");
    std::unique_ptr<ProbeBake> bake(new ProbeBake(tracer, distances, std::move(scene), settings));
    Work& w = *bake->work_;
    w.layout = probeLayout(settings.size, settings.spacing);
    w.most = widestLevel(settings.spacing, settings.widest);
    w.tileBricks = std::max(std::bit_ceil(std::clamp(settings.tileBricks, 1u, ProbeGrid::kMostTileBricks)), 1u << w.most);
    if (settings.followDay) w.answersEach = 3 + settings.suns.size();
    const ProbeLayout& l = w.layout;
    // (the renderer counts tiles in floats; the memory of a bake: about 500 bytes a probe)
    const uint64_t coarse = uint64_t{(l.bricks[0] >> w.most) + 1} * ((l.bricks[1] >> w.most) + 1) * ((l.bricks[2] >> w.most) + 1);
    const uint64_t tiles = uint64_t{l.bricks[0] / w.tileBricks + 1} * (l.bricks[1] / w.tileBricks + 1) * (l.bricks[2] / w.tileBricks + 1);
    if (std::max({l.bricks[0], l.bricks[1], l.bricks[2]}) > (1u << 19) || tiles > (1u << 22) || (settings.everywhere && coarse > (1u << 23)))
        return no("too many probes for one volume: a wider spacing, or several volumes");
    for (int a = 0; a < 3; ++a) w.axes[a] = rotate(settings.rotation, Vec3{a == 0 ? 1.0f : 0.0f, a == 1 ? 1.0f : 0.0f, a == 2 ? 1.0f : 0.0f});
    bake->background([](Work& work) { work.begin(); });
    return bake;
}

void ProbeBake::background(void (*piece)(Work&)) {
    ++work_->busy;
    JobSystem::instance().run([work = work_, piece] {
        piece(*work);
        --work->busy;
    }, JobSystem::Priority::Background);
}

bool ProbeBake::fail(std::string why) {
    error_ = std::move(why);
    stage_ = Stage::Done;
    distanceJob_.reset();
    lightJob_.reset();
    return true;
}

float ProbeBake::progress() const { return stage_ == Stage::Done ? 1.0f : progress_; }

// The next portion of `places`: their distances. False: none are left (or `why`).
bool ProbeBake::startDistances(std::string* why) {
    const std::vector<uint32_t>& of = stage_ == Stage::Distances ? work_->fresh : work_->moved;
    running_ = std::min(kDistancePortion, of.size() - next_);
    if (running_ == 0) return false;
    std::vector<DistancePlace> places;
    places.reserve(running_);
    for (size_t i = 0; i < running_; ++i) {
        const Sample& s = work_->samples[of[next_ + i]];
        places.push_back({work_->positionOf(s), work_->settings.spacing * static_cast<float>(1u << s.level)});
    }
    DistanceSettings s;
    std::copy(work_->axes, work_->axes + 3, s.axes);
    s.reach = kReach;
    s.portionMs = work_->settings.portionMs;
    s.pace = work_->settings.pace;
    distanceJob_ = distances_.createJob(scene_, places, s, why);
    return distanceJob_ != nullptr;
}

// All kinds of light at every probe, then more paths for those where it is still noisy: four times as many in all, 16 times, ...
void ProbeBake::beginLight() {
    next_ = pass_ = 0;
    times_ = 1;
    done_ = 0;
    ending_ = false;
    work_->traced = work_->dark;
}

// The next portion of this round. False: there is none (or `why`).
bool ProbeBake::startLight(std::string* why) {
    Work& w = *work_;
    while (next_ >= w.traced.size()) {
        if (pass_ >= w.answersEach) return false;
        ++pass_;
        next_ = 0;
        if (done_ > 0) w.traced = std::move(w.again[pass_]);
    }
    running_ = std::min(kLightPortion, w.traced.size() - next_);
    std::vector<Receiver> receivers;
    receivers.reserve(running_);
    for (size_t i = 0; i < running_; ++i) {
        const Sample& s = w.samples[w.traced[next_ + i]];
        receivers.push_back({w.positionOf(s), Receiver::Kind::Probe, {0, 1, 0}, w.seedOf(s)});
    }
    TraceSettings s;
    s.samples = std::max(pass_ == 0 ? w.settings.samples : w.settings.daySamples, 1u) * times_;
    s.bounces = std::max(w.settings.bounces, 1u);
    s.portionMs = w.settings.portionMs;
    s.pace = w.settings.pace;
    s.seed = static_cast<uint32_t>(pass_) + 0x10000u * times_;
    count_ = s.samples;
    if (w.answersEach) {
        RaySky sky;
        const Vec3 one{1, 1, 1};
        if (pass_ == 1) sky.up = one;
        if (pass_ == 2) sky.horizon = one;
        if (pass_ == 3) sky.down = one;
        s.sky = sky;
        if (pass_ > 0) {
            s.glow = false;
            s.lights.emplace();
            if (pass_ > 3)
                s.lights->push_back({.type = RayLight::Type::Directional, .direction = normalize(w.settings.suns[pass_ - 4]) * -1.0f, .color = one, .size = 0.005f, .direct = false});
        }
    }
    lightJob_ = tracer_.createJob(scene_, receivers, s, why);
    return lightJob_ != nullptr;
}

bool ProbeBake::update() {
    if (stage_ == Stage::Done) return true;
    Work& w = *work_;
    std::string why;
    // What the GPU has done goes to other threads; it gets the next portion meanwhile.
    if (distanceJob_) {
        if (!distanceJob_->update()) return false;
        const std::vector<uint32_t>& of = stage_ == Stage::Distances ? w.fresh : w.moved;
        const auto begin = of.begin() + static_cast<std::ptrdiff_t>(next_);
        ++w.busy;
        JobSystem::instance().run([work = work_, again = stage_ == Stage::MovedDistances, places = std::vector<uint32_t>(begin, begin + static_cast<std::ptrdiff_t>(running_)),
                                   results = distanceJob_->sums()]() mutable {
            work->takeDistances(places, results, again);
            --work->busy;
        }, JobSystem::Priority::Background);
        distanceJob_.reset();
        next_ += running_;
        if (stage_ == Stage::MovedDistances || next_ < of.size()) {
            if (startDistances(&why)) return false;
            if (!why.empty()) return fail(why);
        }
    }
    if (lightJob_) {
        if (!lightJob_->update()) return false;
        w.takeLight(next_, lightJob_->results(), pass_, count_);
        lightJob_.reset();
        next_ += running_;
        progress_ += (0.97f - progress_) * 0.5f * static_cast<float>(running_) / static_cast<float>(std::max<size_t>(w.traced.size() * (1 + w.answersEach), 1));
        if (startLight(&why)) return false;
        if (!why.empty()) return fail(why);
    }
    if (w.busy.load() > 0) return false;
    // A stage is through.
    switch (stage_) {
        case Stage::Choosing:
            if (w.fresh.empty()) {
                stage_ = Stage::Packing;
                background([](Work& work) { work.pack(); });
                return false;
            }
            [[fallthrough]];
        case Stage::Preparing:
            stage_ = Stage::Distances;
            next_ = 0;
            if (startDistances(&why)) return false;
            if (!why.empty()) return fail(why);
            [[fallthrough]];
        case Stage::Distances:
            stage_ = Stage::MovedDistances;
            next_ = 0;
            if (startDistances(&why)) return false;
            if (!why.empty()) return fail(why);
            [[fallthrough]];
        case Stage::MovedDistances:
            stage_ = Stage::Light;
            w.listDark();
            beginLight();
            if (startLight(&why)) return false;
            if (!why.empty()) return fail(why);
            [[fallthrough]];
        case Stage::Light:
            if (!ending_) {
                ending_ = true;
                done_ += times_;
                const uint32_t most = std::max(w.settings.mostTimes, 1u);
                times_ = std::min(done_ * 3, most - std::min(done_, most));
                w.refine = times_ > 0;
                background([](Work& work) { work.endRound(); });
                return false;
            }
            ending_ = false;
            if (!w.again.empty()) {
                next_ = pass_ = 0;
                w.traced = std::move(w.again[0]);
                if (startLight(&why)) return false;
                return fail(why);
            }
            stage_ = Stage::Choosing;
            background([](Work& work) { work.choose(); });
            return false;
        case Stage::Packing:
            grid_ = std::move(w.grid);
            stats_ = w.stats;
            stage_ = Stage::Done;
            return true;
        case Stage::Done: break;
    }
    return true;
}

void ProbeBake::finish() {
    while (!update()) {
        if (distanceJob_) distanceJob_->finish();
        else if (lightJob_) lightJob_->finish();
        else
            while (work_->busy.load() > 0) std::this_thread::yield();
    }
}

}  // namespace me::lightprobes
