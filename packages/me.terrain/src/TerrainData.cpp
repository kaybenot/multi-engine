#include "me/terrain/TerrainData.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

#include "me/physics/HeightFieldCollision.h"
#include "me/core/JobSystem.h"
#include "me/core/VirtualFiles.h"

namespace me {
namespace {

constexpr char kMagic[6] = {'M', 'E', 'T', 'E', 'R', 'R'};
// masks file: "METMSK" + version byte, uint32 paint resolution, uint32 count, then per mask
// uint32 name length, the name (UTF-8), paint resolution^2 bytes
constexpr char kMasksMagic[6] = {'M', 'E', 'T', 'M', 'S', 'K'};
constexpr uint8_t kMasksVersion = 1;
constexpr uint8_t kFileVersion = 2;  // 1: base heights instead of generated + delta
constexpr uint8_t kFinalOnly = 1;    // flag: a file of saveFinal()
constexpr uint32_t kMaxPaintResolution = TerrainData::kMaxResolution - 1;
constexpr size_t kHistory = 96;  // remembered changes (consumers further behind reload everything)

template <class T>
void put(std::ofstream& out, const T& v) {
    out.write(reinterpret_cast<const char*>(&v), sizeof(T));
}
template <class T>
bool get(std::istream& in, T& v) {
    in.read(reinterpret_cast<char*>(&v), sizeof(T));
    return static_cast<bool>(in);
}

struct Header {
    uint8_t version = 0, flags = 0;
    uint32_t resolution = 0, paintResolution = 0, baseMask = 0, finalMask = 0;
    float size = 0, minHeight = 0, maxHeight = 0;
};

bool readHeader(std::istream& in, Header& h) {
    char magic[6];
    in.read(magic, 6);
    return in && std::memcmp(magic, kMagic, 6) == 0 && get(in, h.version) && h.version >= 1 && h.version <= kFileVersion && get(in, h.flags) &&
           get(in, h.resolution) && get(in, h.paintResolution) && get(in, h.size) && get(in, h.minHeight) && get(in, h.maxHeight) && get(in, h.baseMask) &&
           get(in, h.finalMask) && TerrainData::validResolution(h.resolution) == h.resolution && h.paintResolution >= 32 &&
           h.paintResolution <= kMaxPaintResolution && h.size > 0.0f && h.maxHeight >= h.minHeight;
}

std::vector<uint16_t> quantized(const std::vector<float>& heights, float mn, float mx) {
    const float range = std::max(mx - mn, 1e-6f);
    std::vector<uint16_t> q(heights.size());
    for (size_t i = 0; i < heights.size(); ++i) q[i] = static_cast<uint16_t>(std::lround(std::clamp((heights[i] - mn) / range, 0.0f, 1.0f) * 65535.0f));
    return q;
}

std::vector<uint8_t> packedBits(const std::vector<uint8_t>& flags) {
    std::vector<uint8_t> bits((flags.size() + 7) / 8, 0);
    for (size_t i = 0; i < flags.size(); ++i)
        if (flags[i]) bits[i / 8] |= static_cast<uint8_t>(1u << (i % 8));
    return bits;
}

template <class T>
void putAll(std::ofstream& out, const std::vector<T>& v) {
    out.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * sizeof(T)));
}

// Moves a finished temporary file over its target.
bool replaceFile(const std::filesystem::path& temp, const std::filesystem::path& file, std::string* error) {
    std::error_code ec;
    std::filesystem::rename(temp, file, ec);
    if (!ec) return true;
    // e.g. the target is open elsewhere on Windows: copy over it
    std::filesystem::copy_file(temp, file, std::filesystem::copy_options::overwrite_existing, ec);
    std::error_code ignored;
    std::filesystem::remove(temp, ignored);
    if (ec && error) *error = "cannot replace " + file.string() + ": " + ec.message();
    return !ec;
}

float sampleBilinear(const std::vector<float>& src, uint32_t n, float x, float z) {
    x = std::clamp(x, 0.0f, static_cast<float>(n - 1));
    z = std::clamp(z, 0.0f, static_cast<float>(n - 1));
    const uint32_t x0 = std::min(static_cast<uint32_t>(x), n - 2), z0 = std::min(static_cast<uint32_t>(z), n - 2);
    const float tx = x - static_cast<float>(x0), tz = z - static_cast<float>(z0);
    const float a = src[size_t{z0} * n + x0], b = src[size_t{z0} * n + x0 + 1];
    const float c = src[size_t{z0 + 1} * n + x0], d = src[size_t{z0 + 1} * n + x0 + 1];
    return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * tz;
}

void resamplePlane(const std::vector<uint8_t>& src, uint32_t from, std::vector<uint8_t>& dst, uint32_t to) {
    dst.assign(size_t{to} * to * 4, 0);
    if (src.empty() || from == 0) return;
    const float scale = static_cast<float>(from) / static_cast<float>(to);
    for (uint32_t z = 0; z < to; ++z)
        for (uint32_t x = 0; x < to; ++x) {
            const float sx = std::clamp((static_cast<float>(x) + 0.5f) * scale - 0.5f, 0.0f, static_cast<float>(from - 1));
            const float sz = std::clamp((static_cast<float>(z) + 0.5f) * scale - 0.5f, 0.0f, static_cast<float>(from - 1));
            const uint32_t x0 = static_cast<uint32_t>(sx), z0 = static_cast<uint32_t>(sz);
            const uint32_t x1 = std::min(x0 + 1, from - 1), z1 = std::min(z0 + 1, from - 1);
            const float tx = sx - static_cast<float>(x0), tz = sz - static_cast<float>(z0);
            for (int c = 0; c < 4; ++c) {
                auto at = [&](uint32_t px, uint32_t pz) { return static_cast<float>(src[(size_t{pz} * from + px) * 4 + c]); };
                const float top = at(x0, z0) + (at(x1, z0) - at(x0, z0)) * tx;
                const float bottom = at(x0, z1) + (at(x1, z1) - at(x0, z1)) * tx;
                dst[(size_t{z} * to + x) * 4 + c] = static_cast<uint8_t>(std::lround(std::clamp(top + (bottom - top) * tz, 0.0f, 255.0f)));
            }
        }
}

}  // namespace

// ================================================================================ creation

