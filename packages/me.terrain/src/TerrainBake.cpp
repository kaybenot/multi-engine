// Terrains as a bake of the scene's light sees them: a mesh of their final heights, no finer than asked for, without the
// holes, and one picture of their color (the layers where the material puts them, each with its average color).
#include "TerrainBake.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/assets/AssetManager.h"
#include "me/assets/Material.h"
#include "me/assets/Texture.h"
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

}  // namespace

void terrainBakeGeometry(const World& world, const BakeRegion& region, std::vector<BakeGeometry>& out) {
    const ComponentHandle<Terrain> terrain(world.registry(), "MultiEngine.Terrain");
    if (!terrain) return;
    TerrainStore& store = TerrainStore::instance();
    for (const EntityId e : world.entitiesWith(terrain.id)) {
        const Terrain& c = *world.get(terrain, e);
        const auto* transform = world.get<Transform>(e);
        if (!c.data || !transform) continue;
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

        const std::shared_ptr<TerrainMaterial> material = store.material(c.material);
        if (material && !material->layers.empty()) {
            std::vector<Vec3> colors;
            for (const TerrainLayer& l : material->layers) colors.push_back(layerColor(l));
            g.colorWidth = g.colorHeight = kColorSize;
            g.color.reserve(size_t{kColorSize} * kColorSize * 4);
            for (uint32_t y = 0; y < kColorSize; ++y)
                for (uint32_t x = 0; x < kColorSize; ++x) {
                    const float px = (static_cast<float>(x) + 0.5f) / kColorSize * full->size(), pz = (static_cast<float>(y) + 0.5f) / kColorSize * full->size();
                    float painted[TerrainData::kMaxLayers] = {}, weights[TerrainMaterial::kMaxLayers] = {};
                    full->paintWeights(px, pz, painted);
                    // (the noise of the rules goes on across terrains: world meters)
                    material->layerWeights(full->height(px, pz), full->normal(px, pz), full->curvature(px, pz), transform->position.x + px, transform->position.z + pz,
                                           painted, weights);
                    Vec3 sum;
                    for (size_t l = 0; l < colors.size() && l < TerrainMaterial::kMaxLayers; ++l) sum = sum + colors[l] * weights[l];
                    const auto encode = [](float v) { return static_cast<uint8_t>(std::clamp(linearToSrgb(v), 0.0f, 1.0f) * 255.0f + 0.5f); };
                    g.color.insert(g.color.end(), {encode(sum.x), encode(sum.y), encode(sum.z), 255});
                }
        }
        out.push_back(std::move(g));
    }
}

}  // namespace me
