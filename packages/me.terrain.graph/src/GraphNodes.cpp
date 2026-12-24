#include "GraphNodes.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "GraphEvaluator.h"
#include "me/core/PortableMath.h"
#include "me/terrain/TerrainErosion.h"

namespace me::terraingraph {

// ================================================================================ basics

void Region::merge(const Region& r) {
    if (r.empty()) return;
    if (empty()) {
        *this = r;
        return;
    }
    x0 = std::min(x0, r.x0);
    z0 = std::min(z0, r.z0);
    x1 = std::max(x1, r.x1);
    z1 = std::max(z1, r.z1);
}

void Field::allocate(const Region& r, float fill) {
    region = r;
    values.assign(static_cast<size_t>(std::max(r.width(), 0)) * static_cast<size_t>(std::max(r.height(), 0)), fill);
}

float Field::get(int i, int j) const {
    if (values.empty()) return 0.0f;
    i = std::clamp(i, region.x0, region.x1 - 1);
    j = std::clamp(j, region.z0, region.z1 - 1);
    return values[static_cast<size_t>(j - region.z0) * static_cast<size_t>(region.width()) + static_cast<size_t>(i - region.x0)];
}

float Field::sample(double fi, double fj) const {
    const double fx = std::floor(fi), fz = std::floor(fj);
    const int i = static_cast<int>(fx), j = static_cast<int>(fz);
    const float tx = static_cast<float>(fi - fx), tz = static_cast<float>(fj - fz);
    const float a = get(i, j), b = get(i + 1, j), c = get(i, j + 1), d = get(i + 1, j + 1);
    const float top = a + (b - a) * tx, bottom = c + (d - c) * tx;
    return top + (bottom - top) * tz;
}

std::string EvalContext::text(const char* name) const {
    auto it = node.texts.find(name);
    if (it != node.texts.end()) return it->second;
    for (const ParamDef& p : def.params)
        if (p.name == name) return p.text;
    return {};
}

float EvalContext::in(size_t i, int x, int z) const {
    if (i < inputs.size() && inputs[i]) return inputs[i]->get(x, z);
    return i < def.inputs.size() ? graph.value(node, def.inputs[i].name) : 0.0f;
}

uint32_t hashSeed(uint32_t a, uint32_t b) {
    uint32_t h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u + (a << 6) + (a >> 2));
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    h *= 0xC2B2AE35u;
    return h ^ (h >> 16);
}

uint32_t EvalContext::nodeSeed(uint32_t salt) const {
    return hashSeed(hashSeed(hashSeed(seed, node.id), static_cast<uint32_t>(static_cast<int32_t>(value("Seed")))), salt);
}

void EvalContext::rows(const std::function<void(int z)>& fn) const { rows(region, fn); }

void EvalContext::rows(const Region& r, const std::function<void(int z)>& fn) const {
    pool.parallelFor(r.height(), [&](int k) { fn(r.z0 + k); });
}

// ================================================================================ library

NodeLibrary& NodeLibrary::instance() {
    static NodeLibrary library = [] {
        NodeLibrary l;
        registerBuiltinNodes(l);
        return l;
    }();
    return library;
}

void NodeLibrary::add(NodeDef def) {
    remove(def.id);
    defs_.push_back(std::move(def));
}

void NodeLibrary::remove(std::string_view id) {
    defs_.erase(std::remove_if(defs_.begin(), defs_.end(), [&](const NodeDef& d) { return d.id == id; }), defs_.end());
}

const NodeDef* NodeLibrary::find(std::string_view id) const {
    for (const NodeDef& d : defs_)
        if (d.id == id) return &d;
    return nullptr;
}

// ================================================================================ noise

namespace {

uint32_t hash2(int32_t x, int32_t z, uint32_t seed) {
    uint32_t h = static_cast<uint32_t>(x) * 0x8DA6B343u ^ static_cast<uint32_t>(z) * 0xD8163841u ^ seed * 0xCB1AB31Fu;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    return h ^ (h >> 15);
}

float unit(uint32_t h) { return static_cast<float>(h & 0xFFFFFFu) / 16777216.0f; }  // 0..1

// 8 unit gradients (no trigonometry: the same on every platform)
constexpr float kDiag = 0.70710678f;
constexpr float kGradX[8] = {1, -1, 0, 0, kDiag, -kDiag, kDiag, -kDiag};
constexpr float kGradZ[8] = {0, 0, 1, -1, kDiag, kDiag, -kDiag, -kDiag};

float gradDot(uint32_t h, float x, float z) { return kGradX[h & 7u] * x + kGradZ[h & 7u] * z; }

}  // namespace

float perlinNoise(double x, double z, uint32_t seed) {
    const double fx = std::floor(x), fz = std::floor(z);
    const int32_t ix = static_cast<int32_t>(fx), iz = static_cast<int32_t>(fz);
    const float tx = static_cast<float>(x - fx), tz = static_cast<float>(z - fz);
    const float u = tx * tx * tx * (tx * (tx * 6.0f - 15.0f) + 10.0f), v = tz * tz * tz * (tz * (tz * 6.0f - 15.0f) + 10.0f);
    const float a = gradDot(hash2(ix, iz, seed), tx, tz), b = gradDot(hash2(ix + 1, iz, seed), tx - 1.0f, tz);
    const float c = gradDot(hash2(ix, iz + 1, seed), tx, tz - 1.0f), d = gradDot(hash2(ix + 1, iz + 1, seed), tx - 1.0f, tz - 1.0f);
    const float top = a + (b - a) * u, bottom = c + (d - c) * u;
    return std::clamp((top + (bottom - top) * v) * 1.41421356f, -1.0f, 1.0f);
}

float simplexNoise(double x, double z, uint32_t seed) {
    constexpr double F2 = 0.36602540378443865, G2 = 0.21132486540518713;
    const double s = (x + z) * F2;
    const double fi = std::floor(x + s), fj = std::floor(z + s);
    const int32_t i = static_cast<int32_t>(fi), j = static_cast<int32_t>(fj);
    const double t = (fi + fj) * G2;
    const float x0 = static_cast<float>(x - (fi - t)), z0 = static_cast<float>(z - (fj - t));
    const int i1 = x0 > z0 ? 1 : 0, j1 = x0 > z0 ? 0 : 1;
    const float x1 = x0 - static_cast<float>(i1) + static_cast<float>(G2), z1 = z0 - static_cast<float>(j1) + static_cast<float>(G2);
    const float x2 = x0 - 1.0f + 2.0f * static_cast<float>(G2), z2 = z0 - 1.0f + 2.0f * static_cast<float>(G2);
    auto corner = [&](float cx, float cz, int32_t gi, int32_t gj) {
        float t2 = 0.5f - cx * cx - cz * cz;
        if (t2 < 0.0f) return 0.0f;
        t2 *= t2;
        return t2 * t2 * gradDot(hash2(gi, gj, seed), cx, cz);
    };
    const float n = corner(x0, z0, i, j) + corner(x1, z1, i + i1, j + j1) + corner(x2, z2, i + 1, j + 1);
    return std::clamp(n * 99.0f, -1.0f, 1.0f);
}

void voronoiNoise(double x, double z, uint32_t seed, float jitter, float& f1, float& f2) {
    const double fx = std::floor(x), fz = std::floor(z);
    const int32_t ix = static_cast<int32_t>(fx), iz = static_cast<int32_t>(fz);
    const float lx = static_cast<float>(x - fx), lz = static_cast<float>(z - fz);
    float d1 = 1e9f, d2 = 1e9f;
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) {
            const uint32_t h = hash2(ix + dx, iz + dz, seed);
            const float px = static_cast<float>(dx) + 0.5f + (unit(h) - 0.5f) * jitter;
            const float pz = static_cast<float>(dz) + 0.5f + (unit(hash2(ix + dx, iz + dz, seed ^ 0x5bd1e995u)) - 0.5f) * jitter;
            const float d = (px - lx) * (px - lx) + (pz - lz) * (pz - lz);
            if (d < d1) {
                d2 = d1;
                d1 = d;
            } else if (d < d2) {
                d2 = d;
            }
        }
    f1 = std::sqrt(d1);
    f2 = std::sqrt(d2);
}