uint32_t TerrainData::validResolution(uint32_t wanted) {
    uint32_t r = kMinResolution;
    while (r < kMaxResolution && r < wanted) r = (r - 1) * 2 + 1;
    return r;
}

void TerrainData::create(uint32_t resolution, float size, float height, uint32_t paintResolution) {
    resolution_ = validResolution(resolution);
    paintResolution_ = paintResolution ? std::clamp(paintResolution, 32u, kMaxPaintResolution) : resolution_ - 1;
    size_ = std::max(size, 1.0f);
    leaves_ = (resolution_ - 1) / kLeafCells;
    const size_t n = size_t{resolution_} * resolution_;
    generated_.assign(n, height);
    base_.assign(n, height);
    final_.assign(n, height);
    holes_.assign(n, 0);
    for (uint32_t p = 0; p < kPlanes; ++p) {
        basePaint_[p].assign(size_t{paintResolution_} * paintResolution_ * 4, 0);
        finalPaint_[p].assign(size_t{paintResolution_} * paintResolution_ * 4, 0);
    }
    runtimeOnly_ = false;
    finalChangedAll();
    dirty_ = true;
}

void TerrainData::setSize(float meters) {
    size_ = std::max(meters, 1.0f);
    finalChangedAll();
    dirty_ = true;
}

void TerrainData::resample(uint32_t resolution, uint32_t paintResolution) {
    if (!valid()) return;
    const uint32_t to = validResolution(resolution);
    if (to != resolution_) {
        const uint32_t from = resolution_;
        const float scale = static_cast<float>(from - 1) / static_cast<float>(to - 1);
        std::vector<float> g(size_t{to} * to), b(size_t{to} * to), f(size_t{to} * to);
        std::vector<uint8_t> h(size_t{to} * to);
        for (uint32_t z = 0; z < to; ++z)
            for (uint32_t x = 0; x < to; ++x) {
                const float sx = static_cast<float>(x) * scale, sz = static_cast<float>(z) * scale;
                if (!base_.empty()) {
                    g[size_t{z} * to + x] = sampleBilinear(generated_, from, sx, sz);
                    b[size_t{z} * to + x] = sampleBilinear(base_, from, sx, sz);
                }
                f[size_t{z} * to + x] = sampleBilinear(final_, from, sx, sz);
                const uint32_t nx = std::min(static_cast<uint32_t>(std::lround(sx)), from - 1), nz = std::min(static_cast<uint32_t>(std::lround(sz)), from - 1);
                h[size_t{z} * to + x] = holes_[size_t{nz} * from + nx];
            }
        if (!base_.empty()) {
            generated_ = std::move(g);
            base_ = std::move(b);
        }
        final_ = std::move(f);
        holes_ = std::move(h);
        resolution_ = to;
        leaves_ = (resolution_ - 1) / kLeafCells;
    }
    if (paintResolution && paintResolution != paintResolution_) {
        const uint32_t pr = std::clamp(paintResolution, 32u, kMaxPaintResolution);
        for (uint32_t p = 0; p < kPlanes; ++p) {
            std::vector<uint8_t> out;
            if (!basePaint_[p].empty()) {
                resamplePlane(basePaint_[p], paintResolution_, out, pr);
                basePaint_[p] = std::move(out);
            }
            resamplePlane(finalPaint_[p], paintResolution_, out, pr);
            finalPaint_[p] = std::move(out);
        }
        for (TerrainMask& m : masks_) {
            std::vector<uint8_t> four(m.values.size() * 4), out;
            for (size_t i = 0; i < m.values.size(); ++i) four[i * 4] = m.values[i];
            resamplePlane(four, paintResolution_, out, pr);
            m.values.resize(size_t{pr} * pr);
            for (size_t i = 0; i < m.values.size(); ++i) m.values[i] = out[i * 4];
        }
        paintResolution_ = pr;
    }
    finalChangedAll();
    dirty_ = true;
}

// ================================================================================ generated + delta

void TerrainData::setGenerated(const std::vector<float>& heights) {
    if (base_.empty() || heights.size() != generated_.size()) return;
    for (size_t i = 0; i < heights.size(); ++i) {
        base_[i] += heights[i] - generated_[i];
        generated_[i] = heights[i];
    }
    dirty_ = true;
}

void TerrainData::bakeDelta() {
    if (base_.empty()) return;
    generated_ = base_;
    dirty_ = true;
}

void TerrainData::clearDelta() {
    if (base_.empty()) return;
    base_ = generated_;
    dirty_ = true;
}

float TerrainData::largestDelta() const {
    float m = 0.0f;
    for (size_t i = 0; i < base_.size(); ++i) m = std::max(m, std::abs(base_[i] - generated_[i]));
    return m;
}

// ================================================================================ masks

void TerrainData::setMasks(std::vector<TerrainMask> masks) {
    const size_t texels = size_t{paintResolution_} * paintResolution_;
    masks.erase(std::remove_if(masks.begin(), masks.end(), [&](const TerrainMask& m) { return m.name.empty() || m.values.size() != texels; }),
                masks.end());
    masks_ = std::move(masks);
    dirty_ = true;
}

const TerrainMask* TerrainData::mask(std::string_view name) const {
    for (const TerrainMask& m : masks_)
        if (m.name == name) return &m;
    return nullptr;
}

float TerrainData::maskValue(std::string_view name, float x, float z) const {
    const TerrainMask* m = mask(name);
    if (!m || !valid()) return -1.0f;
    const int n = static_cast<int>(paintResolution_);
    const float u = std::clamp(x / size_ * static_cast<float>(n) - 0.5f, 0.0f, static_cast<float>(n - 1));
    const float v = std::clamp(z / size_ * static_cast<float>(n) - 0.5f, 0.0f, static_cast<float>(n - 1));
    const int x0 = std::min(static_cast<int>(u), n - 1), z0 = std::min(static_cast<int>(v), n - 1);
    const int x1 = std::min(x0 + 1, n - 1), z1 = std::min(z0 + 1, n - 1);
    const float tx = u - static_cast<float>(x0), tz = v - static_cast<float>(z0);
    auto at = [&](int px, int pz) { return static_cast<float>(m->values[static_cast<size_t>(pz) * paintResolution_ + static_cast<size_t>(px)]); };
    const float top = at(x0, z0) + (at(x1, z0) - at(x0, z0)) * tx, bottom = at(x0, z1) + (at(x1, z1) - at(x0, z1)) * tx;
    return (top + (bottom - top) * tz) / 255.0f;
}

