// Terrains as a bake of the scene's light sees them: a mesh of their final heights, no finer than asked for, without the
// holes, and one picture of their color (the layers where the material puts them, each with its average color).
#include "TerrainBake.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <tuple>

#include "me/assets/AssetManager.h"
#include "me/assets/Material.h"
#include "me/assets/Texture.h"
#include "me/terrain/LiveTerrains.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainStore.h"
#include "me/world/Builtins.h"

namespace me {
namespace {

constexpr uint32_t kColorSize = 256;  // texels a side: reflected light needs no more

Vec3 linearColor(uint32_t rgba8) {
    const auto c = [&](int shift) { return srgbToLinear(static_cast<float>((rgba8 >> shift) & 255) / 255.0f); };
    return {c(0), c(8), c(16)};
}

// The average of a layer's texture times its tint.
Vec3 layerColor(const TerrainLayer& layer) {
    const Vec3 tint = linearColor(layer.color);
    if (!layer.albedo) return tint;
    const auto texture = AssetManager::instance().get<TextureData>(layer.albedo);
    if (!texture || texture->mips.empty()) return tint;
    const std::vector<uint8_t> pixels = texturePixels(*texture, texture->mips.size() - 1);  // the 1 x 1 copy
    if (pixels.size() != 4) return tint;
    uint32_t texel;
    std::memcpy(&texel, pixels.data(), 4);
    const Vec3 c = linearColor(texel);
    return {tint.x * c.x, tint.y * c.y, tint.z * c.z};
}

// Vertex rows [x0, x1] x [z0, z1] of the terrain.
std::shared_ptr<const MeshData> meshOf(const TerrainData& t, uint32_t x0, uint32_t z0, uint32_t x1, uint32_t z1) {
    auto mesh = std::make_shared<MeshData>();
    const float cell = t.cellSize(), inv = 1.0f / t.size();
    const uint32_t w = x1 - x0 + 1, h = z1 - z0 + 1;
    mesh->vertices.reserve(size_t{w} * h);
    for (uint32_t z = z0; z <= z1; ++z)
        for (uint32_t x = x0; x <= x1; ++x) {
            const float px = static_cast<float>(x) * cell, pz = static_cast<float>(z) * cell;
            const Vec3 n = t.normal(px, pz);
            mesh->vertices.push_back({{px, t.heightAt(static_cast<int>(x), static_cast<int>(z)), pz}, {n.x, n.y, n.z}, 0xFFFFFFFFu, {px * inv, pz * inv}});
        }
    mesh->indices.reserve(size_t{w - 1} * (h - 1) * 6);
    for (uint32_t z = 0; z + 1 < h; ++z)
        for (uint32_t x = 0; x + 1 < w; ++x) {
            const int sx = static_cast<int>(x0 + x), sz = static_cast<int>(z0 + z);
            if (t.holeAt(sx, sz) || t.holeAt(sx + 1, sz) || t.holeAt(sx, sz + 1) || t.holeAt(sx + 1, sz + 1)) continue;
            const uint32_t i = z * w + x;  // split along (0, 0) - (1, 1), as everywhere (TerrainData::height)
            for (const uint32_t v : {i, i + w + 1, i + 1, i, i + w, i + w + 1}) mesh->indices.push_back(v);
        }
    computeBounds(*mesh);
    return mesh;
}

// The picture of a square of the terrain (its corner and side in m).
void colorOf(BakeGeometry& g, const TerrainData& t, const std::shared_ptr<const TerrainMaterial>& material, const WorldPosition& corner, float left, float top,
             float side, uint32_t texels) {
    if (!material || material->layers.empty()) return;
    std::vector<Vec3> colors;
    for (const TerrainLayer& l : material->layers) colors.push_back(layerColor(l));
    g.colorWidth = g.colorHeight = texels;
    g.color.reserve(size_t{texels} * texels * 4);
    for (uint32_t y = 0; y < texels; ++y)
        for (uint32_t x = 0; x < texels; ++x) {
            const float px = left + (static_cast<float>(x) + 0.5f) / static_cast<float>(texels) * side, pz = top + (static_cast<float>(y) + 0.5f) / static_cast<float>(texels) * side;
            float painted[TerrainData::kMaxLayers] = {}, weights[TerrainMaterial::kMaxLayers] = {};
            t.paintWeights(px, pz, painted);
            // (the noise of the rules goes on across terrains: world meters)
            material->layerWeights(t.height(px, pz), t.normal(px, pz), t.curvature(px, pz), corner.x + px, corner.z + pz, painted, weights);
            Vec3 sum;
            for (size_t l = 0; l < colors.size() && l < TerrainMaterial::kMaxLayers; ++l) sum = sum + colors[l] * weights[l];
            const auto encode = [](float v) { return static_cast<uint8_t>(std::clamp(linearToSrgb(v), 0.0f, 1.0f) * 255.0f + 0.5f); };
            g.color.insert(g.color.end(), {encode(sum.x), encode(sum.y), encode(sum.z), 255});
        }
}

// ================================================================================ pieces, for a running game

constexpr uint32_t kPieceCells = 64;    // of the bake, a side
constexpr uint32_t kPieceTexels = 32;

uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 32);
}

