#include "me/terrain/TerrainComponents.h"

#include <cstddef>
#include <string>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/world/ComponentRegistry.h"

namespace me {

void registerTerrainComponents(ComponentRegistry& registry) {
    // Every client draws and collides with the terrains: the component goes to everyone.
    registry.add<Terrain>(kTerrainName, {
                                            ME_FIELD_ASSET(Terrain, data, Reliable, ME_ASSET_TYPE(Terrain)),
                                            ME_FIELD_ASSET(Terrain, material, Reliable, ME_ASSET_TYPE(TerrainMaterial)),
                                            ME_FIELD(Terrain, detail, Float, Reliable),
                                            ME_FIELD(Terrain, castShadows, UInt, Reliable),
                                            ME_FIELD(Terrain, collision, UInt, Reliable),
                                            ME_FIELD(Terrain, friction, Float, Reliable),
                                            ME_FIELD(Terrain, layers, UInt, Reliable),
                                            ME_FIELD(Terrain, generator, String, Reliable),
                                            ME_FIELD_ASSET(Terrain, generatorAsset, Reliable, 0),
                                            ME_FIELD(Terrain, generatorSeed, UInt, Reliable),
                                            ME_FIELD(Terrain, generatorAuto, UInt, None),
                                        });
    registry.setAlwaysRelevant(kTerrainName);
    registry.setServerStatic(kTerrainName);  // Static terrain: the server keeps it (collision, height queries)
    registry.add<TerrainWorld>(kTerrainWorldName, {
                                                      ME_FIELD(TerrainWorld, size, Float, Reliable),
                                                      ME_FIELD(TerrainWorld, resolution, UInt, Reliable),
                                                      ME_FIELD(TerrainWorld, minHeight, Float, Reliable),
                                                      ME_FIELD(TerrainWorld, maxHeight, Float, Reliable),
                                                      ME_FIELD(TerrainWorld, serverDistance, Float, None),
                                                      ME_FIELD(TerrainWorld, clientDistance, Float, Reliable),
                                                      ME_FIELD(TerrainWorld, extent, Float, Reliable),
                                                  });
    registry.setAlwaysRelevant(kTerrainWorldName);
    registry.setServerStatic(kTerrainWorldName);
    registry.add<TerrainAnchor>(kTerrainAnchorName, {ME_FIELD(TerrainAnchor, radius, Float, None)});
    registry.add<GeneratedTerrainTile>(kGeneratedTerrainTileName, {});
    registry.setUnsaved(kGeneratedTerrainTileName);
    std::vector<FieldDesc> patch{
        ME_FIELD(TerrainPatch, version, UInt, Reliable),
        ME_FIELD(TerrainPatch, cell, Float, Reliable),
        ME_FIELD(TerrainPatch, step, Float, Reliable),
        ME_FIELD(TerrainPatch, ground, Raw, Reliable),
    };
    for (uint32_t i = 0; i < TerrainPatch::kBlocks; ++i) {
        constexpr uint32_t heights = sizeof(TerrainPatch::heights[0]), paint = sizeof(TerrainPatch::paint[0]);
        patch.push_back({"heights" + std::to_string(i), static_cast<uint32_t>(offsetof(TerrainPatch, heights)) + i * heights, heights, FieldKind::Raw, SyncMode::Reliable});
        patch.push_back({"paint" + std::to_string(i), static_cast<uint32_t>(offsetof(TerrainPatch, paint)) + i * paint, paint, FieldKind::Raw, SyncMode::Reliable});
    }
    registry.add<TerrainPatch>(kTerrainPatchName, std::move(patch));
    // Volumes only matter to the editor (it bakes them): never sent.
    registry.add<TerrainVolume>(kTerrainVolumeName, {
                                                        ME_FIELD(TerrainVolume, shape, UInt, None),
                                                        ME_FIELD(TerrainVolume, blend, UInt, None),
                                                        ME_FIELD(TerrainVolume, size, Vec3, None),
                                                        ME_FIELD(TerrainVolume, falloff, Float, None),
                                                        ME_FIELD(TerrainVolume, slope, Float, None),
                                                        ME_FIELD(TerrainVolume, strength, Float, None),
                                                        ME_FIELD(TerrainVolume, noise, Float, None),
                                                        ME_FIELD(TerrainVolume, noiseScale, Float, None),
                                                        ME_FIELD(TerrainVolume, seed, UInt, None),
                                                        ME_FIELD(TerrainVolume, step, Float, None),
                                                        ME_FIELD(TerrainVolume, width, Float, None),
                                                        ME_FIELD(TerrainVolume, paintLayer, Int, None),
                                                        ME_FIELD(TerrainVolume, paintStrength, Float, None),
                                                        ME_FIELD(TerrainVolume, priority, Int, None),
                                                        ME_FIELD(TerrainVolume, ellipse, UInt, None),
                                                        ME_FIELD_ENTITY(TerrainVolume, spline, None),
                                                        ME_FIELD(TerrainVolume, pointCount, UInt, None),
                                                        ME_FIELD(TerrainVolume, points, Raw, None),
                                                    });
    // where the editor lists them (Add Component, the Component menu); editor metadata only
    registry.setCategory(kTerrainName, "Terrain");
    registry.setCategory(kTerrainWorldName, "Terrain");
    registry.setCategory(kTerrainAnchorName, "Terrain");
    registry.setCategory(kTerrainVolumeName, "Terrain");
}

const char* terrainShapeName(TerrainShape shape) {
    switch (shape) {
        case TerrainShape::Plateau: return "Plateau";
        case TerrainShape::Ramp: return "Ramp";
        case TerrainShape::Road: return "Road";
        case TerrainShape::River: return "River Bed";
        case TerrainShape::Hill: return "Hill";
        case TerrainShape::Mountain: return "Mountain";
        case TerrainShape::Crater: return "Crater";
        case TerrainShape::Ridge: return "Ridge";
        case TerrainShape::Valley: return "Valley";
        case TerrainShape::Terraces: return "Terraces";
        case TerrainShape::Noise: return "Noise";
        case TerrainShape::Smooth: return "Smooth";
        default: return "?";
    }
}

TerrainBlend effectiveBlend(const TerrainVolume& v) {
    const auto blend = static_cast<TerrainBlend>(v.blend);
    if (blend != TerrainBlend::Auto && v.blend <= static_cast<uint32_t>(TerrainBlend::Add)) return blend;
    switch (static_cast<TerrainShape>(v.shape)) {
        case TerrainShape::Plateau:
        case TerrainShape::Ramp:
        case TerrainShape::Road: return TerrainBlend::Set;
        case TerrainShape::River: return TerrainBlend::Lower;
        default: return TerrainBlend::Add;
    }
}

TerrainVolume defaultVolume(TerrainShape shape) {
    TerrainVolume v;
    v.shape = static_cast<uint32_t>(shape);
    switch (shape) {
        case TerrainShape::Plateau:
            v.size = {30.0f, 0.0f, 30.0f};
            v.falloff = 4.0f;
            v.slope = 30.0f;
            v.ellipse = 0;
            break;
        case TerrainShape::Ramp:
            v.size = {8.0f, 6.0f, 24.0f};
            v.falloff = 3.0f;
            v.slope = 35.0f;
            v.ellipse = 0;
            break;
        case TerrainShape::Road:
            v.width = 7.0f;
            v.falloff = 3.0f;
            v.slope = 30.0f;
            v.size = {0.0f, 0.0f, 0.0f};
            v.pointCount = 3;
            v.points[0] = {-30.0f, 0.0f, 0.0f};
            v.points[1] = {0.0f, 0.0f, 10.0f};
            v.points[2] = {30.0f, 0.0f, 0.0f};
            break;
        case TerrainShape::River:
            v.width = 10.0f;
            v.falloff = 6.0f;
            v.slope = 25.0f;
            v.size = {0.0f, 3.0f, 0.0f};
            v.pointCount = 3;
            v.points[0] = {-40.0f, 0.0f, 0.0f};
            v.points[1] = {0.0f, 0.0f, -12.0f};
            v.points[2] = {40.0f, 0.0f, 0.0f};
            break;
        case TerrainShape::Hill:
            v.size = {60.0f, 12.0f, 60.0f};
            v.noise = 0.3f;
            v.noiseScale = 20.0f;
            break;
        case TerrainShape::Mountain:
            v.size = {220.0f, 90.0f, 220.0f};
            v.noise = 0.7f;
            v.noiseScale = 45.0f;
            break;
        case TerrainShape::Crater:
            v.size = {60.0f, 10.0f, 60.0f};
            v.noise = 0.3f;
            break;
        case TerrainShape::Ridge:
            v.size = {40.0f, 18.0f, 140.0f};
            v.noise = 0.4f;
            v.ellipse = 0;
            break;
        case TerrainShape::Valley:
            v.size = {70.0f, 14.0f, 160.0f};
            v.noise = 0.3f;
            v.ellipse = 0;
            break;
        case TerrainShape::Terraces:
            v.size = {60.0f, 0.0f, 60.0f};
            v.step = 4.0f;
            v.falloff = 8.0f;
            break;
        case TerrainShape::Noise:
            v.size = {60.0f, 4.0f, 60.0f};
            v.noiseScale = 10.0f;
            v.falloff = 10.0f;
            break;
        case TerrainShape::Smooth:
            v.size = {30.0f, 0.0f, 30.0f};
            v.step = 3.0f;
            v.falloff = 6.0f;
            break;
        default: break;
    }
    return v;
}

}  // namespace me