std::filesystem::path TerrainData::masksFile(const std::filesystem::path& terrainFile) {
    return std::filesystem::path(terrainFile).replace_extension(".terrainmasks");
}

// ================================================================================ access

float TerrainData::heightAt(int x, int z) const {
    const int n = static_cast<int>(resolution_);
    x = std::clamp(x, 0, n - 1);
    z = std::clamp(z, 0, n - 1);
    return final_[static_cast<size_t>(z) * resolution_ + static_cast<size_t>(x)];
}

bool TerrainData::holeAt(int x, int z) const {
    const int n = static_cast<int>(resolution_);
    if (x < 0 || z < 0 || x >= n || z >= n) return false;
    return holes_[static_cast<size_t>(z) * resolution_ + static_cast<size_t>(x)] != 0;
}

uint8_t TerrainData::paintAt(bool final, uint32_t layer, int x, int z) const {
    if (layer >= kMaxLayers) return 0;
    const auto& plane = (final ? finalPaint_ : basePaint_)[layer / 4];
    if (plane.empty()) return 0;
    const int n = static_cast<int>(paintResolution_);
    x = std::clamp(x, 0, n - 1);
    z = std::clamp(z, 0, n - 1);
    return plane[(static_cast<size_t>(z) * paintResolution_ + static_cast<size_t>(x)) * 4 + layer % 4];
}

TerrainRect TerrainData::paintRectOf(const TerrainRect& s) const {
    if (s.empty() || !valid()) return {};
    const float texel = size_ / static_cast<float>(paintResolution_), cell = cellSize();
    TerrainRect r{static_cast<int>(std::floor(static_cast<float>(s.x0 - 1) * cell / texel)) - 1,
                  static_cast<int>(std::floor(static_cast<float>(s.z0 - 1) * cell / texel)) - 1,
                  static_cast<int>(std::ceil(static_cast<float>(s.x1) * cell / texel)) + 1,
                  static_cast<int>(std::ceil(static_cast<float>(s.z1) * cell / texel)) + 1};
    return r.clamped(static_cast<int>(paintResolution_), static_cast<int>(paintResolution_));
}

TerrainRect TerrainData::sampleRectOf(const TerrainRect& t) const {
    if (t.empty() || !valid()) return {};
    const float texel = size_ / static_cast<float>(paintResolution_), cell = cellSize();
    TerrainRect r{static_cast<int>(std::floor(static_cast<float>(t.x0) * texel / cell)) - 1,
                  static_cast<int>(std::floor(static_cast<float>(t.z0) * texel / cell)) - 1,
                  static_cast<int>(std::ceil(static_cast<float>(t.x1) * texel / cell)) + 2,
                  static_cast<int>(std::ceil(static_cast<float>(t.z1) * texel / cell)) + 2};
    return r.clamped(static_cast<int>(resolution_), static_cast<int>(resolution_));
}

// ================================================================================ queries

float TerrainData::height(float x, float z) const {
    if (!valid()) return 0.0f;
    const float inv = 1.0f / cellSize();
    const float fx = std::clamp(x * inv, 0.0f, static_cast<float>(resolution_ - 1));
    const float fz = std::clamp(z * inv, 0.0f, static_cast<float>(resolution_ - 1));
    const int ix = std::min(static_cast<int>(fx), static_cast<int>(resolution_) - 2);
    const int iz = std::min(static_cast<int>(fz), static_cast<int>(resolution_) - 2);
    return cellHeight(ix, iz, fx - static_cast<float>(ix), fz - static_cast<float>(iz));
}

// The two triangles of a cell split along (0,0)-(1,1), like Jolt's height fields.
float TerrainData::cellHeight(int ix, int iz, float tx, float tz) const {
    const size_t n = resolution_;
    const size_t i = static_cast<size_t>(iz) * n + static_cast<size_t>(ix);
    const float h00 = final_[i], h10 = final_[i + 1], h01 = final_[i + n], h11 = final_[i + n + 1];
    if (tx >= tz) return h00 + (h10 - h00) * tx + (h11 - h10) * tz;
    return h00 + (h01 - h00) * tz + (h11 - h01) * tx;
}

Vec3 TerrainData::normal(float x, float z) const {
    if (!valid()) return {0, 1, 0};
    const float cell = cellSize(), inv = 1.0f / cell;
    const float fx = std::clamp(x * inv, 0.0f, static_cast<float>(resolution_ - 1));
    const float fz = std::clamp(z * inv, 0.0f, static_cast<float>(resolution_ - 1));
    const int ix = std::min(static_cast<int>(fx), static_cast<int>(resolution_) - 2);
    const int iz = std::min(static_cast<int>(fz), static_cast<int>(resolution_) - 2);
    const float tx = fx - static_cast<float>(ix), tz = fz - static_cast<float>(iz);
    auto at = [&](int sx, int sz) {
        const float dx = (heightAt(sx + 1, sz) - heightAt(sx - 1, sz)) / (2.0f * cell);
        const float dz = (heightAt(sx, sz + 1) - heightAt(sx, sz - 1)) / (2.0f * cell);
        return Vec3{-dx, 1.0f, -dz};
    };
    const Vec3 a = at(ix, iz), b = at(ix + 1, iz), c = at(ix, iz + 1), d = at(ix + 1, iz + 1);
    return normalize(lerp(lerp(a, b, tx), lerp(c, d, tx), tz));
}

float TerrainData::curvature(float x, float z) const {
    if (!valid()) return 0.0f;
    const float cell = cellSize(), inv = 1.0f / cell;
    const int ix = std::clamp(static_cast<int>(std::lround(x * inv)), 0, static_cast<int>(resolution_) - 1);
    const int iz = std::clamp(static_cast<int>(std::lround(z * inv)), 0, static_cast<int>(resolution_) - 1);
    constexpr int r = 2;
    const float h = heightAt(ix, iz);
    const float avg = 0.25f * (heightAt(ix - r, iz) + heightAt(ix + r, iz) + heightAt(ix, iz - r) + heightAt(ix, iz + r));
    return std::clamp((avg - h) / (static_cast<float>(r) * cell) * 4.0f, -1.0f, 1.0f);
}

