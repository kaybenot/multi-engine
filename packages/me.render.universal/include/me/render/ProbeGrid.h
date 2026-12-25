#pragma once
// Light probes as the renderer takes them (docs/design/light-probes.md): grids of probes, each placed somewhere in the world
// (SceneLighting::probes). Who fills them does not matter here: a bake (package me.lightprobes), a game that computes them.
// The shaders' side: shaders/lib/me_probes.slang.
#include <cstdint>
#include <memory>
#include <vector>

#include "me/core/Math.h"

namespace me::render {

/// The light in a box, measured at the points of a grid. Only bricks of 4 x 4 x 4 probes that know something are stored;
/// neighbours share their outer probes, so a brick covers 3 x 3 x 3 cells. Shared and never changed once drawn: other
/// light is another grid.
struct ProbeGrid {
    static constexpr uint32_t kBrickProbes = 64, kBrickCells = 27;
    static constexpr uint32_t kLightValues = kBrickProbes * 12;       // half floats of a brick
    static constexpr uint32_t kMapSide = 7, kMapWidth = 8 * kMapSide;  // texels a side of a probe's visibility, and of a brick's
    static constexpr uint32_t kVisibilityTexels = kMapWidth * kMapWidth;
    static constexpr uint32_t kNoVisibility = UINT32_MAX;
    static constexpr float kOffSurface = 0.2f;                        // probes are asked this far off a surface, in spacings

    struct Brick {
        uint32_t x = 0, y = 0, z = 0;  // its place, counted in the smallest bricks
        uint32_t level = 0;            // it covers 2^level of them a side, with probes 2^level times as far apart
        /// A bit per cell (x + 3 y + 9 z): something stands between its probes, so they are asked one by one and only those
        /// that see the place answer (needs `visibility`).
        uint32_t guarded = 0;
        uint32_t visibility = kNoVisibility;  // which of the maps in ProbeGrid::visibility
    };

    float spacing = 1.0f;           // m between the probes of the smallest bricks
    uint32_t bricksX = 0, bricksY = 0, bricksZ = 0;  // the box, in the smallest bricks
    float scale = 1.0f;             // `light` times this is in nits (keeps strong light inside what half floats hold)
    std::vector<Brick> bricks;
    /// Per brick 3 blocks of 4 x 4 x 4 (x first) RGBA: L0 rgb and L1x r; L1x gb and L1y rg; L1y b and L1z rgb. L0: the light
    /// averaged over all directions; L1: twice the average of light times direction, along the grid's axes. A surface facing
    /// n receives (irradiance / pi) L0 + dot(L1, n).
    std::vector<uint16_t> light;
    /// Per map 56 x 56 half floats: 8 x 8 probes (x + 4 y + 16 z, row by row) of 7 x 7 texels, an octahedral map whose
    /// outer texels lie on its edges (raytracing::DistanceResult). How near what stands there is: 1 / (|x| + |y| + |z|) of the place a ray that way meets,
    /// from the probe in spacings of the brick, along the grid's axes (a wall is linear in it, so filtering keeps it exact).
    /// A place is seen when 1 over its own |x| + |y| + |z| is at least that. 0: the probe is inside something, holds its
    /// neighbours' light and counts like one that sees everything (all around it is one side of a wall).
    std::vector<uint16_t> visibility;
    static constexpr float kInWall = -1.0f;    // all of a probe's texels: it is inside a wall between two sides
    static constexpr float kUnknown = -2.0f;   // it knows nothing: the place belongs to other probes or the sky
    static constexpr float kHides = 40.0f;     // how fast a probe loses its say (e^-) as a place lies behind what hides it

    Vec3 size() const { return Vec3{static_cast<float>(bricksX), static_cast<float>(bricksY), static_cast<float>(bricksZ)} * (3.0f * spacing); }
    uint64_t bytes() const { return bricks.size() * sizeof(Brick) + (light.size() + visibility.size()) * 2; }
    /// False: the parts do not fit together (a broken file); nothing of it may be drawn then.
    bool valid() const;
};

/// A grid somewhere in the world. Moving it takes no new data: its light turns and moves with it.
struct ProbeVolume {
    std::shared_ptr<const ProbeGrid> grid;
    WorldPosition corner;       // of its box: the first probe
    Quat rotation;              // of its axes
    float strength = 1.0f;
    float blendDistance = 0.0f; // m at its sides over which it gives way to what is around
    int priority = 0;           // where volumes overlap the higher one is asked first; the same: the one with closer probes
};

/// Which of two overlapping volumes is asked first.
bool probeVolumeBefore(const ProbeVolume& a, const ProbeVolume& b);

/// The light of probes at a place, as the shaders get it (me_probes.slang), read on the CPU: for tests, tools and gameplay
/// (how well is this character lit?).
struct ProbeSample {
    Vec3 light;          // rgb, averaged over all directions (irradiance / pi)
    Vec3 along[3];       // rgb of the part along the world's x, y and z: a surface facing n gets light + dot(along, n)
    float weight = 0.0f; // how much of the place the probes know; the rest is the sky's (the light above is already times this)
    Vec3 on(Vec3 normal) const;  // what a surface facing `normal` receives
};
/// `normal`: of the surface the light is for; 0 for a place in the air.
ProbeSample sampleProbes(const std::vector<ProbeVolume>& volumes, const WorldPosition& position, Vec3 normal);

/// Half floats, as the textures take them.
uint16_t toHalf(float value);
float fromHalf(uint16_t value);

}  // namespace me::render