struct Piece {
    uint32_t x = 0, z = 0;       // its corner, in samples of the terrain
    uint32_t step = 1;           // samples a cell
    uint32_t cells = 0;          // a side
};

// What the mesh and the color of a piece are made from. A number per piece is kept while the terrain has the same version.
uint64_t stampOf(const TerrainData& t, uint64_t asset, uint64_t materialStamp, const Piece& p) {
    struct Known {
        const TerrainData* data = nullptr;
        uint64_t version = 0, stamp = 0;
    };
    static std::mutex mutex;
    static std::map<std::tuple<uint64_t, uint32_t, uint32_t, uint32_t>, Known> all;
    std::lock_guard lock(mutex);
    if (all.size() > 65536) all.clear();
    Known& known = all[{asset, p.x, p.z, p.step}];
    if (known.data != &t || known.version != t.version()) {
        const uint32_t side = p.cells * p.step + 1, res = t.resolution();
        uint64_t h = mix(mix(mix(0x7E44A1, asset), (uint64_t{p.x} << 32) | p.z), (uint64_t{p.step} << 32) | p.cells);
        for (uint32_t z = p.z; z < p.z + side; ++z) {
            const float* row = t.heights().data() + size_t{z} * res + p.x;
            for (uint32_t x = 0; x < side; ++x) {
                uint32_t bits;
                std::memcpy(&bits, row + x, 4);
                h = mix(h, bits);
            }
            if (!t.holes().empty())
                for (uint32_t x = 0; x < side; ++x)
                    if (t.holes()[size_t{z} * res + p.x + x]) h = mix(h, x + 1);
        }
        const TerrainRect paint = t.paintRectOf({static_cast<int>(p.x), static_cast<int>(p.z), static_cast<int>(p.x + side), static_cast<int>(p.z + side)})
                                      .clamped(static_cast<int>(t.paintResolution()), static_cast<int>(t.paintResolution()));
        for (uint32_t plane = 0; plane < t.paintPlanes(); ++plane)
            for (int z = paint.z0; z < paint.z1; ++z)
                for (int x = paint.x0; x < paint.x1; ++x) {
                    uint32_t texel;
                    std::memcpy(&texel, t.paint(true, plane) + (size_t(z) * t.paintResolution() + size_t(x)) * 4, 4);
                    h = mix(h, texel);
                }
        known = {&t, t.version(), h};
    }
    return mix(known.stamp, materialStamp) | 1;
}

void makePiece(BakeGeometry& g, const TerrainData& t, const std::shared_ptr<const TerrainMaterial>& material, const WorldPosition& corner, const Piece& p) {
    auto mesh = std::make_shared<MeshData>();
    const float cell = t.cellSize();
    const uint32_t w = p.cells + 1;
    mesh->vertices.reserve(size_t{w} * w);
    // (counted from the piece's corner on the ground, the heights from the terrain)
    for (uint32_t z = 0; z < w; ++z)
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t sx = p.x + x * p.step, sz = p.z + z * p.step;
            const Vec3 n = t.normal(static_cast<float>(sx) * cell, static_cast<float>(sz) * cell);
            const auto at = [&](uint32_t i) { return static_cast<float>(i * p.step) * cell; };
            const float share = 1.0f / static_cast<float>(p.cells);
            mesh->vertices.push_back({{at(x), t.heightAt(static_cast<int>(sx), static_cast<int>(sz)), at(z)}, {n.x, n.y, n.z}, 0xFFFFFFFFu,
                                      {static_cast<float>(x) * share, static_cast<float>(z) * share}});
        }
    const auto open = [&](uint32_t x, uint32_t z) {  // a hole anywhere in the cell
        if (t.holes().empty()) return false;
        for (uint32_t b = 0; b <= p.step; ++b)
            for (uint32_t a = 0; a <= p.step; ++a)
                if (t.holeAt(static_cast<int>(p.x + x * p.step + a), static_cast<int>(p.z + z * p.step + b))) return true;
        return false;
    };
    mesh->indices.reserve(size_t{p.cells} * p.cells * 6);
    for (uint32_t z = 0; z < p.cells; ++z)
        for (uint32_t x = 0; x < p.cells; ++x) {
            if (open(x, z)) continue;
            const uint32_t i = z * w + x;  // split along (0, 0) - (1, 1), as everywhere (TerrainData::height)
            for (const uint32_t v : {i, i + w + 1, i + 1, i, i + w, i + w + 1}) mesh->indices.push_back(v);
        }
    computeBounds(*mesh);
    g.mesh = mesh;
    colorOf(g, t, material, corner, static_cast<float>(p.x) * cell, static_cast<float>(p.z) * cell, static_cast<float>(p.cells * p.step) * cell, kPieceTexels);
}