namespace {

constexpr float kPi = 3.14159265358979f;

float smooth(float a, float b, float x) {
    if (b == a) return x < a ? 0.0f : 1.0f;
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// 1 between lo and hi, fading over `falloff` on both sides; a bound at the end of the value's
// domain is open (no fade there)
float band(float x, float lo, float hi, float falloff, float domainMin = -1e30f, float domainMax = 1e30f) {
    const float f = std::max(falloff, 1e-5f);
    const float lower = lo <= domainMin ? 1.0f : smooth(lo - f, lo + f, x);
    const float upper = hi >= domainMax ? 1.0f : 1.0f - smooth(hi - f, hi + f, x);
    return lower * upper;
}

// ---- definitions

PortDef field(const char* name, float value = 0.0f) { return {name, PortType::Field, value}; }
PortDef mask(const char* name, float value = 0.0f) { return {name, PortType::Mask, value}; }
ParamDef num(const char* name, float value, float mn, float mx, const char* tooltip = "") {
    ParamDef p;
    p.name = name;
    p.value = value;
    p.min = mn;
    p.max = mx;
    p.tooltip = tooltip;
    return p;
}
ParamDef whole(const char* name, float value, float mn, float mx, const char* tooltip = "") {
    ParamDef p = num(name, value, mn, mx, tooltip);
    p.kind = ParamKind::Int;
    return p;
}
ParamDef pick(const char* name, std::vector<std::string> choices, int value = 0, const char* tooltip = "") {
    ParamDef p;
    p.name = name;
    p.kind = ParamKind::Choice;
    p.choices = std::move(choices);
    p.value = static_cast<float>(value);
    p.tooltip = tooltip;
    return p;
}
ParamDef flag(const char* name, bool value, const char* tooltip = "") {
    ParamDef p;
    p.name = name;
    p.kind = ParamKind::Bool;
    p.value = value ? 1.0f : 0.0f;
    p.tooltip = tooltip;
    return p;
}
ParamDef words(const char* name, const char* value, const char* tooltip = "") {
    ParamDef p;
    p.name = name;
    p.kind = ParamKind::Text;
    p.text = value;
    p.tooltip = tooltip;
    return p;
}
ParamDef seedParam() { return whole("Seed", 0.0f, 0.0f, 100.0f, "Another pattern (added to the graph's seed)"); }

// out(0) = fn(x, z) over the region
template <class F>
void pointwise(EvalContext& c, F&& fn, size_t output = 0) {
    Field& out = c.outputs[output];
    c.rows([&](int z) {
        for (int x = c.region.x0; x < c.region.x1; ++x) out.at(x, z) = fn(x, z);
    });
}

Range inRange(const std::vector<Range>& in, size_t i) { return i < in.size() ? in[i] : Range{}; }

int samples(float meters, float cell) { return std::max(1, static_cast<int>(std::lround(meters / std::max(cell, 1e-4f)))); }

// A copy of a field over a region (clamped reads), as a dense grid for TerrainErosion.h.
std::vector<float> gridOf(const Field& f, const Region& r) {
    std::vector<float> g(static_cast<size_t>(r.width()) * static_cast<size_t>(r.height()));
    for (int z = r.z0; z < r.z1; ++z)
        for (int x = r.x0; x < r.x1; ++x) g[static_cast<size_t>(z - r.z0) * static_cast<size_t>(r.width()) + static_cast<size_t>(x - r.x0)] = f.get(x, z);
    return g;
}

// Separable box blur, applied twice per axis (close to a gaussian). Every value is a sum in the
// same order wherever the region starts: seamless.
void blurField(const EvalContext& c, const Field& in, int r, Field& out) {
    const Region all = in.region;
    Field a, b;
    a.allocate(all);
    b.allocate(all);
    const float inv = 1.0f / static_cast<float>(2 * r + 1);
    auto horizontal = [&](const Field& src, Field& dst) {
        c.rows(all, [&](int z) {
            for (int x = all.x0; x < all.x1; ++x) {
                float sum = 0.0f;
                for (int k = -r; k <= r; ++k) sum += src.get(x + k, z);
                dst.at(x, z) = sum * inv;
            }
        });
    };
    auto vertical = [&](const Field& src, Field& dst) {
        c.rows(all, [&](int z) {
            for (int x = all.x0; x < all.x1; ++x) {
                float sum = 0.0f;
                for (int k = -r; k <= r; ++k) sum += src.get(x, z + k);
                dst.at(x, z) = sum * inv;
            }
        });
    };
    horizontal(in, a);
    vertical(a, b);
    horizontal(b, a);
    vertical(a, b);
    out.allocate(c.region);
    c.rows([&](int z) {
        for (int x = c.region.x0; x < c.region.x1; ++x) out.at(x, z) = b.at(x, z);
    });
}

// ---- noise generators

struct FractalSettings {
    int kind = 0;  // 0 Perlin, 1 Simplex
    double scale = 400.0;
    int octaves = 6;
    float lacunarity = 2.0f, gain = 0.5f;
    uint32_t seed = 0;
};

FractalSettings fractal(const EvalContext& c) {
    FractalSettings s;
    s.kind = c.choice("Noise");
    s.scale = std::max(c.value("Scale"), 0.01f);
    s.octaves = std::clamp(static_cast<int>(c.value("Octaves")), 1, 16);
    s.lacunarity = c.value("Lacunarity");
    s.gain = c.value("Gain");
    s.seed = c.nodeSeed();
    return s;
}

// style 0: fBm (-1..1), 1: ridged (0..1), 2: billow (0..1)
float fractalAt(const FractalSettings& s, double wx, double wz, int style) {
    double x = wx / s.scale, z = wz / s.scale;
    float sum = 0.0f, amp = 1.0f, norm = 0.0f, weight = 1.0f;
    for (int o = 0; o < s.octaves; ++o) {
        const uint32_t seed = hashSeed(s.seed, static_cast<uint32_t>(o));
        const float n = s.kind == 1 ? simplexNoise(x, z, seed) : perlinNoise(x, z, seed);
        if (style == 1) {
            float r = 1.0f - std::abs(n);
            r *= r;
            r *= weight;  // valleys stay smooth: finer ridges grow where the coarser ones are high
            weight = std::clamp(r * 2.0f, 0.0f, 1.0f);
            sum += r * amp;
        } else if (style == 2) {
            sum += std::abs(n) * amp;
        } else {
            sum += n * amp;
        }
        norm += amp;
        amp *= s.gain;
        // the next octave: finer, turned a little (no grid lines), shifted
        const double rx = x * 0.8 - z * 0.6, rz = x * 0.6 + z * 0.8;
        x = rx * s.lacunarity + 17.31;
        z = rz * s.lacunarity - 9.17;
    }
    return norm > 0.0f ? sum / norm : 0.0f;
}

std::vector<ParamDef> fractalParams(float amplitude) {
    return {pick("Noise", {"Perlin", "Simplex"}), num("Scale", 400.0f, 10.0f, 4000.0f, "Meters: the size of the largest features"),
            whole("Octaves", 6.0f, 1.0f, 12.0f, "Layers of finer detail"), num("Lacunarity", 2.0f, 1.5f, 3.5f, "How much finer each layer is"),
            num("Gain", 0.5f, 0.1f, 0.9f, "How strong each finer layer is"), num("Amplitude", amplitude, 0.0f, 2000.0f, "Meters"),
            num("Base", 0.0f, -1000.0f, 1000.0f, "Meters added"), seedParam()};
}

NodeDef noiseNode(const char* id, const char* name, const char* description, int style) {
    NodeDef d;
    d.id = id;
    d.name = name;
    d.category = "Generators";
    d.description = description;
    d.keywords = {"noise", "fractal", "mountains"};
    d.outputs = {field("Height")};
    d.params = fractalParams(style == 0 ? 100.0f : 200.0f);
    d.range = [style](const Graph& g, const Node& n, const std::vector<Range>&, std::vector<Range>& out) {
        const float a = g.value(n, "Amplitude"), b = g.value(n, "Base");
        out = {style == 0 ? Range{b - a, b + a} : Range{b, b + a}};
    };
    d.evaluate = [style](EvalContext& c) {
        const FractalSettings s = fractal(c);
        const float a = c.value("Amplitude"), b = c.value("Base");
        pointwise(c, [&](int x, int z) { return b + a * fractalAt(s, c.lattice.x(x), c.lattice.z(z), style); });
    };
    return d;
}

// ---- math

NodeDef binary(const char* id, const char* name, const char* description, float a, float b, float (*op)(float, float),
               Range (*range)(Range, Range)) {
    NodeDef d;
    d.id = id;
    d.name = name;
    d.category = "Math";
    d.description = description;
    d.inputs = {field("A", a), field("B", b)};
    d.outputs = {field("Out")};
    d.range = [range](const Graph&, const Node&, const std::vector<Range>& in, std::vector<Range>& out) { out = {range(inRange(in, 0), inRange(in, 1))}; };
    d.evaluate = [op](EvalContext& c) { pointwise(c, [&](int x, int z) { return op(c.in(0, x, z), c.in(1, x, z)); }); };
    return d;
}

Range productRange(Range a, Range b) {
    const float v[4] = {a.min * b.min, a.min * b.max, a.max * b.min, a.max * b.max};
    return {*std::min_element(v, v + 4), *std::max_element(v, v + 4)};
}

// what an input gives when not connected: its value as a range
std::vector<Range> unconnectedRanges(const Graph& g, const Node& n, const NodeDef& def, std::vector<Range> in) {
    in.resize(def.inputs.size(), Range{0.0f, 0.0f});
    for (size_t i = 0; i < def.inputs.size(); ++i)
        if (!g.linkTo(n.id, static_cast<int>(i))) {
            const float v = g.value(n, def.inputs[i].name);
            in[i] = {v, v};
        }
    return in;
}

// ---- hydraulic erosion in world-aligned blocks (see the node's description)

constexpr int kBlock = 128;  // samples a block is made for
constexpr int kBlend = 16;   // samples it reaches beyond them: over twice that, neighbors blend into each other

struct HydraulicBlock {
    std::vector<float> height, flow, deposition, wetness;  // (kBlock + 2 kBlend)^2
};

int floorDiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

void hydraulicNode(EvalContext& c) {
    const Field& in = *c.inputs[0];
    const int lifetime = std::clamp(static_cast<int>(c.value("Lifetime")), 4, 200);
    const float density = std::clamp(c.value("Drops"), 0.0f, 16.0f);
    HydraulicSettings s;
    s.lifetime = lifetime;
    s.erodeRate = std::clamp(c.value("Erosion"), 0.0f, 1.0f);
    s.depositRate = std::clamp(c.value("Deposition"), 0.0f, 1.0f);
    s.capacity = std::max(c.value("Capacity"), 0.0f);
    s.evaporate = std::clamp(c.value("Evaporation"), 0.0f, 1.0f);
    s.inertia = std::clamp(c.value("Inertia"), 0.0f, 0.99f);
    const uint32_t seed = c.nodeSeed();
    const Region& out = c.region;
    const int bx0 = floorDiv(out.x0 - kBlend, kBlock), bx1 = floorDiv(out.x1 - 1 + kBlend, kBlock);
    const int bz0 = floorDiv(out.z0 - kBlend, kBlock), bz1 = floorDiv(out.z1 - 1 + kBlend, kBlock);
    const int nbx = bx1 - bx0 + 1, nbz = bz1 - bz0 + 1;
    const int side = kBlock + 2 * kBlend;
    std::vector<HydraulicBlock> blocks(static_cast<size_t>(nbx) * static_cast<size_t>(nbz));
    c.pool.parallelFor(nbx * nbz, [&](int index) {
        const int bx = bx0 + index % nbx, bz = bz0 + index / nbx;
        const int x0 = bx * kBlock - kBlend, z0 = bz * kBlock - kBlend;
        // simulated: the block and `lifetime` around it (drops from there run into it)
        const Region sim{x0 - lifetime - 1, z0 - lifetime - 1, x0 + side + lifetime + 1, z0 + side + lifetime + 1};
        std::vector<float> h = gridOf(in, sim);
        const int w = sim.width();
        const TerrainRect core{lifetime + 1, lifetime + 1, lifetime + 1 + side, lifetime + 1 + side};
        std::vector<float> flow(h.size(), 0.0f), dep(h.size(), 0.0f), wet(h.size(), 0.0f);
        std::vector<ErosionDrop> drops;
        const int passes = static_cast<int>(std::ceil(density));
        for (int k = 0; k < passes; ++k)
            for (int z = sim.z0 + 1; z < sim.z1 - 1; ++z)
                for (int x = sim.x0 + 1; x < sim.x1 - 1; ++x) {
                    const uint32_t hsh = hashSeed(hashSeed(hashSeed(seed, static_cast<uint32_t>(x)), static_cast<uint32_t>(z)), static_cast<uint32_t>(k));
                    if (unit(hsh) >= density - static_cast<float>(k)) continue;
                    drops.push_back({static_cast<float>(x - sim.x0) + unit(hashSeed(hsh, 1u)), static_cast<float>(z - sim.z0) + unit(hashSeed(hsh, 2u)), 1.0f});
                }
        HydraulicMaps maps;
        maps.flow = flow.data();
        maps.deposition = dep.data();
        maps.wetness = wet.data();
        erodeHydraulic({h.data(), w, sim.height(), c.lattice.cell}, {0, 0, w, sim.height()}, drops, s, &maps, &core);
        HydraulicBlock& b = blocks[static_cast<size_t>(index)];
        const size_t count = static_cast<size_t>(side) * static_cast<size_t>(side);
        b.height.resize(count);
        b.flow.resize(count);
        b.deposition.resize(count);
        b.wetness.resize(count);
        for (int z = 0; z < side; ++z)
            for (int x = 0; x < side; ++x) {
                const size_t from = static_cast<size_t>(z + lifetime + 1) * static_cast<size_t>(w) + static_cast<size_t>(x + lifetime + 1);
                const size_t to = static_cast<size_t>(z) * static_cast<size_t>(side) + static_cast<size_t>(x);
                b.height[to] = h[from];
                b.flow[to] = flow[from];
                b.deposition[to] = dep[from];
                b.wetness[to] = wet[from];
            }
    });
    // every sample: its block, near an edge also the one beyond it
    struct Share {
        int block[2];
        float weight[2];
    };
    const auto shareOf = [](int v) {
        const int k = floorDiv(v, kBlock), t = v - k * kBlock;
        const auto weight = [](int inward) { return std::min(1.0f, (static_cast<float>(inward + kBlend) + 0.5f) / static_cast<float>(2 * kBlend)); };
        if (t < kBlend) return Share{{k, k - 1}, {weight(t), 1.0f - weight(t)}};
        const int inward = kBlock - 1 - t;
        return Share{{k, k + 1}, {weight(inward), 1.0f - weight(inward)}};
    };
    const float flowScale = std::max(c.value("Flow Scale"), 1e-3f), depositScale = std::max(c.value("Deposit Scale"), 1e-4f);
    c.rows([&](int z) {
        const Share sz = shareOf(z);
        for (int x = out.x0; x < out.x1; ++x) {
            const Share sx = shareOf(x);
            float hv = 0.0f, fv = 0.0f, dv = 0.0f, wv = 0.0f;
            for (int oz = 0; oz < 2; ++oz)
                for (int ox = 0; ox < 2; ++ox) {
                    const float weight = sx.weight[ox] * sz.weight[oz];
                    if (weight <= 0.0f) continue;
                    const HydraulicBlock& b = blocks[static_cast<size_t>(sz.block[oz] - bz0) * static_cast<size_t>(nbx) + static_cast<size_t>(sx.block[ox] - bx0)];
                    const int lx = x - sx.block[ox] * kBlock + kBlend, lz = z - sz.block[oz] * kBlock + kBlend;
                    const size_t at = static_cast<size_t>(lz) * static_cast<size_t>(side) + static_cast<size_t>(lx);
                    hv += weight * b.height[at];
                    fv += weight * b.flow[at];
                    dv += weight * b.deposition[at];
                    wv += weight * b.wetness[at];
                }
            c.outputs[0].at(x, z) = hv;
            c.outputs[1].at(x, z) = fv / (fv + flowScale);
            c.outputs[2].at(x, z) = std::clamp(dv / depositScale, 0.0f, 1.0f);
            c.outputs[3].at(x, z) = wv / (wv + flowScale);
        }
    });
}

// ---- exact distance transform (Felzenszwalb) on one line

void distance1d(const float* f, int n, float* d, std::vector<int>& v, std::vector<float>& zz) {
    v.assign(static_cast<size_t>(n), 0);
    zz.assign(static_cast<size_t>(n) + 1, 0.0f);
    int k = 0;
    const float inf = std::numeric_limits<float>::infinity();
    zz[0] = -inf;
    zz[1] = inf;
    for (int q = 1; q < n; ++q) {
        float s;
        for (;;) {
            const int p = v[static_cast<size_t>(k)];
            s = ((f[q] + static_cast<float>(q * q)) - (f[p] + static_cast<float>(p * p))) / static_cast<float>(2 * q - 2 * p);
            if (s <= zz[static_cast<size_t>(k)] && k > 0) {
                --k;
                continue;
            }
            break;
        }
        if (s <= zz[static_cast<size_t>(k)]) {  // k == 0
            v[0] = q;
            zz[0] = -inf;
            zz[1] = inf;
            continue;
        }
        ++k;
        v[static_cast<size_t>(k)] = q;
        zz[static_cast<size_t>(k)] = s;
        zz[static_cast<size_t>(k) + 1] = inf;
    }
    k = 0;
    for (int q = 0; q < n; ++q) {
        while (zz[static_cast<size_t>(k) + 1] < static_cast<float>(q)) ++k;
        const int p = v[static_cast<size_t>(k)];
        d[q] = static_cast<float>((q - p) * (q - p)) + f[p];
    }
}

}  // namespace

// ================================================================================ the nodes

void registerBuiltinNodes(NodeLibrary& lib) {
    // ---------------------------------------------------------------- input
    {
        NodeDef d;
        d.id = "input.seed";
        d.name = "Seed";
        d.category = "Input";
        d.description = "The seed the terrain is generated with (Settings > Generator), as a number.";
        d.outputs = {field("Seed")};
        d.range = [](const Graph&, const Node&, const std::vector<Range>&, std::vector<Range>& out) { out = {Range{0.0f, 1000.0f}}; };
        d.evaluate = [](EvalContext& c) {
            const float s = static_cast<float>(c.seed);
            pointwise(c, [&](int, int) { return s; });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "input.constant";
        d.name = "Constant";
        d.category = "Input";
        d.description = "The same value everywhere.";
        d.keywords = {"value", "number"};
        d.outputs = {field("Value")};
        d.params = {num("Value", 0.0f, -1000.0f, 1000.0f)};
        d.range = [](const Graph& g, const Node& n, const std::vector<Range>&, std::vector<Range>& out) {
            const float v = g.value(n, "Value");
            out = {Range{v, v}};
        };
        d.evaluate = [](EvalContext& c) {
            const float v = c.value("Value");
            pointwise(c, [&](int, int) { return v; });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "input.position";
        d.name = "World Position / UV";
        d.category = "Input";
        d.description = "X and Z: world meters of each sample (continue across terrains). U and V: 0..1 across this terrain (they restart on the next one).";
        d.keywords = {"coordinates", "uv"};
        d.outputs = {field("X"), field("Z"), mask("U"), mask("V")};
        d.range = [](const Graph&, const Node&, const std::vector<Range>&, std::vector<Range>& out) {
            out = {Range{-4096.0f, 4096.0f}, Range{-4096.0f, 4096.0f}, Range{}, Range{}};
        };
        d.evaluate = [](EvalContext& c) {
            const double inv = 1.0 / std::max(c.terrain.size, 1e-3f);
            c.rows([&](int z) {
                for (int x = c.region.x0; x < c.region.x1; ++x) {
                    const double wx = c.lattice.x(x), wz = c.lattice.z(z);
                    c.outputs[0].at(x, z) = static_cast<float>(wx);
                    c.outputs[1].at(x, z) = static_cast<float>(wz);
                    c.outputs[2].at(x, z) = static_cast<float>((wx - c.terrain.originX) * inv);
                    c.outputs[3].at(x, z) = static_cast<float>((wz - c.terrain.originZ) * inv);
                }
            });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "input.size";
        d.name = "Terrain Size";
        d.category = "Input";
        d.description = "Meters per side of the terrain being generated.";
        d.outputs = {field("Size")};
        d.range = [](const Graph&, const Node&, const std::vector<Range>&, std::vector<Range>& out) { out = {Range{0.0f, 4096.0f}}; };
        d.evaluate = [](EvalContext& c) {
            const float s = c.terrain.size;
            pointwise(c, [&](int, int) { return s; });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "input.heightmap";
        d.name = "Existing Heightmap";
        d.category = "Input";
        d.description = "A heightmap file (.raw / .r16 / .png in the project) stretched over this terrain.";
        d.keywords = {"import", "raw", "png", "file"};
        d.outputs = {field("Height")};
        ParamDef file;
        file.name = "File";
        file.kind = ParamKind::File;
        d.params = {file, num("Min Height", 0.0f, -1000.0f, 1000.0f, "Meters of value 0"), num("Max Height", 600.0f, -1000.0f, 4000.0f, "Meters of value 65535"),
                    flag("Flip X", false), flag("Flip Z", false)};
        d.range = [](const Graph& g, const Node& n, const std::vector<Range>&, std::vector<Range>& out) {
            out = {Range{g.value(n, "Min Height"), g.value(n, "Max Height")}};
        };
        d.evaluate = [](EvalContext& c) {
            const std::string id = c.text("File");
            const Heightmap* map = id.empty() || !c.heightmap ? nullptr : c.heightmap(id);
            if (!map) {
                c.error = id.empty() ? "Pick a heightmap file" : "The heightmap file cannot be read";
                return;
            }
            HeightmapSettings s;
            s.minHeight = c.value("Min Height");
            s.maxHeight = c.value("Max Height");
            s.flipX = c.value("Flip X") > 0.5f;
            s.flipZ = c.value("Flip Z") > 0.5f;
            const double inv = 1.0 / std::max(c.terrain.size, 1e-3f);
            pointwise(c, [&](int x, int z) {
                return sampleHeightmap(*map, static_cast<float>((c.lattice.x(x) - c.terrain.originX) * inv), static_cast<float>((c.lattice.z(z) - c.terrain.originZ) * inv), s);
            });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "input.current";
        d.name = "Current Generated";
        d.category = "Input";
        d.description = "The terrain's generated heights as they are now (e.g. an imported heightmap to refine). World meters.";
        d.outputs = {field("Height")};
        d.range = [](const Graph&, const Node&, const std::vector<Range>&, std::vector<Range>& out) { out = {Range{0.0f, 500.0f}}; };
        d.evaluate = [](EvalContext& c) {
            const std::vector<float>* cur = c.terrain.current;
            const uint32_t n = c.terrain.currentResolution;
            if (!cur || n < 2 || cur->size() != size_t{n} * n) {
                const float base = static_cast<float>(c.terrain.originY);
                pointwise(c, [&](int, int) { return base; });
                return;
            }
            const double scale = static_cast<double>(n - 1) / std::max(c.terrain.size, 1e-3f);
            pointwise(c, [&](int x, int z) {
                const double u = std::clamp((c.lattice.x(x) - c.terrain.originX) * scale, 0.0, static_cast<double>(n - 1));
                const double v = std::clamp((c.lattice.z(z) - c.terrain.originZ) * scale, 0.0, static_cast<double>(n - 1));
                const uint32_t x0 = std::min(static_cast<uint32_t>(u), n - 2), z0 = std::min(static_cast<uint32_t>(v), n - 2);
                const float tx = static_cast<float>(u - x0), tz = static_cast<float>(v - z0);
                const float a = (*cur)[size_t{z0} * n + x0], b = (*cur)[size_t{z0} * n + x0 + 1], cc = (*cur)[size_t{z0 + 1} * n + x0],
                            dd = (*cur)[size_t{z0 + 1} * n + x0 + 1];
                return static_cast<float>(c.terrain.originY) + (a + (b - a) * tx) + ((cc + (dd - cc) * tx) - (a + (b - a) * tx)) * tz;
            });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "input.curve";
        d.name = "Curve";
        d.category = "Input";
        d.description = "A curve (edit its points in the inspector) for Curve Remap.";
        d.outputs = {{"Curve", PortType::Curve, 0.0f}};
        d.evaluate = [](EvalContext& c) { c.curveOut = c.node.curve; };
        lib.add(std::move(d));
    }

    // ---------------------------------------------------------------- generators
    lib.add(noiseNode("noise.fbm", "fBm Noise", "Fractal noise (Perlin or Simplex): rolling hills and mountains. Meters from Base - Amplitude to Base + Amplitude.", 0));
    lib.add(noiseNode("noise.ridged", "Ridged Noise", "Sharp ridges and smooth valleys: mountain ranges. Meters from Base to Base + Amplitude.", 1));
    lib.add(noiseNode("noise.billow", "Billow Noise", "Round, puffy bumps: dunes, hills. Meters from Base to Base + Amplitude.", 2));
    {
        NodeDef d;
        d.id = "noise.voronoi";
        d.name = "Voronoi / Cellular";
        d.category = "Generators";
        d.description = "Cells around scattered points. F1: distance to the nearest (cones, craters), F2: to the second nearest, F2 - F1: the cell walls (cracks, ridges). Meters from Base to Base + Amplitude.";
        d.keywords = {"cells", "worley"};
        d.outputs = {field("Height")};
        d.params = {pick("Mode", {"F1", "F2", "F2 - F1"}), num("Scale", 200.0f, 5.0f, 4000.0f, "Meters between points"),
                    num("Jitter", 1.0f, 0.0f, 1.0f, "0: a regular grid, 1: scattered"), num("Amplitude", 100.0f, 0.0f, 2000.0f), num("Base", 0.0f, -1000.0f, 1000.0f), seedParam()};
        d.range = [](const Graph& g, const Node& n, const std::vector<Range>&, std::vector<Range>& out) {
            const float b = g.value(n, "Base");
            out = {Range{b, b + g.value(n, "Amplitude")}};
        };
        d.evaluate = [](EvalContext& c) {
            const int mode = c.choice("Mode");
            const double scale = std::max(c.value("Scale"), 0.01f);
            const float jitter = std::clamp(c.value("Jitter"), 0.0f, 1.0f), a = c.value("Amplitude"), b = c.value("Base");
            const uint32_t seed = c.nodeSeed();
            pointwise(c, [&](int x, int z) {
                float f1, f2;
                voronoiNoise(c.lattice.x(x) / scale, c.lattice.z(z) / scale, seed, jitter, f1, f2);
                const float v = mode == 0 ? f1 : mode == 1 ? f2 : f2 - f1;
                return b + a * std::clamp(v * (mode == 1 ? 0.7f : 1.0f), 0.0f, 1.0f);
            });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "gen.gradient";
        d.name = "Gradient";
        d.category = "Generators";
        d.description = "A straight slope across the world: Base at the center, rising Amplitude meters every Length meters along Angle.";
        d.keywords = {"ramp", "slope", "tilt"};
        d.outputs = {field("Height")};
        d.params = {num("Angle", 0.0f, 0.0f, 360.0f, "Degrees from +X towards +Z"), num("Center X", 0.0f, -4096.0f, 4096.0f), num("Center Z", 0.0f, -4096.0f, 4096.0f),
                    num("Length", 1000.0f, 1.0f, 10000.0f, "Meters"), num("Amplitude", 100.0f, -2000.0f, 2000.0f), num("Base", 0.0f, -1000.0f, 1000.0f)};
        d.range = [](const Graph& g, const Node& n, const std::vector<Range>&, std::vector<Range>& out) {
            const float a = std::abs(g.value(n, "Amplitude")), b = g.value(n, "Base");
            out = {Range{b - a, b + a}};
        };
        d.evaluate = [](EvalContext& c) {
            const float angle = c.value("Angle") * kPi / 180.0f;
            const double dx = portable::cos(angle), dz = portable::sin(angle), cx = c.value("Center X"), cz = c.value("Center Z");
            const double len = std::max(c.value("Length"), 1e-3f);
            const float a = c.value("Amplitude"), b = c.value("Base");
            pointwise(c, [&](int x, int z) { return b + a * static_cast<float>(((c.lattice.x(x) - cx) * dx + (c.lattice.z(z) - cz) * dz) / len); });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "gen.shape";
        d.name = "Shape";
        d.category = "Generators";
        d.description = "One landform at a world position: Cone (a peak), Dome (a round hill), Plateau (flat top, soft edge), Ridge Line (a crest along Angle).";
        d.keywords = {"cone", "dome", "plateau", "ridge", "mountain", "hill"};
        d.outputs = {field("Height")};
        d.params = {pick("Shape", {"Cone", "Dome", "Plateau", "Ridge Line"}), num("Center X", 0.0f, -4096.0f, 4096.0f), num("Center Z", 0.0f, -4096.0f, 4096.0f),
                    num("Radius", 300.0f, 1.0f, 4000.0f, "Meters"), num("Height", 150.0f, -2000.0f, 2000.0f, "Meters"),
                    num("Edge", 0.3f, 0.01f, 1.0f, "Plateau: how much of the radius is the soft edge"), num("Angle", 0.0f, 0.0f, 180.0f, "Ridge Line: degrees from +X"),
                    num("Length", 800.0f, 0.0f, 8000.0f, "Ridge Line: meters")};
        d.range = [](const Graph& g, const Node& n, const std::vector<Range>&, std::vector<Range>& out) {
            const float h = g.value(n, "Height");
            out = {Range{std::min(0.0f, h), std::max(0.0f, h)}};
        };
        d.evaluate = [](EvalContext& c) {
            const int shape = c.choice("Shape");
            const double cx = c.value("Center X"), cz = c.value("Center Z");
            const float radius = std::max(c.value("Radius"), 1e-3f), h = c.value("Height"), edge = std::clamp(c.value("Edge"), 0.01f, 1.0f);
            const float angle = c.value("Angle") * kPi / 180.0f;
            const double ax = portable::cos(angle), az = portable::sin(angle), half = c.value("Length") * 0.5;
            pointwise(c, [&](int x, int z) {
                double px = c.lattice.x(x) - cx, pz = c.lattice.z(z) - cz;
                if (shape == 3) {  // distance to the segment
                    const double t = std::clamp(px * ax + pz * az, -half, half);
                    px -= ax * t;
                    pz -= az * t;
                }
                const float dist = static_cast<float>(std::sqrt(px * px + pz * pz)) / radius;
                switch (shape) {
                    case 1: return dist < 1.0f ? h * std::sqrt(1.0f - dist * dist) : 0.0f;
                    case 2: return h * (1.0f - smooth(1.0f - edge, 1.0f, dist));
                    default: {
                        const float t = std::max(0.0f, 1.0f - dist);
                        return h * t * t * (3.0f - 2.0f * t) * 0.5f + h * t * 0.5f;  // a cone with a rounded foot
                    }
                }
            });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "warp.domain";
        d.name = "Domain Warp";
        d.category = "Generators";
        d.description = "Pushes its input sideways by a noise: straight features bend and twist into natural ones.";
        d.keywords = {"distort", "twist", "warp"};
        d.inputs = {field("In")};
        d.outputs = {field("Out")};
        d.params = {num("Strength", 40.0f, 0.0f, 500.0f, "Meters the samples move at most"), num("Scale", 300.0f, 5.0f, 4000.0f, "Meters: the size of the twists"),
                    whole("Octaves", 3.0f, 1.0f, 8.0f), seedParam()};
        d.margin = [](const EvalContext& c) { return static_cast<int>(std::ceil(std::max(c.value("Strength"), 0.0f) / c.lattice.cell)) + 2; };
        d.evaluate = [](EvalContext& c) {
            FractalSettings s;
            s.scale = std::max(c.value("Scale"), 0.01f);
            s.octaves = std::clamp(static_cast<int>(c.value("Octaves")), 1, 8);
            const float strength = std::max(c.value("Strength"), 0.0f) / c.lattice.cell;
            FractalSettings sz = s;
            s.seed = c.nodeSeed(1);
            sz.seed = c.nodeSeed(2);
            const Field* in = c.inputs[0];
            pointwise(c, [&](int x, int z) {
                if (!in) return c.in(0, x, z);
                const double wx = c.lattice.x(x), wz = c.lattice.z(z);
                const float dx = fractalAt(s, wx, wz, 0) * strength, dz = fractalAt(sz, wx, wz, 0) * strength;
                return in->sample(x + static_cast<double>(dx), z + static_cast<double>(dz));
            });
        };
        lib.add(std::move(d));
    }

    // ---------------------------------------------------------------- math
    lib.add(binary("math.add", "Add", "A + B", 0.0f, 0.0f, [](float a, float b) { return a + b; }, [](Range a, Range b) { return Range{a.min + b.min, a.max + b.max}; }));
    lib.add(binary("math.subtract", "Subtract", "A - B", 0.0f, 0.0f, [](float a, float b) { return a - b; }, [](Range a, Range b) { return Range{a.min - b.max, a.max - b.min}; }));
    lib.add(binary("math.multiply", "Multiply", "A x B (a mask times heights: the heights only where the mask is)", 1.0f, 1.0f, [](float a, float b) { return a * b; },
                   productRange));
    lib.add(binary("math.divide", "Divide", "A / B (0 where B is 0)", 1.0f, 1.0f, [](float a, float b) { return std::abs(b) > 1e-12f ? a / b : 0.0f; },
                   [](Range a, Range b) {
                       const float lo = std::abs(b.min) < 1e-6f || std::abs(b.max) < 1e-6f || (b.min < 0.0f && b.max > 0.0f) ? 1.0f : std::min(std::abs(b.min), std::abs(b.max));
                       const float m = std::max(std::abs(a.min), std::abs(a.max)) / lo;
                       return Range{-m, m};
                   }));
    lib.add(binary("math.min", "Min", "The lower of A and B", 0.0f, 0.0f, [](float a, float b) { return std::min(a, b); },
                   [](Range a, Range b) { return Range{std::min(a.min, b.min), std::min(a.max, b.max)}; }));
    lib.add(binary("math.max", "Max", "The higher of A and B", 0.0f, 0.0f, [](float a, float b) { return std::max(a, b); },
                   [](Range a, Range b) { return Range{std::max(a.min, b.min), std::max(a.max, b.max)}; }));
    {
        NodeDef d;
        d.id = "math.abs";
        d.name = "Abs";
        d.category = "Math";
        d.description = "|In|";
        d.inputs = {field("In")};
        d.outputs = {field("Out")};
        d.range = [](const Graph&, const Node&, const std::vector<Range>& in, std::vector<Range>& out) {
            const Range r = inRange(in, 0);
            out = {Range{r.min <= 0.0f && r.max >= 0.0f ? 0.0f : std::min(std::abs(r.min), std::abs(r.max)), std::max(std::abs(r.min), std::abs(r.max))}};
        };
        d.evaluate = [](EvalContext& c) { pointwise(c, [&](int x, int z) { return std::abs(c.in(0, x, z)); }); };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "math.invert";
        d.name = "Invert";
        d.category = "Math";
        d.description = "1 - In (masks: where it was, it is not) or -In (heights upside down).";
        d.inputs = {field("In")};
        d.outputs = {field("Out")};
        d.params = {pick("Mode", {"1 - x", "-x"})};
        d.range = [](const Graph& g, const Node& n, const std::vector<Range>& in, std::vector<Range>& out) {
            const Range r = inRange(in, 0);
            out = {g.value(n, "Mode") > 0.5f ? Range{-r.max, -r.min} : Range{1.0f - r.max, 1.0f - r.min}};
        };
        d.evaluate = [](EvalContext& c) {
            const bool negate = c.choice("Mode") == 1;
            pointwise(c, [&](int x, int z) { return negate ? -c.in(0, x, z) : 1.0f - c.in(0, x, z); });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "math.power";
        d.name = "Power";
        d.category = "Math";
        d.description = "In to the power of Exponent (the sign stays): above 1 flattens the low parts and sharpens peaks.";
        d.inputs = {field("In"), field("Exponent", 2.0f)};
        d.outputs = {field("Out")};
        d.range = [](const Graph& g, const Node& n, const std::vector<Range>& in, std::vector<Range>& out) {
            const std::vector<Range> r = unconnectedRanges(g, n, *NodeLibrary::instance().find(n.type), in);
            const float m = std::max(std::abs(r[0].min), std::abs(r[0].max)), e = std::max(r[1].max, 0.0f);
            const float p = portable::pow(m, e);
            out = {Range{r[0].min < 0.0f ? -p : 0.0f, p}};
        };
        d.evaluate = [](EvalContext& c) {
            pointwise(c, [&](int x, int z) {
                const float v = c.in(0, x, z);
                const float p = portable::pow(std::abs(v), c.in(1, x, z));
                return v < 0.0f ? -p : p;
            });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "math.clamp";
        d.name = "Clamp";
        d.category = "Math";
        d.description = "In kept between Min and Max.";
        d.inputs = {field("In"), field("Min", 0.0f), field("Max", 1.0f)};
        d.outputs = {field("Out")};
        d.range = [](const Graph& g, const Node& n, const std::vector<Range>& in, std::vector<Range>& out) {
            const std::vector<Range> r = unconnectedRanges(g, n, *NodeLibrary::instance().find(n.type), in);
            out = {Range{std::max(r[0].min, r[1].min), std::min(r[0].max, r[2].max)}};
        };
        d.evaluate = [](EvalContext& c) { pointwise(c, [&](int x, int z) { return std::min(std::max(c.in(0, x, z), c.in(1, x, z)), c.in(2, x, z)); }); };
        lib.add(std::move(d));
    }
    auto remapParams = [] {
        return std::vector<ParamDef>{num("In Min", 0.0f, -1000.0f, 1000.0f), num("In Max", 1.0f, -1000.0f, 1000.0f), num("Out Min", 0.0f, -1000.0f, 1000.0f),
                                     num("Out Max", 1.0f, -1000.0f, 1000.0f)};
    };
    auto remapRange = [](const Graph& g, const Node& n, const std::vector<Range>&, std::vector<Range>& out) {
        const float a = g.value(n, "Out Min"), b = g.value(n, "Out Max");
        out = {Range{std::min(a, b), std::max(a, b)}};
    };
    {
        NodeDef d;
        d.id = "math.remap";
        d.name = "Remap";
        d.category = "Math";
        d.description = "In Min..In Max becomes Out Min..Out Max (beyond: continues in a straight line).";
        d.inputs = {field("In")};
        d.outputs = {field("Out")};
        d.params = remapParams();
        d.range = [](const Graph& g, const Node& n, const std::vector<Range>& in, std::vector<Range>& out) {
            const Range r = inRange(in, 0);
            const float i0 = g.value(n, "In Min"), i1 = g.value(n, "In Max"), o0 = g.value(n, "Out Min"), o1 = g.value(n, "Out Max");
            const float k = std::abs(i1 - i0) > 1e-9f ? (o1 - o0) / (i1 - i0) : 0.0f;
            const float a = o0 + (r.min - i0) * k, b = o0 + (r.max - i0) * k;
            out = {Range{std::min(a, b), std::max(a, b)}};
        };
        d.evaluate = [](EvalContext& c) {
            const float i0 = c.value("In Min"), i1 = c.value("In Max"), o0 = c.value("Out Min"), o1 = c.value("Out Max");
            const float k = std::abs(i1 - i0) > 1e-9f ? (o1 - o0) / (i1 - i0) : 0.0f;
            pointwise(c, [&](int x, int z) { return o0 + (c.in(0, x, z) - i0) * k; });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "math.curve";
        d.name = "Curve Remap";
        d.category = "Math";
        d.description = "In Min..In Max through a curve (the Curve input, or the node's own curve), to Out Min..Out Max: shape the profile of hills, flatten valleys.";
        d.keywords = {"profile", "shape"};
        d.inputs = {field("In"), {"Curve", PortType::Curve, 0.0f}};
        d.outputs = {field("Out")};
        d.params = remapParams();
        d.range = remapRange;
        d.evaluate = [](EvalContext& c) {
            const Curve& curve = c.curves.size() > 1 && c.curves[1] ? *c.curves[1] : c.node.curve;
            const float i0 = c.value("In Min"), i1 = c.value("In Max"), o0 = c.value("Out Min"), o1 = c.value("Out Max");
            const float k = std::abs(i1 - i0) > 1e-9f ? 1.0f / (i1 - i0) : 0.0f;
            pointwise(c, [&](int x, int z) { return o0 + evaluateCurve(curve, (c.in(0, x, z) - i0) * k) * (o1 - o0); });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "math.blend";
        d.name = "Blend";
        d.category = "Math";
        d.description = "A where the mask is 0, B where it is 1, mixed in between.";
        d.keywords = {"lerp", "mix"};
        d.inputs = {field("A"), field("B"), mask("Mask", 0.5f)};
        d.outputs = {field("Out")};
        d.range = [](const Graph&, const Node&, const std::vector<Range>& in, std::vector<Range>& out) {
            const Range a = inRange(in, 0), b = inRange(in, 1);
            out = {Range{std::min(a.min, b.min), std::max(a.max, b.max)}};
        };
        d.evaluate = [](EvalContext& c) {
            pointwise(c, [&](int x, int z) {
                const float a = c.in(0, x, z), t = std::clamp(c.in(2, x, z), 0.0f, 1.0f);
                return a + (c.in(1, x, z) - a) * t;
            });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "math.select";
        d.name = "Select / Threshold";
        d.category = "Math";
        d.description = "Above Threshold: A, below: B (softened over Softness). Left as they are, a mask: 1 above, 0 below.";
        d.keywords = {"step", "if", "cut"};
        d.inputs = {field("In"), field("A", 1.0f), field("B", 0.0f)};
        d.outputs = {mask("Out")};
        d.params = {num("Threshold", 0.5f, -1000.0f, 1000.0f), num("Softness", 0.0f, 0.0f, 100.0f)};
        d.range = [](const Graph& g, const Node& n, const std::vector<Range>& in, std::vector<Range>& out) {
            const std::vector<Range> r = unconnectedRanges(g, n, *NodeLibrary::instance().find(n.type), in);
            out = {Range{std::min(r[1].min, r[2].min), std::max(r[1].max, r[2].max)}};
        };
        d.evaluate = [](EvalContext& c) {
            const float t = c.value("Threshold"), s = std::max(c.value("Softness"), 0.0f);
            pointwise(c, [&](int x, int z) {
                const float k = smooth(t - s, t + s, c.in(0, x, z));
                const float b = c.in(2, x, z);
                return b + (c.in(1, x, z) - b) * k;
            });
        };
        lib.add(std::move(d));
    }

    // ---------------------------------------------------------------- filters
    {
        NodeDef d;
        d.id = "filter.blur";
        d.name = "Blur";
        d.category = "Filters";
        d.description = "Softens: every sample becomes the average around it.";
        d.keywords = {"smooth", "soften"};
        d.inputs = {field("In")};
        d.outputs = {field("Out")};
        d.params = {num("Radius", 10.0f, 1.0f, 200.0f, "Meters")};
        d.margin = [](const EvalContext& c) { return 2 * samples(c.value("Radius"), c.lattice.cell) + 1; };
        d.evaluate = [](EvalContext& c) {
            if (!c.inputs[0]) {
                pointwise(c, [&](int x, int z) { return c.in(0, x, z); });
                return;
            }
            blurField(c, *c.inputs[0], samples(c.value("Radius"), c.lattice.cell), c.outputs[0]);
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "filter.sharpen";
        d.name = "Sharpen";
        d.category = "Filters";
        d.description = "Brings out details: the difference to the blurred input, added again.";
        d.inputs = {field("In")};
        d.outputs = {field("Out")};
        d.params = {num("Radius", 10.0f, 1.0f, 200.0f, "Meters"), num("Amount", 1.0f, 0.0f, 5.0f)};
        d.margin = [](const EvalContext& c) { return 2 * samples(c.value("Radius"), c.lattice.cell) + 1; };
        d.evaluate = [](EvalContext& c) {
            if (!c.inputs[0]) {
                pointwise(c, [&](int x, int z) { return c.in(0, x, z); });
                return;
            }
            Field blurred;
            blurField(c, *c.inputs[0], samples(c.value("Radius"), c.lattice.cell), blurred);
            const float amount = c.value("Amount");
            pointwise(c, [&](int x, int z) {
                const float v = c.in(0, x, z);
                return v + (v - blurred.at(x, z)) * amount;
            });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "filter.terrace";
        d.name = "Terrace";
        d.category = "Filters";
        d.description = "Cuts slopes into steps of Step meters.";
        d.keywords = {"steps"};
        d.inputs = {field("In")};
        d.outputs = {field("Out")};
        d.params = {num("Step", 10.0f, 0.5f, 200.0f, "Meters"), num("Sharpness", 0.7f, 0.0f, 0.99f, "0: soft steps, 1: vertical walls")};
        d.evaluate = [](EvalContext& c) {
            const float step = std::max(c.value("Step"), 0.01f), sharp = std::clamp(c.value("Sharpness"), 0.0f, 0.99f);
            pointwise(c, [&](int x, int z) {
                const float q = c.in(0, x, z) / step, f = std::floor(q);
                return (f + smooth(sharp, 1.0f, q - f)) * step;
            });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "filter.slopelimit";
        d.name = "Slope Limit";
        d.category = "Filters";
        d.description = "No slope steeper than Max Slope: steeper parts settle (like loose ground). More iterations reach further.";
        d.keywords = {"walkable", "talus"};
        d.inputs = {field("In")};
        d.outputs = {field("Out")};
        d.params = {num("Max Slope", 40.0f, 5.0f, 85.0f, "Degrees"), whole("Iterations", 32.0f, 1.0f, 200.0f)};
        d.margin = [](const EvalContext& c) { return std::clamp(static_cast<int>(c.value("Iterations")), 1, 400) + 2; };
        d.evaluate = [](EvalContext& c) {
            if (!c.inputs[0]) {
                pointwise(c, [&](int x, int z) { return c.in(0, x, z); });
                return;
            }
            const Region r = c.inputs[0]->region;
            std::vector<float> g = gridOf(*c.inputs[0], r);
            erodeThermal({g.data(), r.width(), r.height(), c.lattice.cell}, {0, 0, r.width(), r.height()}, c.value("Max Slope"),
                         std::clamp(static_cast<int>(c.value("Iterations")), 1, 400));
            pointwise(c, [&](int x, int z) { return g[static_cast<size_t>(z - r.z0) * static_cast<size_t>(r.width()) + static_cast<size_t>(x - r.x0)]; });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "filter.clampheight";
        d.name = "Clamp Height";
        d.category = "Filters";
        d.description = "Heights kept between Min and Max meters (flat floors, cut peaks).";
        d.inputs = {field("In")};
        d.outputs = {field("Out")};
        d.params = {num("Min", 0.0f, -1000.0f, 2000.0f, "Meters"), num("Max", 300.0f, -1000.0f, 4000.0f, "Meters")};
        d.range = [](const Graph& g, const Node& n, const std::vector<Range>& in, std::vector<Range>& out) {
            const Range r = inRange(in, 0);
            out = {Range{std::max(r.min, g.value(n, "Min")), std::min(r.max, g.value(n, "Max"))}};
        };
        d.evaluate = [](EvalContext& c) {
            const float lo = c.value("Min"), hi = c.value("Max");
            pointwise(c, [&](int x, int z) { return std::clamp(c.in(0, x, z), std::min(lo, hi), std::max(lo, hi)); });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "filter.normalize";
        d.name = "Normalize";
        d.category = "Filters";
        d.description = "The input's possible range (from the nodes before it, the same on every terrain: no seams) becomes Out Min..Out Max.";
        d.inputs = {field("In")};
        d.outputs = {field("Out")};
        d.params = {num("Out Min", 0.0f, -1000.0f, 1000.0f), num("Out Max", 1.0f, -1000.0f, 1000.0f)};
        d.range = remapRange;
        d.evaluate = [](EvalContext& c) {
            const Range r = c.inputRanges.empty() ? Range{} : c.inputRanges[0];
            const float o0 = c.value("Out Min"), o1 = c.value("Out Max");
            const float k = r.max - r.min > 1e-9f ? (o1 - o0) / (r.max - r.min) : 0.0f;
            pointwise(c, [&](int x, int z) { return o0 + (c.in(0, x, z) - r.min) * k; });
        };
        lib.add(std::move(d));
    }

    // ---------------------------------------------------------------- erosion
    {
        NodeDef d;
        d.id = "erosion.hydraulic";
        d.name = "Hydraulic Erosion";
        d.category = "Erosion";
        d.description = "Rain: drops run downhill, carve gullies and leave sediment where they slow down (the brushes' erosion). Also where water flowed (Flow), "
                        "where sediment was left (Deposition) and how wet the ground is (Wetness), as masks. Computed in overlapping world blocks: "
                        "terrains side by side get the same result.";
        d.keywords = {"rain", "water", "rivers", "gullies"};
        d.inputs = {field("In")};
        d.outputs = {field("Height"), mask("Flow"), mask("Deposition"), mask("Wetness")};
        d.params = {num("Drops", 1.0f, 0.1f, 8.0f, "Drops per sample"),
                    whole("Lifetime", 30.0f, 4.0f, 120.0f, "Steps (samples) a drop runs at most: also how far beyond the terrain is computed"),
                    num("Erosion", 0.3f, 0.0f, 1.0f), num("Deposition", 0.3f, 0.0f, 1.0f), num("Capacity", 4.0f, 0.0f, 20.0f, "Sediment a drop carries"),
                    num("Evaporation", 0.02f, 0.0f, 0.5f), num("Inertia", 0.05f, 0.0f, 0.9f, "0: straight down the slope, higher: wider bends"),
                    num("Flow Scale", 8.0f, 0.1f, 100.0f, "Flow and Wetness: how much water makes 0.5"),
                    num("Deposit Scale", 0.5f, 0.01f, 10.0f, "Deposition: meters of sediment that make 1"), seedParam()};
        // a sample near an edge takes the block beyond it too; each simulates `Lifetime` around itself
        d.margin = [](const EvalContext& c) { return kBlock + 2 * kBlend + std::clamp(static_cast<int>(c.value("Lifetime")), 4, 200) + 2; };
        d.range = [](const Graph&, const Node&, const std::vector<Range>& in, std::vector<Range>& out) { out = {inRange(in, 0), Range{}, Range{}, Range{}}; };
        d.evaluate = [](EvalContext& c) {
            if (!c.inputs[0]) {
                c.error = "Connect the heights to erode";
                return;
            }
            hydraulicNode(c);
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "erosion.thermal";
        d.name = "Thermal Erosion";
        d.category = "Erosion";
        d.description = "Loose material slides down until no slope is steeper than Talus (the brushes' thermal erosion): scree at the foot of cliffs (Debris).";
        d.keywords = {"talus", "scree", "debris"};
        d.inputs = {field("In")};
        d.outputs = {field("Height"), mask("Debris")};
        d.params = {num("Talus", 35.0f, 5.0f, 85.0f, "Degrees: the steepest stable slope"), whole("Iterations", 20.0f, 1.0f, 200.0f),
                    num("Debris Scale", 1.0f, 0.01f, 20.0f, "Meters of debris that make 1")};
        d.margin = [](const EvalContext& c) { return std::clamp(static_cast<int>(c.value("Iterations")), 1, 400) + 2; };
        d.range = [](const Graph&, const Node&, const std::vector<Range>& in, std::vector<Range>& out) { out = {inRange(in, 0), Range{}}; };
        d.evaluate = [](EvalContext& c) {
            if (!c.inputs[0]) {
                c.error = "Connect the heights to erode";
                return;
            }
            const Region r = c.inputs[0]->region;
            std::vector<float> g = gridOf(*c.inputs[0], r), debris(g.size(), 0.0f);
            erodeThermal({g.data(), r.width(), r.height(), c.lattice.cell}, {0, 0, r.width(), r.height()}, c.value("Talus"),
                         std::clamp(static_cast<int>(c.value("Iterations")), 1, 400), nullptr, debris.data());
            const float scale = std::max(c.value("Debris Scale"), 1e-4f);
            c.rows([&](int z) {
                for (int x = c.region.x0; x < c.region.x1; ++x) {
                    const size_t i = static_cast<size_t>(z - r.z0) * static_cast<size_t>(r.width()) + static_cast<size_t>(x - r.x0);
                    c.outputs[0].at(x, z) = g[i];
                    c.outputs[1].at(x, z) = std::clamp(debris[i] / scale, 0.0f, 1.0f);
                }
            });
        };
        lib.add(std::move(d));
    }

    // ---------------------------------------------------------------- masks
    {
        NodeDef d;
        d.id = "mask.height";
        d.name = "Height Mask";
        d.category = "Masks";
        d.description = "1 between Min and Max meters, fading over Falloff.";
        d.inputs = {field("In")};
        d.outputs = {mask("Mask")};
        d.params = {num("Min", 0.0f, -1000.0f, 4000.0f, "Meters"), num("Max", 100.0f, -1000.0f, 4000.0f, "Meters"), num("Falloff", 5.0f, 0.0f, 200.0f, "Meters")};
        d.evaluate = [](EvalContext& c) {
            const float lo = c.value("Min"), hi = c.value("Max"), f = c.value("Falloff");
            pointwise(c, [&](int x, int z) { return band(c.in(0, x, z), lo, hi, f); });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "mask.slope";
        d.name = "Slope Mask";
        d.category = "Masks";
        d.description = "1 where the slope is between Min and Max degrees (0 flat, 90 a wall).";
        d.keywords = {"steep", "cliff"};
        d.inputs = {field("In")};
        d.outputs = {mask("Mask")};
        d.params = {num("Min", 30.0f, 0.0f, 90.0f, "Degrees"), num("Max", 90.0f, 0.0f, 90.0f, "Degrees"), num("Falloff", 5.0f, 0.0f, 45.0f, "Degrees")};
        d.margin = [](const EvalContext&) { return 2; };
        d.evaluate = [](EvalContext& c) {
            const float lo = c.value("Min"), hi = c.value("Max"), f = c.value("Falloff"), inv = 1.0f / (2.0f * c.lattice.cell);
            pointwise(c, [&](int x, int z) {
                const float dx = (c.in(0, x + 1, z) - c.in(0, x - 1, z)) * inv, dz = (c.in(0, x, z + 1) - c.in(0, x, z - 1)) * inv;
                const float slope = portable::atan(std::sqrt(dx * dx + dz * dz)) * 180.0f / kPi;
                return band(slope, lo, hi, f, 0.0f, 90.0f);
            });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "mask.curvature";
        d.name = "Curvature Mask";
        d.category = "Masks";
        d.description = "Ridges (-1), flat or even slopes (0) and gullies (1), measured over Radius: 1 between Min and Max.";
        d.keywords = {"ridge", "gully", "convex", "concave"};
        d.inputs = {field("In")};
        d.outputs = {mask("Mask")};
        d.params = {num("Radius", 4.0f, 1.0f, 100.0f, "Meters"), num("Min", 0.2f, -1.0f, 1.0f), num("Max", 1.0f, -1.0f, 1.0f), num("Falloff", 0.1f, 0.0f, 1.0f)};
        d.margin = [](const EvalContext& c) { return samples(c.value("Radius"), c.lattice.cell) + 1; };
        d.evaluate = [](EvalContext& c) {
            const int r = samples(c.value("Radius"), c.lattice.cell);
            const float lo = c.value("Min"), hi = c.value("Max"), f = c.value("Falloff"), inv = 4.0f / (static_cast<float>(r) * c.lattice.cell);
            pointwise(c, [&](int x, int z) {
                const float h = c.in(0, x, z);
                const float avg = 0.25f * (c.in(0, x - r, z) + c.in(0, x + r, z) + c.in(0, x, z - r) + c.in(0, x, z + r));
                const float k = std::clamp((avg - h) * inv, -1.0f, 1.0f);
                return band(k, lo, hi, f, -1.0f, 1.0f);
            });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "mask.flow";
        d.name = "Flow Accumulation";
        d.category = "Masks";
        d.description = "Where rain gathers: every sample passes its water to its lowest neighbor, Iterations times. Streams and rivers light up.";
        d.keywords = {"rivers", "streams", "drainage", "water"};
        d.inputs = {field("In")};
        d.outputs = {mask("Flow")};
        d.params = {whole("Iterations", 64.0f, 1.0f, 400.0f, "How far water travels (samples): also how far beyond the terrain is computed"),
                    num("Scale", 50.0f, 1.0f, 2000.0f, "Samples of catchment that make 0.5")};
        d.margin = [](const EvalContext& c) { return std::clamp(static_cast<int>(c.value("Iterations")), 1, 1000) + 2; };
        d.evaluate = [](EvalContext& c) {
            if (!c.inputs[0]) {
                c.error = "Connect heights";
                return;
            }
            const Field& h = *c.inputs[0];
            const Region r = h.region;
            const int w = r.width();
            static constexpr int kDx[8] = {1, -1, 0, 0, 1, -1, 1, -1}, kDz[8] = {0, 0, 1, -1, 1, 1, -1, -1};
            static constexpr float kDist[8] = {1, 1, 1, 1, 1.41421356f, 1.41421356f, 1.41421356f, 1.41421356f};
            // where each sample sends its water (-1: nowhere lower, or the edge)
            std::vector<int8_t> down(static_cast<size_t>(w) * static_cast<size_t>(r.height()), -1);
            c.rows(r, [&](int z) {
                for (int x = r.x0; x < r.x1; ++x) {
                    const float hv = h.get(x, z);
                    float best = 0.0f;
                    int8_t dir = -1;
                    for (int k = 0; k < 8; ++k) {
                        const int nx = x + kDx[k], nz = z + kDz[k];
                        if (nx < r.x0 || nz < r.z0 || nx >= r.x1 || nz >= r.z1) continue;
                        const float drop = (hv - h.get(nx, nz)) / kDist[k];
                        if (drop > best) best = drop, dir = static_cast<int8_t>(k);
                    }
                    down[static_cast<size_t>(z - r.z0) * static_cast<size_t>(w) + static_cast<size_t>(x - r.x0)] = dir;
                }
            });
            std::vector<float> f(down.size(), 1.0f), next(down.size());
            const int iterations = std::clamp(static_cast<int>(c.value("Iterations")), 1, 1000);
            for (int it = 0; it < iterations; ++it) {
                c.rows(r, [&](int z) {
                    for (int x = r.x0; x < r.x1; ++x) {
                        float sum = 1.0f;
                        for (int k = 0; k < 8; ++k) {  // neighbors that send their water here
                            const int nx = x - kDx[k], nz = z - kDz[k];
                            if (nx < r.x0 || nz < r.z0 || nx >= r.x1 || nz >= r.z1) continue;
                            const size_t n = static_cast<size_t>(nz - r.z0) * static_cast<size_t>(w) + static_cast<size_t>(nx - r.x0);
                            if (down[n] == k) sum += f[n];
                        }
                        next[static_cast<size_t>(z - r.z0) * static_cast<size_t>(w) + static_cast<size_t>(x - r.x0)] = sum;
                    }
                });
                f.swap(next);
            }
            const float scale = std::max(c.value("Scale"), 1e-3f);
            pointwise(c, [&](int x, int z) {
                const float v = f[static_cast<size_t>(z - r.z0) * static_cast<size_t>(w) + static_cast<size_t>(x - r.x0)] - 1.0f;
                return v / (v + scale);
            });
        };
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "mask.distance";
        d.name = "Distance";
        d.category = "Masks";
        d.description = "How far each sample is from where the input mask is above Threshold: 0 there, 1 at Max Distance and beyond (river banks, shores, roads).";
        d.keywords = {"proximity", "near", "far"};
        d.inputs = {mask("Mask")};
        d.outputs = {mask("Distance")};
        d.params = {num("Threshold", 0.5f, 0.0f, 1.0f), num("Max Distance", 50.0f, 1.0f, 1000.0f, "Meters")};
        d.margin = [](const EvalContext& c) { return samples(c.value("Max Distance"), c.lattice.cell) + 2; };
        d.evaluate = [](EvalContext& c) {
            if (!c.inputs[0]) {
                c.error = "Connect a mask";
                return;
            }
            const Field& m = *c.inputs[0];
            const Region r = m.region;
            const int w = r.width(), hgt = r.height();
            const float threshold = c.value("Threshold");
            const float big = 1e20f;
            std::vector<float> g(static_cast<size_t>(w) * static_cast<size_t>(hgt));
            for (int z = 0; z < hgt; ++z)
                for (int x = 0; x < w; ++x) g[static_cast<size_t>(z) * static_cast<size_t>(w) + static_cast<size_t>(x)] = m.get(r.x0 + x, r.z0 + z) >= threshold ? 0.0f : big;
            // columns, then rows (squared distances in samples)
            c.pool.parallelFor(w, [&](int x) {
                std::vector<float> col(static_cast<size_t>(hgt)), out(static_cast<size_t>(hgt)), zz;
                std::vector<int> v;
                for (int z = 0; z < hgt; ++z) col[static_cast<size_t>(z)] = g[static_cast<size_t>(z) * static_cast<size_t>(w) + static_cast<size_t>(x)];
                distance1d(col.data(), hgt, out.data(), v, zz);
                for (int z = 0; z < hgt; ++z) g[static_cast<size_t>(z) * static_cast<size_t>(w) + static_cast<size_t>(x)] = out[static_cast<size_t>(z)];
            });
            c.pool.parallelFor(hgt, [&](int z) {
                std::vector<float> row(g.begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(z) * static_cast<size_t>(w)),
                                       g.begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(z + 1) * static_cast<size_t>(w)));
                std::vector<float> zz;
                std::vector<int> v;
                distance1d(row.data(), w, g.data() + static_cast<size_t>(z) * static_cast<size_t>(w), v, zz);
            });
            const float maxDistance = std::max(c.value("Max Distance"), 1e-3f) / c.lattice.cell;
            pointwise(c, [&](int x, int z) {
                const float d2 = g[static_cast<size_t>(z - r.z0) * static_cast<size_t>(w) + static_cast<size_t>(x - r.x0)];
                return std::clamp(std::sqrt(d2) / maxDistance, 0.0f, 1.0f);
            });
        };
        lib.add(std::move(d));
    }

    // ---------------------------------------------------------------- outputs
    {
        NodeDef d;
        d.id = "output.height";
        d.name = "Height Output";
        d.category = "Output";
        d.description = "The generated heights (world meters). Exactly one per graph.";
        d.inputs = {field("Height")};
        d.unique = true;
        d.output = true;
        lib.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "output.mask";
        d.name = "Mask Output";
        d.category = "Output";
        d.description = "A named mask (0..1) the terrain keeps: the material's layer rules use it by name (Rule > Mask). Any number per graph.";
        d.inputs = {mask("Mask")};
        d.params = {words("Name", "Mask", "The mask's name in the material's rules")};
        d.output = true;
        lib.add(std::move(d));
    }
}

}  // namespace me::terraingraph