bool TerrainData::hole(float x, float z) const {
    if (!valid()) return false;
    const float inv = 1.0f / cellSize();
    return holeAt(static_cast<int>(std::lround(x * inv)), static_cast<int>(std::lround(z * inv)));
}

void TerrainData::paintWeights(float x, float z, float out[kMaxLayers]) const {
    for (uint32_t i = 0; i < kMaxLayers; ++i) out[i] = 0.0f;
    if (!valid()) return;
    const float n = static_cast<float>(paintResolution_);
    const float u = std::clamp(x / size_ * n - 0.5f, 0.0f, n - 1.0f), v = std::clamp(z / size_ * n - 0.5f, 0.0f, n - 1.0f);
    const int x0 = static_cast<int>(u), z0 = static_cast<int>(v);
    const float tx = u - static_cast<float>(x0), tz = v - static_cast<float>(z0);
    for (uint32_t l = 0; l < kMaxLayers; ++l) {
        if (finalPaint_[l / 4].empty()) continue;
        const float a = paintAt(true, l, x0, z0), b = paintAt(true, l, x0 + 1, z0);
        const float c = paintAt(true, l, x0, z0 + 1), d = paintAt(true, l, x0 + 1, z0 + 1);
        out[l] = ((a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * tz) / 255.0f;
    }
}

bool TerrainData::raycast(Vec3 o, Vec3 d, float maxDistance, float& tOut) const {
    if (!valid() || tree_.empty()) return false;
    // the terrain's box
    const float lo[3] = {0.0f, minHeight() - 0.05f, 0.0f}, hi[3] = {size_, maxHeight() + 0.05f, size_};
    const float org[3] = {o.x, o.y, o.z}, dir[3] = {d.x, d.y, d.z};
    float tmin = 0.0f, tmax = maxDistance;
    for (int a = 0; a < 3; ++a) {
        if (std::abs(dir[a]) < 1e-12f) {
            if (org[a] < lo[a] || org[a] > hi[a]) return false;
            continue;
        }
        float t0 = (lo[a] - org[a]) / dir[a], t1 = (hi[a] - org[a]) / dir[a];
        if (t0 > t1) std::swap(t0, t1);
        tmin = std::max(tmin, t0);
        tmax = std::min(tmax, t1);
        if (tmin > tmax) return false;
    }
    // walk the cells under the ray (2D DDA), test the two triangles of each
    const float cell = cellSize();
    const int cells = static_cast<int>(resolution_) - 1;
    const Vec3 start = o + d * tmin;
    int ix = std::clamp(static_cast<int>(std::floor(start.x / cell)), 0, cells - 1);
    int iz = std::clamp(static_cast<int>(std::floor(start.z / cell)), 0, cells - 1);
    const int stepX = d.x > 0 ? 1 : -1, stepZ = d.z > 0 ? 1 : -1;
    const float inf = std::numeric_limits<float>::infinity();
    float tMaxX = std::abs(d.x) < 1e-12f ? inf : ((static_cast<float>(ix + (d.x > 0 ? 1 : 0)) * cell) - o.x) / d.x;
    float tMaxZ = std::abs(d.z) < 1e-12f ? inf : ((static_cast<float>(iz + (d.z > 0 ? 1 : 0)) * cell) - o.z) / d.z;
    const float tDeltaX = std::abs(d.x) < 1e-12f ? inf : cell / std::abs(d.x);
    const float tDeltaZ = std::abs(d.z) < 1e-12f ? inf : cell / std::abs(d.z);
    float t = tmin;
    auto triangle = [&](Vec3 a, Vec3 b, Vec3 c, float& hit) {
        const Vec3 e1 = b - a, e2 = c - a;
        const Vec3 p = cross(d, e2);
        const float det = dot(e1, p);
        if (std::abs(det) < 1e-12f) return false;
        const float inv = 1.0f / det;
        const Vec3 s = o - a;
        const float u = dot(s, p) * inv;
        if (u < -1e-5f || u > 1.0f + 1e-5f) return false;
        const Vec3 q = cross(s, e1);
        const float v = dot(d, q) * inv;
        if (v < -1e-5f || u + v > 1.0f + 1e-5f) return false;
        hit = dot(e2, q) * inv;
        return hit >= 0.0f;
    };
    int guard = (cells + 2) * 4;
    while (t <= tmax && ix >= 0 && iz >= 0 && ix < cells && iz < cells && guard-- > 0) {
        const float tNext = std::min({tMaxX, tMaxZ, tmax});
        // quick reject with the leaf's height range
        const float y0 = o.y + d.y * t, y1 = o.y + d.y * tNext;
        float mn, mx;
        nodeRange(0, static_cast<uint32_t>(ix) / kLeafCells, static_cast<uint32_t>(iz) / kLeafCells, mn, mx);
        if (std::max(y0, y1) >= mn - 0.01f && std::min(y0, y1) <= mx + 0.01f &&
            !(holeAt(ix, iz) || holeAt(ix + 1, iz) || holeAt(ix, iz + 1) || holeAt(ix + 1, iz + 1))) {
            const size_t n = resolution_;
            const size_t i = static_cast<size_t>(iz) * n + static_cast<size_t>(ix);
            const float fx = static_cast<float>(ix) * cell, fz = static_cast<float>(iz) * cell;
            const Vec3 p00{fx, final_[i], fz}, p10{fx + cell, final_[i + 1], fz}, p01{fx, final_[i + n], fz + cell},
                p11{fx + cell, final_[i + n + 1], fz + cell};
            float best = inf, hit;
            if (triangle(p00, p10, p11, hit)) best = std::min(best, hit);
            if (triangle(p00, p11, p01, hit)) best = std::min(best, hit);
            if (best <= tmax + 1e-3f && best >= t - 1e-3f) {
                tOut = best;
                return true;
            }
        }
        if (tMaxX < tMaxZ) {
            t = tMaxX;
            tMaxX += tDeltaX;
            ix += stepX;
        } else {
            t = tMaxZ;
            tMaxZ += tDeltaZ;
            iz += stepZ;
        }
    }
    return false;
}

// ================================================================================ derived data

void TerrainData::nodeRange(uint32_t level, uint32_t x, uint32_t z, float& mn, float& mx) const {
    if (level >= tree_.size()) {
        mn = mx = 0.0f;
        return;
    }
    const uint32_t n = std::max(1u, leaves_ >> level);
    x = std::min(x, n - 1);
    z = std::min(z, n - 1);
    const float* v = &tree_[level][(size_t{z} * n + x) * 2];
    mn = v[0];
    mx = v[1];
}

void TerrainData::buildTree() {
    tree_.clear();
    if (!valid()) return;
    for (uint32_t n = leaves_; n >= 1; n /= 2) {
        tree_.emplace_back(size_t{n} * n * 2, 0.0f);
        if (n == 1) break;
    }
    updateTree({0, 0, static_cast<int>(resolution_), static_cast<int>(resolution_)});
}

void TerrainData::updateTree(const TerrainRect& rect) {
    if (tree_.empty()) return;
    const TerrainRect s = rect.clamped(static_cast<int>(resolution_), static_cast<int>(resolution_));
    if (s.empty()) return;
    // leaves whose samples (cells + their far edge) include the rectangle
    const int lx0 = std::max(0, (s.x0 - 1) / static_cast<int>(kLeafCells)), lz0 = std::max(0, (s.z0 - 1) / static_cast<int>(kLeafCells));
    const int lx1 = std::min(static_cast<int>(leaves_) - 1, (s.x1 - 1) / static_cast<int>(kLeafCells));
    const int lz1 = std::min(static_cast<int>(leaves_) - 1, (s.z1 - 1) / static_cast<int>(kLeafCells));
    for (int lz = lz0; lz <= lz1; ++lz)
        for (int lx = lx0; lx <= lx1; ++lx) {
            float mn = std::numeric_limits<float>::max(), mx = -std::numeric_limits<float>::max();
            for (uint32_t z = 0; z <= kLeafCells; ++z) {
                const float* row = &final_[(size_t{static_cast<uint32_t>(lz)} * kLeafCells + z) * resolution_ + size_t{static_cast<uint32_t>(lx)} * kLeafCells];
                for (uint32_t x = 0; x <= kLeafCells; ++x) {
                    mn = std::min(mn, row[x]);
                    mx = std::max(mx, row[x]);
                }
            }
            float* v = &tree_[0][(static_cast<size_t>(lz) * leaves_ + static_cast<size_t>(lx)) * 2];
            v[0] = mn;
            v[1] = mx;
        }
    int x0 = lx0, z0 = lz0, x1 = lx1, z1 = lz1;
    for (size_t level = 1; level < tree_.size(); ++level) {
        x0 /= 2;
        z0 /= 2;
        x1 /= 2;
        z1 /= 2;
        const uint32_t n = leaves_ >> level, child = n * 2;
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) {
                float mn = std::numeric_limits<float>::max(), mx = -std::numeric_limits<float>::max();
                for (int cz = 0; cz < 2; ++cz)
                    for (int cx = 0; cx < 2; ++cx) {
                        const float* c = &tree_[level - 1][((static_cast<size_t>(z) * 2 + cz) * child + static_cast<size_t>(x) * 2 + cx) * 2];
                        mn = std::min(mn, c[0]);
                        mx = std::max(mx, c[1]);
                    }
                float* v = &tree_[level][(static_cast<size_t>(z) * n + static_cast<size_t>(x)) * 2];
                v[0] = mn;
                v[1] = mx;
            }
    }
}

