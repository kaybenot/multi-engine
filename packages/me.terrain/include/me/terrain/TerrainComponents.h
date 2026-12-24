#pragma once
// Terrains as components (package me.terrain).
//
// A Terrain is a square heightmap whose corner (x = 0, z = 0 of the heightmap) is at its
// Transform's position; heights are meters above the Transform. Rotation and scale of the
// Transform are ignored (terrains tile side by side: put the next one `size` meters further).
// The heights, the painted layers and the holes live in a .terrain file (TerrainData.h), the
// look in a .terrainmat file (TerrainMaterial.h) that tiles can share.
//
// A TerrainVolume shapes the terrains under it without touching what was sculpted: plateaus and
// ramps with embankments no steeper than `slope`, roads and river beds along a spline of points,
// hills, mountains, craters, ridges, terraces, noise, smoothing. Volumes are edit-time objects:
// the editor bakes their result into the .terrain file (the game pays nothing for them, the
// server and every client read the same heights), and they never reach clients.
#include <cstdint>

#include "me/core/Export.h"
#include "me/core/Math.h"

namespace me {

class ComponentRegistry;

struct Terrain {
    uint64_t data = 0;          // AssetId of the .terrain file
    uint64_t material = 0;      // AssetId of the .terrainmat file (0 = the default material)
    float detail = 1.0f;        // level of detail: distance multiplier (2 = full detail twice as far)
    uint32_t castShadows = 1;
    uint32_t collision = 1;     // a height field collider (package me.physics) on the server and the clients
    float friction = 0.6f;      // of the collider
    uint32_t layers = 1;        // rendering layers (like Model::layers)
    // What makes the generated layer of the heights and the masks (TerrainGenerator.h). Empty: nothing (sculpted or
    // imported heights). Used in the editor, and in games by a TerrainWorld.
    char generator[64] = {};      // the generator's type, e.g. "me.terrain.graph"
    uint64_t generatorAsset = 0;  // its source, e.g. a .terraingraph file
    uint32_t generatorSeed = 1;
    uint32_t generatorAuto = 0;   // 1: generated again whenever the source is saved
};

// A world of terrains that is generated around the players while they move (TerrainWorld.cpp). On an entity together with
// a Terrain that has a generator and no data: every terrain that is made is a copy of that Terrain (its material, detail,
// collision, ...) with heights of its own, and of the components other packages name (terrainWorldPart). The entity's
// position is the corner of the terrain in the middle; its y the height the graph's 0 is at.
//
// Only this component is replicated. The server makes terrains around its players and TerrainAnchors, every client around
// its cameras and its own character: the same recipe gives the same ground everywhere, so none of it is sent.
struct TerrainWorld {
    float size = 1024.0f;          // m per side of one terrain
    uint32_t resolution = 1025;    // height samples per side of one terrain (2^k + 1)
    float minHeight = -500.0f;     // m from the entity: heights are kept in 65536 steps between these two ...
    float maxHeight = 1500.0f;     // ... and cut off beyond them
    float serverDistance = 1000.0f;  // m around players that the server has ground for
    float clientDistance = 4000.0f;  // m around cameras that clients draw it
    float extent = 0.0f;           // m from the entity to each side the world reaches (0: no end)
};

// The ground of a TerrainWorld is also there around this entity on the server, not only around players (a caravan on its
// way, a base that is attacked while nobody is near).
struct TerrainAnchor {
    float radius = 0.0f;  // m; 0 = the world's serverDistance
};

// On the terrains a TerrainWorld made: saved games leave them out, the world makes them again.
struct GeneratedTerrainTile {
    uint8_t reserved = 0;
};

// Ground that was changed while the game runs (TerrainChanges.h): kSamples x kSamples samples of the terrains it lies
// over, as differences to what is in their files. An ordinary entity of the server: players near it get it, whoever
// comes later too, and a saved game has it - so it saves exactly what was changed, however large the world is. The first sample is at the
// entity's Transform. Written by Terrain.Raise and the others, not by hand.
//
// The values are kept in blocks of 4 x 4 samples, a field each: a small hole does not send the whole patch again.
struct TerrainPatch {
    static constexpr int kSamples = 16;  // a side
    static constexpr int kBlock = 4;     // samples a side of a block
    static constexpr int kBlocks = (kSamples / kBlock) * (kSamples / kBlock);
    static constexpr int kPerBlock = kBlock * kBlock;

    uint32_t version = 0;           // raised by every change
    float cell = 1.0f;              // m between samples: the patch belongs to terrains with this distance
    float step = 1.0f / 256.0f;     // m per unit of `heights` (doubled when something is dug deeper than it reaches)
    int16_t heights[kBlocks][kPerBlock] = {};  // steps above (below) the original ground
    uint8_t ground[kSamples * kSamples / 4] = {};  // 2 bits per sample: 0 as it was, 1 a hole, 2 no hole
    uint8_t paint[kBlocks][kPerBlock] = {};    // low 4 bits: the layer, high 4: how much of it covers what was painted (0: nothing)

