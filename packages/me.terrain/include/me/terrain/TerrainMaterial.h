#pragma once
// The look of terrains (a .terrainmat file, JSON): up to 16 layers - each a set of textures
// (albedo, normal map and a mask map like HDRP's: R metallic, G occlusion, B height, A
// smoothness) with a tint, tiling, and a rule that says where the layer grows by itself.
//
// Layers form a stack: the top layer's rule takes what it wants, the next one down gets what is
// left, ..., and the bottom layer (index 0, the ground everywhere) gets the rest. A rule is the
// product of masks on the terrain's height (with jittered borders), slope, curvature (ridges vs
// gullies) and a noise pattern. Painting a layer (TerrainData's paint maps) overrides the rules
// where painted: weight = painted + (1 - all painted) x procedural.
//
// The renderer evaluates the same rules per pixel (shaders/terrain.slang, keep both in sync);
// layerWeights() here is what the server and C# see (Terrain.Sample: footstep sounds, effects).
//
// A rule may also depend on a mask of the terrain (TerrainData's masks, made by a generator: where
// water flows, where sediment lies, ...). Masks exist only in the editor, so such a layer is never
// evaluated by the renderer or the game: composing the terrain bakes the whole stack into the final
// paint wherever that layer shows (bakeMaskRules, TerrainVolumes.h). A mask the terrain does not
// have is ignored (the rule works as if it had no mask).
// When a pixel is drawn, the four strongest layers are blended by their heights (height
// blending), cliffs use triplanar mapping (layers marked so), and textures are mixed with a
// larger scale of themselves far away (no visible tiling).
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/core/Export.h"
#include "me/core/Math.h"

namespace me {

struct TerrainLayerRule {
    bool enabled = false;
    float heightMin = -100000.0f, heightMax = 100000.0f;  // meters above the terrain's Transform
    float heightFalloff = 10.0f;    // meters of blending at both borders
    float heightJitter = 0.0f;      // meters the borders wander (noise): natural snow lines
    float slopeMin = 0.0f, slopeMax = 90.0f;  // degrees
    float slopeFalloff = 5.0f;      // degrees
    float curvatureMin = -1.0f, curvatureMax = 1.0f;  // -1 ridges .. 0 flat / even slopes .. 1 gullies
    float curvatureFalloff = 0.1f;
    float noiseScale = 30.0f;       // meters: size of the noise pattern
    float noiseAmount = 0.0f;       // 0 = no noise, 1 = only where the noise is above the threshold
    float noiseThreshold = 0.5f;    // 0..1: higher = fewer, smaller patches
    float opacity = 1.0f;           // 0..1
    std::string mask;               // a terrain mask by name (empty: none)
    float maskMin = 0.5f, maskMax = 1.0f;  // where the mask's value (0..1) lets the layer grow
    float maskFalloff = 0.1f;
    float maskStrength = 1.0f;      // 0 = the mask does nothing, 1 = only where it allows
    bool usesMask() const { return enabled && !mask.empty(); }
};

struct TerrainLayer {
    std::string name = "Layer";
    uint64_t albedo = 0;            // texture assets (0: none, the tint alone)
    uint64_t normal = 0;
    uint64_t mask = 0;
    uint32_t color = 0xFFFFFFFFu;   // tint, sRGB RGBA8 (0xAABBGGRR)
    float tiling = 4.0f;            // meters per repeat of the textures
    float metallic = 0.0f;
    float smoothness = 0.2f;        // multiplied with the mask's alpha when there is a mask
    float normalStrength = 1.0f;
    float heightOffset = 0.0f;      // -1..1: pushes the layer up / down in height blending
    bool triplanar = false;         // cliffs (steeper than the material's triplanarSlope) without stretching
    TerrainLayerRule rule;
};

class ME_EXPORT TerrainMaterial {
public:
    static constexpr uint32_t kMaxLayers = 16;

    std::vector<TerrainLayer> layers;
    uint32_t textureSize = 1024;    // layer textures are resampled to this (texture arrays)
    float heightBlend = 0.35f;      // 0 = soft blending, 1 = sharp transitions along the textures' heights
    float triplanarSlope = 45.0f;   // degrees
    float distanceTiling = 0.35f;   // 0..1: how much of a 4x larger copy of the textures is mixed in far away
    float distanceStart = 35.0f;    // meters where the far mix begins
    float macroVariation = 0.25f;   // 0..1: large-scale brightness and hue variation
    float macroScale = 140.0f;      // meters
    uint64_t version = 1;           // in memory: bumped on every change (the renderer rebuilds what depends on it)

    // Grass, dirt, rock on slopes, snow on peaks: looks right without any texture.
    static TerrainMaterial defaultMaterial();

    nlohmann::json toJson() const;
    bool fromJson(const nlohmann::json& j, std::string* error = nullptr);
    bool save(const std::filesystem::path& file, std::string* error = nullptr) const;
    bool load(const std::filesystem::path& file, std::string* error = nullptr);

    // The procedural weight of each layer (before painting), summing to 1.
    // height: meters above the Transform; normal: unit; curvature: -1..1; x, z: world meters (the
    // noise patterns continue across neighboring terrains). masks: per layer the value of its rule's
    // mask there (0..1; negative: the terrain has no such mask, ignored); nullptr (game, renderer):
    // layers with a mask rule are left out - they are baked into the paint.
    void ruleWeights(float height, Vec3 normal, float curvature, float x, float z, float out[kMaxLayers], const float* masks = nullptr) const;
    // Final weights with the painted ones (TerrainData::paintWeights).
    void layerWeights(float height, Vec3 normal, float curvature, float x, float z, const float painted[kMaxLayers],
                      float out[kMaxLayers]) const;
    // The mask of one layer's rule alone (0..1). mask: that layer's mask value (see ruleWeights).
    float ruleMask(uint32_t layer, float height, float slopeDegrees, float curvature, float x, float z, const float* mask = nullptr) const;
    bool usesMasks() const;  // any layer's rule reads a mask
};

// The noise the rules use (the terrain shader has the same): fractal value noise in 0..1.
ME_EXPORT float terrainNoise(float x, float z, uint32_t seed);

}  // namespace me