void TerrainData::updateDerived(const TerrainRect& rect) {
    const TerrainRect s = rect.clamped(static_cast<int>(resolution_), static_cast<int>(resolution_));
    if (s.empty()) return;
    derived_.resize(size_t{resolution_} * resolution_ * 4);
    const float cell = cellSize();
    constexpr int r = 2;
    const int last = static_cast<int>(resolution_) - 1;
    const float slopeScale = 1.0f / (2.0f * cell), curvatureScale = 4.0f / (static_cast<float>(r) * cell);
    const auto byteOf = [](float v) { return static_cast<uint8_t>(static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f)); };
    const auto rows = [&](size_t begin, size_t end) {
        for (int z = s.z0 + static_cast<int>(begin); z < s.z0 + static_cast<int>(end); ++z) {
            const auto row = [&](int at) { return final_.data() + static_cast<size_t>(std::clamp(at, 0, last)) * resolution_; };
            const float *h = row(z), *up = row(z - 1), *down = row(z + 1), *up2 = row(z - r), *down2 = row(z + r);
            const uint8_t* holes = holes_.data() + static_cast<size_t>(z) * resolution_;
            uint8_t* out = derived_.data() + static_cast<size_t>(z) * resolution_ * 4;
            const auto sample = [&](int x, int x1, int x2, int x3, int x4) {  // its neighbors: -1, +1, -r, +r
                const float dx = (h[x2] - h[x1]) * slopeScale, dz = (down[x] - up[x]) * slopeScale;
                const float ny = 1.0f / std::sqrt(dx * dx + 1.0f + dz * dz);
                const float avg = 0.25f * (h[x3] + h[x4] + up2[x] + down2[x]);
                const float c = std::clamp((avg - h[x]) * curvatureScale, -1.0f, 1.0f);
                uint8_t* o = out + static_cast<size_t>(x) * 4;
                o[0] = byteOf(-dx * ny * 0.5f + 0.5f);
                o[1] = byteOf(-dz * ny * 0.5f + 0.5f);
                o[2] = byteOf(c * 0.5f + 0.5f);
                o[3] = holes[x] ? 255 : 0;
            };
            const auto edge = [&](int x) { sample(x, std::max(x - 1, 0), std::min(x + 1, last), std::max(x - r, 0), std::min(x + r, last)); };
            const int x0 = std::clamp(r, s.x0, s.x1), x1 = std::clamp(last - r + 1, x0, s.x1);
            for (int x = s.x0; x < x0; ++x) edge(x);
            for (int x = x0; x < x1; ++x) sample(x, x - 1, x + 1, x - r, x + r);  // (without the clamping: most of them)
            for (int x = x1; x < s.x1; ++x) edge(x);
        }
    };
    const size_t count = static_cast<size_t>(s.z1 - s.z0);
    if (count * static_cast<size_t>(s.x1 - s.x0) < 65536) rows(0, count);
    else JobSystem::instance().parallelFor(count, 32, [&](size_t begin, size_t end, unsigned) { rows(begin, end); });
}