void pieces(EntityId entity, const Terrain& c, const WorldPosition& position, const BakeRegion& region, std::vector<BakeGeometry>& out) {
    TerrainStore& store = TerrainStore::instance();
    const std::shared_ptr<const TerrainData> data = store.request(c.data);
    if (!data || !data->valid()) {
        if (region.missing) *region.missing = true;
        return;
    }
    const std::shared_ptr<const TerrainMaterial> material = store.material(c.material);
    Piece p;
    const uint32_t cells = data->resolution() - 1;  // (a power of two)
    while (p.step * 2 <= cells / 32 && data->cellSize() * static_cast<float>(p.step * 2) <= region.groundCell) p.step *= 2;
    p.cells = std::min(kPieceCells, cells / p.step);
    const float side = static_cast<float>(p.cells * p.step) * data->cellSize();
    const Vec3 corner = position - region.origin;
    const auto count = cells / (p.cells * p.step);
    const uint64_t materialStamp = mix(c.material, material ? material->version : 0);
    const auto first = [&](float from) { return region.range > 0.0f ? static_cast<uint32_t>(std::clamp(std::floor((-region.range - from) / side), 0.0f, static_cast<float>(count))) : 0u; };
    const auto end = [&](float from) { return region.range > 0.0f ? static_cast<uint32_t>(std::clamp(std::floor((region.range - from) / side) + 1.0f, 0.0f, static_cast<float>(count))) : count; };
    for (uint32_t z = first(corner.z); z < end(corner.z); ++z)
        for (uint32_t x = first(corner.x); x < end(corner.x); ++x) {
            p.x = x * p.cells * p.step;
            p.z = z * p.cells * p.step;
            BakeGeometry g;
            g.entity = entity;
            g.stamp = stampOf(*data, c.data, materialStamp, p);
            g.transform.m[3][0] = corner.x + static_cast<float>(x) * side;
            g.transform.m[3][1] = corner.y;
            g.transform.m[3][2] = corner.z + static_cast<float>(z) * side;
            if (!region.known || !region.known(g.stamp)) {
                // A terrain that is edited changes without a lock: its pieces are made at once. Others only change as live
                // copies, which wait for who reads them.
                if (store.editing() && !LiveTerrains::instance().has(c.data)) makePiece(g, *data, material, position, p);
                else
                    g.make = [data, material, position, p, asset = c.data](BakeGeometry& piece) {
                        const LiveTerrains::Reading reading = LiveTerrains::instance().reading(asset);
                        makePiece(piece, *data, material, position, p);
                    };
            }
            out.push_back(std::move(g));
        }
}

}  // namespace

void terrainBakeGeometry(const World& world, const BakeRegion& region, std::vector<BakeGeometry>& out) {
    const ComponentHandle<Terrain> terrain(world.registry(), "MultiEngine.Terrain");
    if (!terrain || !region.landscape) return;
    TerrainStore& store = TerrainStore::instance();
    for (const EntityId e : world.entitiesWith(terrain.id)) {
        const Terrain& c = *world.get(terrain, e);
        const auto* transform = world.get<Transform>(e);
        if (!c.data || !transform) continue;
        if (region.pieces) {
            pieces(e, c, transform->position, region, out);
            continue;
        }
        const TerrainInfo info = store.info(c.data);
        const Vec3 corner = transform->position - region.origin;
        if (region.range > 0.0f && info.valid() &&
            (corner.x > region.range || corner.z > region.range || corner.x + info.size < -region.range || corner.z + info.size < -region.range))
            continue;
        const std::shared_ptr<const TerrainData> full = store.data(c.data);
        if (!full || !full->valid()) continue;
        uint32_t level = 0;
        while (level + 1 < TerrainData::lodCount(full->resolution()) && full->cellSize() * static_cast<float>(2u << level) <= region.groundCell) ++level;
        const TerrainData coarse = level ? full->lod(level) : TerrainData();
        const TerrainData& t = level ? coarse : *full;

        // the part of it that is in range
        uint32_t x0 = 0, z0 = 0, x1 = t.resolution() - 1, z1 = x1;
        if (region.range > 0.0f) {
            const auto low = [&](float at) { return static_cast<uint32_t>(std::clamp(std::floor(at / t.cellSize()), 0.0f, static_cast<float>(t.resolution() - 2))); };
            x0 = low(-region.range - corner.x);
            z0 = low(-region.range - corner.z);
            x1 = std::min(low(region.range - corner.x) + 1, t.resolution() - 1);
            z1 = std::min(low(region.range - corner.z) + 1, t.resolution() - 1);
        }
        BakeGeometry g;
        g.entity = e;
        g.mesh = meshOf(t, x0, z0, x1, z1);
        g.transform.m[3][0] = corner.x;
        g.transform.m[3][1] = corner.y;
        g.transform.m[3][2] = corner.z;

        colorOf(g, *full, store.material(c.material), transform->position, 0.0f, 0.0f, full->size(), kColorSize);
        out.push_back(std::move(g));
    }
}

}  // namespace me