    static int block(int x, int z) { return (z / kBlock) * (kSamples / kBlock) + x / kBlock; }
    static int inBlock(int x, int z) { return (z % kBlock) * kBlock + x % kBlock; }
    int height(int x, int z) const { return heights[block(x, z)][inBlock(x, z)]; }
    uint8_t groundAt(int x, int z) const {
        const int i = z * kSamples + x;
        return static_cast<uint8_t>((ground[i / 4] >> (i % 4 * 2)) & 3);
    }
    void setGround(int x, int z, uint8_t v) {
        const int i = z * kSamples + x;
        ground[i / 4] = static_cast<uint8_t>((ground[i / 4] & ~(3 << (i % 4 * 2))) | (v & 3) << (i % 4 * 2));
    }
    uint8_t paintAt(int x, int z) const { return paint[block(x, z)][inBlock(x, z)]; }
};

enum class TerrainShape : uint32_t {
    Plateau = 0,   // flat top at the Transform's height, embankments at `slope` degrees
    Ramp = 1,      // an incline along local Z rising `size.y` meters, embankments at `slope`
    Road = 2,      // a flat band of `width` along the points, embankments at `slope`
    River = 3,     // a bed `size.y` meters below the points, banks at `slope`
    Hill = 4,      // a smooth bump `size.y` high (negative: a hollow)
    Mountain = 5,  // a peak `size.y` high with ridges and gullies
    Crater = 6,    // a bowl `size.y` deep with a raised rim
    Ridge = 7,     // a long crest along local Z, `size.y` high
    Valley = 8,    // a wide U-shaped valley along local Z, `size.y` deep
    Terraces = 9,  // the ground cut into steps of `step` meters
    Noise = 10,    // fractal bumps up to `size.y` meters
    Smooth = 11,   // softens the ground (radius `step` meters)
    Count
};

enum class TerrainBlend : uint32_t {
    Auto = 0,   // what the shape does best (plateaus, ramps and roads: Set; rivers: Lower; hills: Add, ...)
    Set = 1,    // raise and lower to the shape
    Raise = 2,  // only where the shape is higher than the ground
    Lower = 3,  // only where the shape is lower than the ground
    Add = 4,    // the shape's height added to the ground
};

inline constexpr uint32_t kVolumeMaxPoints = 16;

struct TerrainVolume {
    uint32_t shape = 0;             // TerrainShape
    uint32_t blend = 0;             // TerrainBlend
    Vec3 size{30.0f, 10.0f, 30.0f}; // footprint width (x) and length (z) in meters, height (y) of the shape
    float falloff = 6.0f;           // meters over which the edge blends into the ground
    float slope = 30.0f;            // degrees: the steepest embankment / bank / ramp side it makes
    float strength = 1.0f;          // 0..1
    float noise = 0.0f;             // 0..1: natural irregularity of the shape and its edge
    float noiseScale = 25.0f;       // meters
    uint32_t seed = 1;
    float step = 4.0f;              // terraces: step height; smooth: radius (meters)
    float width = 6.0f;             // road / river: width of the flat band (meters)
    int32_t paintLayer = -1;        // terrain material layer painted under the shape (-1: none)
    float paintStrength = 1.0f;     // 0..1
    int32_t priority = 0;           // order: lower first, later volumes work on the result
    uint32_t ellipse = 1;           // footprint: 1 = ellipse, 0 = rectangle
    // Road / river: it follows the Spline (me/world/Spline.h) of its own entity, or of another one (a road beside rails). Scenes
    // from before that have the points here; the editor moves them to a Spline when they are edited.
    EntityId spline = kInvalidEntity;  // another entity with a Spline; none: this one's
    uint32_t pointCount = 0;
    Vec3 points[kVolumeMaxPoints];  // (meters, relative to the Transform's position; a uniform Catmull-Rom curve)
};

inline constexpr const char* kTerrainName = "MultiEngine.Terrain";
inline constexpr const char* kTerrainWorldName = "MultiEngine.TerrainWorld";
inline constexpr const char* kTerrainAnchorName = "MultiEngine.TerrainAnchor";
inline constexpr const char* kGeneratedTerrainTileName = "MultiEngine.GeneratedTerrainTile";
inline constexpr const char* kTerrainPatchName = "MultiEngine.TerrainPatch";
inline constexpr const char* kTerrainVolumeName = "MultiEngine.TerrainVolume";

ME_EXPORT void registerTerrainComponents(ComponentRegistry& registry);

// English names (the editor translates them).
ME_EXPORT const char* terrainShapeName(TerrainShape shape);
// What `blend = Auto` means for a shape.
ME_EXPORT TerrainBlend effectiveBlend(const TerrainVolume& v);
// The defaults that make a shape look right when it is created.
ME_EXPORT TerrainVolume defaultVolume(TerrainShape shape);

}  // namespace me