void TerrainData::finalChanged(const TerrainRect& heights, const TerrainRect& paint) {
    const TerrainRect h = heights.clamped(static_cast<int>(resolution_), static_cast<int>(resolution_));
    const TerrainRect p = paint.clamped(static_cast<int>(paintResolution_), static_cast<int>(paintResolution_));
    if (h.empty() && p.empty()) return;
    if (!h.empty()) {
        updateDerived(h.expanded(3));  // normals and curvature reach 2 samples out
        updateTree(h.expanded(1));
    }
    ++version_;
    changes_.push_back({version_, h.empty() ? h : h.expanded(3).clamped(static_cast<int>(resolution_), static_cast<int>(resolution_)), p});
    while (changes_.size() > kHistory) {
        oldestKnown_ = changes_.front().version;
        changes_.pop_front();
    }
    dirty_ = true;
}

void TerrainData::finalChangedAll() {
    derived_.assign(size_t{resolution_} * resolution_ * 4, 0);
    updateDerived({0, 0, static_cast<int>(resolution_), static_cast<int>(resolution_)});
    buildTree();
    ++version_;
    changes_.clear();
    oldestKnown_ = version_;  // whoever saw less than this takes everything
}

void TerrainData::copyBaseToFinal(const TerrainRect& samples) {
    if (base_.empty()) return;
    const TerrainRect s = samples.clamped(static_cast<int>(resolution_), static_cast<int>(resolution_));
    for (int z = s.z0; z < s.z1; ++z) {
        const size_t row = static_cast<size_t>(z) * resolution_;
        std::copy(base_.begin() + static_cast<std::ptrdiff_t>(row + static_cast<size_t>(s.x0)),
                  base_.begin() + static_cast<std::ptrdiff_t>(row + static_cast<size_t>(s.x1)),
                  final_.begin() + static_cast<std::ptrdiff_t>(row + static_cast<size_t>(s.x0)));
    }
    const TerrainRect p = paintRectOf(s);
    for (uint32_t plane = 0; plane < kPlanes; ++plane) {
        if (basePaint_[plane].empty()) continue;
        for (int z = p.z0; z < p.z1; ++z) {
            const size_t row = (static_cast<size_t>(z) * paintResolution_ + static_cast<size_t>(p.x0)) * 4;
            std::memcpy(&finalPaint_[plane][row], &basePaint_[plane][row], static_cast<size_t>(p.width()) * 4);
        }
    }
}

bool TerrainData::changesSince(uint64_t version, TerrainRect& heights, TerrainRect& paint) const {
    heights = paint = {};
    if (version == 0 || version < oldestKnown_) return false;
    for (const Change& c : changes_)
        if (c.version > version) {
            heights.merge(c.heights);
            paint.merge(c.paint);
        }
    return true;
}

// ================================================================================ files

bool TerrainData::save(const std::filesystem::path& file, std::string* error) {
    if (!valid()) {
        if (error) *error = "empty terrain";
        return false;
    }
    if (runtimeOnly_) {
        if (error) *error = "a terrain loaded for the game cannot be saved";
        return false;
    }
    float mn = std::numeric_limits<float>::max(), mx = -std::numeric_limits<float>::max();
    for (float h : generated_) mn = std::min(mn, h), mx = std::max(mx, h);
    for (float h : final_) mn = std::min(mn, h), mx = std::max(mx, h);
    float deltaMin = 0.0f, deltaMax = 0.0f;
    for (size_t i = 0; i < base_.size(); ++i) {
        const float d = base_[i] - generated_[i];
        deltaMin = std::min(deltaMin, d);
        deltaMax = std::max(deltaMax, d);
    }
    if (deltaMax - deltaMin < 1e-4f) deltaMin = deltaMax = 0.0f;  // nothing sculpted: no delta block
    // a little room around (1 cm steps up to ~650 m of range)
    mn = std::floor(mn - 1.0f);
    mx = std::ceil(mx + 1.0f);
    std::error_code ec;
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
    const std::filesystem::path temp = file.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (error) *error = "cannot write " + file.string();
            return false;
        }
        out.write(kMagic, 6);
        put(out, kFileVersion);
        put(out, uint8_t{0});
        put(out, resolution_);
        put(out, paintResolution_);
        put(out, size_);
        put(out, mn);
        put(out, mx);
        uint32_t baseMask = 0, finalMask = 0;
        auto used = [](const std::vector<uint8_t>& plane) { return std::any_of(plane.begin(), plane.end(), [](uint8_t v) { return v != 0; }); };
        for (uint32_t p = 0; p < kPlanes; ++p) {
            if (used(basePaint_[p])) baseMask |= 1u << p;
            if (used(finalPaint_[p])) finalMask |= 1u << p;
        }
        put(out, baseMask);
        put(out, finalMask);
        putAll(out, quantized(generated_, mn, mx));
        put(out, deltaMin);
        put(out, deltaMax);
        if (deltaMax > deltaMin) {
            std::vector<float> delta(base_.size());
            for (size_t i = 0; i < base_.size(); ++i) delta[i] = base_[i] - generated_[i];
            putAll(out, quantized(delta, deltaMin, deltaMax));
        }
        putAll(out, quantized(final_, mn, mx));
        putAll(out, packedBits(holes_));
        for (uint32_t p = 0; p < kPlanes; ++p)
            if (baseMask & (1u << p)) out.write(reinterpret_cast<const char*>(basePaint_[p].data()), static_cast<std::streamsize>(basePaint_[p].size()));
        for (uint32_t p = 0; p < kPlanes; ++p)
            if (finalMask & (1u << p)) out.write(reinterpret_cast<const char*>(finalPaint_[p].data()), static_cast<std::streamsize>(finalPaint_[p].size()));
        if (!out) {
            if (error) *error = "cannot write " + file.string();
            return false;
        }
    }
    if (!replaceFile(temp, file, error)) return false;
    fileMin_ = mn;
    fileMax_ = mx;
    // the masks next to it (or none)
    const std::filesystem::path masksPath = masksFile(file);
    if (masks_.empty()) {
        std::filesystem::remove(masksPath, ec);
    } else {
        std::ofstream out(masksPath, std::ios::binary | std::ios::trunc);
        out.write(kMasksMagic, 6);
        put(out, kMasksVersion);
        put(out, paintResolution_);
        put(out, static_cast<uint32_t>(masks_.size()));
        for (const TerrainMask& m : masks_) {
            put(out, static_cast<uint32_t>(m.name.size()));
            out.write(m.name.data(), static_cast<std::streamsize>(m.name.size()));
            out.write(reinterpret_cast<const char*>(m.values.data()), static_cast<std::streamsize>(m.values.size()));
        }
        if (!out) {
            if (error) *error = "cannot write " + masksPath.string();
            return false;
        }
    }
    dirty_ = false;
    return true;
}

