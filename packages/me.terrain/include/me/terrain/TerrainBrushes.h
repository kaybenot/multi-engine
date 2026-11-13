#pragma once
// Sculpting and painting brushes: they change the base data of a terrain (TerrainData), the
// editor then rebuilds the final data under the brush (composeTerrain, the volumes on top). One
// call is one dab at a point; the editor calls it as the mouse moves (every `spacing` x size
// meters) with the frame time, so the speed does not depend on the frame rate.
#include <cstdint>
#include <vector>

#include "me/core/Export.h"
#include "me/core/Math.h"
#include "me/terrain/TerrainData.h"

namespace me {

enum class BrushTool : uint32_t {
    Raise = 0,      // Shift: lower
    Lower,          // Shift: raise
    Smooth,         // Shift: sharpen
    Flatten,        // towards the target height (Ctrl+click picks it)
    SetHeight,      // to the target height at once
    Noise,          // fractal bumps (Shift: the opposite)
    Terrace,        // steps of `terraceStep` meters
    Erosion,        // hydraulic: rain carves gullies and leaves sediment below
    Thermal,        // loose material slides until no slope is steeper than `talus`
    Paint,          // a layer (Shift: removes it, the rules show again)
    RestoreAuto,    // removes painting: back to the material's rules
    Holes,          // cuts holes (Shift: fills them)
    Count
};

enum class BrushMask : uint32_t {
    Soft = 0,   // round, falloff by `hardness`
    Hard,       // round, a crisp edge
    Square,
    Noise,      // round, broken by noise
    Rocky,      // round, ridged noise (cracks, rock faces)
    Ring,       // a circle line
    Streaks,    // parallel streaks (turn the brush to aim them)
    Dots,       // scattered spots
    Texture,    // a texture's brightness (customMask)
    Count
};

enum class FlattenMode : uint32_t { Both = 0, RaiseOnly = 1, LowerOnly = 2 };

struct Brush {
    BrushTool tool = BrushTool::Raise;
    BrushMask mask = BrushMask::Soft;
    float size = 20.0f;          // diameter, meters
    float strength = 0.5f;       // 0..1
    float hardness = 0.3f;       // 0 = soft all the way to the center, 1 = crisp edge
    float rotation = 0.0f;       // degrees
    float spacing = 0.15f;       // between dabs, in brush sizes
    bool invert = false;         // Shift
    float targetHeight = 0.0f;   // flatten / set height (meters above the Transform)
    FlattenMode flatten = FlattenMode::Both;
    float noiseScale = 12.0f;    // noise / mask patterns, meters
    uint32_t seed = 1;
    float terraceStep = 3.0f;    // meters
    float talus = 33.0f;         // thermal erosion: the steepest stable slope, degrees
    uint32_t layer = 0;          // paint
    float paintTarget = 1.0f;    // 0..1: the weight painting leads to
    // paint only where (the final terrain) is within these ranges (both off: everywhere)
    bool filterSlope = false;
    float slopeMin = 0.0f, slopeMax = 90.0f;
    bool filterHeight = false;
    float heightMin = 0.0f, heightMax = 100.0f;
    // BrushMask::Texture: brightness 0..255, square, row major
    const std::vector<uint8_t>* customMask = nullptr;
    uint32_t customSize = 0;
};

struct BrushResult {
    TerrainRect heights;  // base heights / holes changed (samples)
    TerrainRect paint;    // base paint changed (texels)
};

// The brush's weight at u, v in -1..1 (the brush's own square, rotation applied by the caller).
ME_EXPORT float brushMask(const Brush& brush, float u, float v);
// What one dab at local x, z (meters from the corner) may change.
ME_EXPORT BrushResult brushArea(const TerrainData& data, const Brush& brush, float x, float z);
// One dab; dt: seconds since the last one (rates are per second).
ME_EXPORT BrushResult applyBrush(TerrainData& data, const Brush& brush, float x, float z, float dt);
// A straight ramp from a to b (local; y = heights) `width` meters wide with soft sides.
ME_EXPORT BrushResult applyRamp(TerrainData& data, Vec3 a, Vec3 b, float width, float hardness, float strength);

// English names (the editor translates them).
ME_EXPORT const char* brushToolName(BrushTool tool);
ME_EXPORT const char* brushMaskName(BrushMask mask);

}  // namespace me