bool TerrainData::load(const std::filesystem::path& file, std::string* error, bool runtimeOnly) {
    vfs::IStream in(file);
    if (!in) {
        if (error) *error = "cannot open " + file.string();
        return false;
    }
    Header header;
    if (!readHeader(in, header)) {
        if (error) *error = file.string() + ": not a terrain file (or a newer version)";
        return false;
    }
    const uint8_t version = header.version;
    const uint32_t res = header.resolution, paintRes = header.paintResolution, baseMask = header.baseMask, finalMask = header.finalMask;
    const float size = header.size, mn = header.minHeight, mx = header.maxHeight;
    const bool finalOnly = (header.flags & kFinalOnly) != 0;
    if (finalOnly) runtimeOnly = true;  // there is nothing to edit in it
    const size_t n = size_t{res} * res;
    const float range = mx - mn;
    std::vector<uint16_t> q(n);
    auto readHeights = [&](std::vector<float>& dst) {
        in.read(reinterpret_cast<char*>(q.data()), static_cast<std::streamsize>(n * 2));
        dst.resize(n);
        for (size_t i = 0; i < n; ++i) dst[i] = mn + static_cast<float>(q[i]) / 65535.0f * range;
    };
    resolution_ = res;
    paintResolution_ = paintRes;
    fileMin_ = mn;
    fileMax_ = mx;
    size_ = size;
    leaves_ = (res - 1) / kLeafCells;
    // generated (version 1: the base heights; they become the generated layer, with no delta)
    if (runtimeOnly) {
        generated_.clear();
        if (!finalOnly) in.seekg(static_cast<std::streamoff>(n * 2), std::ios::cur);
    } else {
        readHeights(generated_);
    }
    base_ = generated_;
    if (version >= 2 && !finalOnly) {
        float deltaMin = 0.0f, deltaMax = 0.0f;
        get(in, deltaMin);
        get(in, deltaMax);
        if (deltaMax > deltaMin) {
            if (runtimeOnly) {
                in.seekg(static_cast<std::streamoff>(n * 2), std::ios::cur);
            } else {
                in.read(reinterpret_cast<char*>(q.data()), static_cast<std::streamsize>(n * 2));
                for (size_t i = 0; i < n; ++i) base_[i] += deltaMin + static_cast<float>(q[i]) / 65535.0f * (deltaMax - deltaMin);
            }
        }
    }
    readHeights(final_);
    std::vector<uint8_t> bits((n + 7) / 8);
    in.read(reinterpret_cast<char*>(bits.data()), static_cast<std::streamsize>(bits.size()));
    holes_.assign(n, 0);
    for (size_t i = 0; i < n; ++i) holes_[i] = (bits[i / 8] >> (i % 8)) & 1u;
    const size_t planeBytes = size_t{paintRes} * paintRes * 4;
    for (uint32_t p = 0; p < kPlanes; ++p) {
        if (runtimeOnly) {
            basePaint_[p].clear();
            if (baseMask & (1u << p)) in.seekg(static_cast<std::streamoff>(planeBytes), std::ios::cur);
            continue;
        }
        basePaint_[p].assign(planeBytes, 0);
        if (baseMask & (1u << p)) in.read(reinterpret_cast<char*>(basePaint_[p].data()), static_cast<std::streamsize>(planeBytes));
    }
    for (uint32_t p = 0; p < kPlanes; ++p) {
        finalPaint_[p].clear();
        if (runtimeOnly && !(finalMask & (1u << p))) continue;  // nothing painted there: no memory for it
        finalPaint_[p].assign(planeBytes, 0);
        if (finalMask & (1u << p)) in.read(reinterpret_cast<char*>(finalPaint_[p].data()), static_cast<std::streamsize>(planeBytes));
    }
    if (!in) {
        if (error) *error = file.string() + ": truncated";
        resolution_ = 0;
        return false;
    }
    runtimeOnly_ = runtimeOnly;
    // the masks (edit time only; a missing or unreadable file: no masks)
    masks_.clear();
    if (!runtimeOnly) {
        vfs::IStream m(masksFile(file));
        char mmagic[6] = {};
        uint8_t mversion = 0;
        uint32_t mres = 0, count = 0;
        m.read(mmagic, 6);
        if (m && std::memcmp(mmagic, kMasksMagic, 6) == 0 && get(m, mversion) && mversion == kMasksVersion && get(m, mres) && mres == paintRes &&
            get(m, count) && count <= 256) {
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t length = 0;
                if (!get(m, length) || length > 256) break;
                TerrainMask mask;
                mask.name.resize(length);
                m.read(mask.name.data(), length);
                mask.values.resize(size_t{paintRes} * paintRes);
                m.read(reinterpret_cast<char*>(mask.values.data()), static_cast<std::streamsize>(mask.values.size()));
                if (!m) break;
                masks_.push_back(std::move(mask));
            }
        }
    }
    finalChangedAll();
    dirty_ = false;
    return true;
}

bool TerrainData::readInfo(const std::filesystem::path& file, FileInfo& info, std::string* error) {
    vfs::IStream in(file);
    Header h;
    if (!in || !readHeader(in, h)) {
        if (error) *error = file.string() + (in ? ": not a terrain file (or a newer version)" : ": cannot be read");
        return false;
    }
    info = {h.resolution, h.paintResolution, h.size, h.minHeight, h.maxHeight};
    return true;
}

bool TerrainData::saveFinal(const std::filesystem::path& file, float minHeight, float maxHeight, std::string* error) const {
    if (!valid()) {
        if (error) *error = "empty terrain";
        return false;
    }
    std::error_code ec;
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
    const std::filesystem::path temp = file.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(kMagic, 6);
        put(out, kFileVersion);
        put(out, kFinalOnly);
        put(out, resolution_);
        put(out, paintResolution_);
        put(out, size_);
        put(out, minHeight);
        put(out, maxHeight);
        uint32_t finalMask = 0;
        for (uint32_t p = 0; p < kPlanes; ++p)
            if (std::any_of(finalPaint_[p].begin(), finalPaint_[p].end(), [](uint8_t v) { return v != 0; })) finalMask |= 1u << p;
        put(out, uint32_t{0});
        put(out, finalMask);
        putAll(out, quantized(final_, minHeight, maxHeight));
        putAll(out, packedBits(holes_));
        for (uint32_t p = 0; p < kPlanes; ++p)
            if (finalMask & (1u << p)) putAll(out, finalPaint_[p]);
        if (!out) {
            if (error) *error = "cannot write " + file.string();
            return false;
        }
    }
    return replaceFile(temp, file, error);
}

// ================================================================================ coarser copies

uint32_t TerrainData::lodCount(uint32_t resolution) {
    uint32_t n = 1;
    while (((resolution - 1) >> n) + 1 >= kMinResolution) ++n;
    return n;
}

TerrainData TerrainData::lod(uint32_t level) const {
    TerrainData out;
    if (!valid()) return out;
    level = std::min(level, lodCount(resolution_) - 1);
    const uint32_t step = 1u << level;
    out.resolution_ = ((resolution_ - 1) >> level) + 1;
    out.size_ = size_;
    out.leaves_ = (out.resolution_ - 1) / kLeafCells;
    out.runtimeOnly_ = true;
    out.fileMin_ = fileMin_;
    out.fileMax_ = fileMax_;
    const uint32_t n = out.resolution_;
    out.final_.resize(size_t{n} * n);
    out.holes_.resize(size_t{n} * n);
    out.paintResolution_ = paintResolution_ / lodBlock(level);
    copyToLod(out, level, {0, 0, static_cast<int>(resolution_), static_cast<int>(resolution_)},
              {0, 0, static_cast<int>(paintResolution_), static_cast<int>(paintResolution_)});
    out.finalChangedAll();
    out.dirty_ = false;
    return out;
}

// Texels a side of this terrain's paint that one of a coarser copy covers.
uint32_t TerrainData::lodBlock(uint32_t level) const {
    uint32_t block = 1u << level;
    while (block > 1 && (paintResolution_ % block != 0 || paintResolution_ / block < 32)) block /= 2;
    return block;
}

void TerrainData::copyToLod(TerrainData& out, uint32_t level, const TerrainRect& samples, const TerrainRect& texels) const {
    const uint32_t step = 1u << level, n = out.resolution_;
    const auto up = [](int v, uint32_t by) { return (static_cast<uint32_t>(v) + by - 1) / by; };
    if (!samples.empty())
        for (uint32_t z = up(samples.z0, step); z < n && z * step < static_cast<uint32_t>(samples.z1); ++z)
            for (uint32_t x = up(samples.x0, step); x < n && x * step < static_cast<uint32_t>(samples.x1); ++x) {
                const size_t from = size_t{z} * step * resolution_ + size_t{x} * step, to = size_t{z} * n + x;
                out.final_[to] = final_[from];
                out.holes_[to] = holes_[from];
            }
    if (texels.empty()) return;
    // paint: the average of the texels a coarser one covers
    const uint32_t block = lodBlock(level), pn = out.paintResolution_, count = block * block;
    const uint32_t x0 = static_cast<uint32_t>(texels.x0) / block, z0 = static_cast<uint32_t>(texels.z0) / block;
    const uint32_t x1 = std::min(pn, up(texels.x1, block)), z1 = std::min(pn, up(texels.z1, block));
    for (uint32_t p = 0; p < kPlanes; ++p) {
        const std::vector<uint8_t>& src = finalPaint_[p];
        std::vector<uint8_t>& dst = out.finalPaint_[p];
        if (dst.empty()) {
            if (std::none_of(src.begin(), src.end(), [](uint8_t v) { return v != 0; })) continue;
            dst.resize(size_t{pn} * pn * 4);
        }
        for (uint32_t z = z0; z < z1; ++z)
            for (uint32_t x = x0; x < x1; ++x) {
                uint32_t sum[4] = {};
                for (uint32_t bz = 0; bz < block; ++bz) {
                    const uint8_t* row = &src[(size_t{z * block + bz} * paintResolution_ + size_t{x} * block) * 4];
                    for (uint32_t bx = 0; bx < block; ++bx)
                        for (uint32_t c = 0; c < 4; ++c) sum[c] += row[bx * 4 + c];
                }
                for (uint32_t c = 0; c < 4; ++c) dst[(size_t{z} * pn + x) * 4 + c] = static_cast<uint8_t>((sum[c] + count / 2) / count);
            }
    }
}

void TerrainData::updateLod(TerrainData& copy, uint32_t level, const TerrainRect& samples, const TerrainRect& texels) const {
    if (level == 0 || copy.resolution_ != ((resolution_ - 1) >> level) + 1 || copy.paintResolution_ != paintResolution_ / lodBlock(level)) return;
    copyToLod(copy, level, samples, texels);
    const auto coarser = [](const TerrainRect& r, int by) { return r.empty() ? TerrainRect{} : TerrainRect{r.x0 / by, r.z0 / by, (r.x1 + by - 1) / by, (r.z1 + by - 1) / by}; };
    copy.finalChanged(coarser(samples, 1 << level), coarser(texels, static_cast<int>(lodBlock(level))));
    copy.dirty_ = false;
}

bool TerrainData::setEmptyPaintResolution(uint32_t resolution) {
    if (paintPlanes() != 0 || !masks_.empty() || resolution < 32) return false;
    if (resolution == paintResolution_) return true;
    paintResolution_ = resolution;
    ++version_;
    changes_.clear();
    oldestKnown_ = version_;
    return true;
}

uint32_t TerrainData::paintPlanes() const {
    uint32_t n = kPlanes;
    while (n > 0 && finalPaint_[n - 1].empty()) --n;
    return n;
}

bool TerrainData::writeCollision(const std::filesystem::path& file, std::string* error) const {
    HeightFieldCollision hf;
    hf.samples = resolution_;
    hf.cellSize = cellSize();
    hf.heights = final_;
    for (size_t i = 0; i < hf.heights.size(); ++i)
        if (holes_[i]) hf.heights[i] = kHeightFieldHole;
    return writeHeightFieldCollision(file, hf, error);
}

}  // namespace me
