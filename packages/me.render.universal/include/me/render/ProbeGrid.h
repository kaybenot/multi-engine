#pragma once
// Light probes as the renderer takes them (docs/design/light-probes.md): grids of probes, each placed somewhere in the world
// (SceneLighting::probes). Who fills them does not matter here: a bake (package me.lightprobes), a game that computes them.
// The shaders' side: shaders/lib/me_probes.slang.
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "me/core/Math.h"

namespace me::render {

/// Light from far away, which changes over the day: the sky by direction (as the renderer's gradient AmbientLight) and the sun.
struct DistantLight {
    Vec3 up, horizon, down;            // nits
    Vec3 toSun{0, 1, 0};               // unit, towards it
    Vec3 sun;                          // what a surface facing it receives (irradiance / pi); only what surfaces reflect of it counts
};

/// A cube of a ProbeGrid: what is loaded, replaced and kept on the graphics card at once. Never changed once drawn: other light
/// is another tile (relit() makes one).
struct ProbeTile {
    static constexpr uint32_t kBrickProbes = 64, kBrickCells = 27;
    static constexpr uint32_t kLightValues = kBrickProbes * 12;       // half floats of a brick
    static constexpr uint32_t kMapSide = 13, kMapTexels = kMapSide * kMapSide;  // of a probe's map of what is around it
    static constexpr uint32_t kResponseBytes = kBrickProbes * 7;      // of a brick, for one source of distant light
    static constexpr uint32_t kNone = UINT32_MAX;
    static constexpr float kHides = 40.0f;     // how fast a probe loses its say (e^-) as a place lies behind what hides it

    /// 4 x 4 x 4 probes, 3 x 3 x 3 cells; neighbours of the same level share their outer probes.
    struct Brick {
        uint32_t x = 0, y = 0, z = 0;  // its place in the tile, counted in the smallest bricks; multiples of 2^level
        uint32_t level = 0;            // it covers 2^level of them a side, with probes 2^level times as far apart
        /// A bit per cell (x + 3 y + 9 z): something stands between its probes, so they are asked one by one and only those
        /// that see the place answer (needs `corners`).
        uint32_t guarded = 0;
        uint32_t probes = kNone;       // which 64 of `corners` are its probes
    };
    /// What a guarded cell asks a probe by.
    struct Corner {
        uint32_t map = kOpen;  // which of `visibility` (neighbouring bricks share them), or one of these:
        Vec3 moved;            // where it was measured, in spacings of the brick from its place in the grid: off a wall it stands at
    };
    static constexpr uint32_t kUnknown = UINT32_MAX;     // it knows nothing: the place belongs to other probes or the sky
    static constexpr uint32_t kInWall = UINT32_MAX - 1;  // it is inside a wall between two sides: the last to be asked
    static constexpr uint32_t kOpen = UINT32_MAX - 2;    // it is inside something, holds its neighbours' light and counts like one that sees everything

    float scale = 1.0f;             // `light` times this is in nits (keeps strong light inside what half floats hold)
    std::vector<Brick> bricks;
    /// Per brick 3 blocks of 4 x 4 x 4 (x first) RGBA: L0 rgb and L1x r; L1x gb and L1y rg; L1y b and L1z rgb. L0: the light
    /// averaged over all directions; L1: twice the average of light times direction, along the grid's axes. A surface facing
    /// n receives (irradiance / pi) L0 + dot(L1, n).
    std::vector<uint16_t> light;
    std::vector<Corner> corners;    // 64 per brick with guarded cells
    /// Per map 13 x 13 half floats, row by row: an octahedral map of how near what stands that way is, 1 / (|x| + |y| + |z|) of
    /// the place a ray meets, from the probe in spacings of the brick, along the grid's axes. A wall is linear in it, so
    /// filtering keeps it exact; the outer texels lie on the octahedron's edges. (raytracing::DistanceResult)
    /// A place is seen when 1 over its own |x| + |y| + |z| is at least that.
    std::vector<uint16_t> visibility;

    // ---- the time of day (all empty: the light does not follow it). Only the CPU reads these.
    /// The light without the sky and the sun, laid out and scaled as `light`.
    std::vector<uint16_t> lamps;
    /// What each probe gets of distant light 1, per brick and source: the sky's three colors (up, horizon, down), then the suns of
    /// ProbeGrid::suns (what surfaces reflect of them). 64 x 7 bytes: L0 as a share of the source's largest, three mantissas of 9
    /// bits and an exponent they share (packShare: a dark corner beside a sunlit place keeps its color); then the luminance of L1
    /// along x, y and z as a share of L0's, -2..2 in 1..255.
    std::vector<uint8_t> response;
    std::vector<float> responseScale;  // per brick and source: that largest L0

    /// Per smallest brick of the tile (x first): which of `bricks` covers it, + 1; 0: none. index() makes it, for sampleProbes.
    std::vector<uint32_t> cover;
    void index(uint32_t tileBricks);

    bool followsDay() const { return !response.empty(); }
    uint64_t bytes() const {
        return sizeof(*this) + bricks.size() * sizeof(Brick) + corners.size() * sizeof(Corner) + (light.size() + visibility.size() + lamps.size()) * 2 + response.size() +
               (responseScale.size() + cover.size()) * 4;
    }
    /// False: the parts do not fit together (a broken file); nothing of it may be drawn then.
    bool valid(uint32_t tileBricks, size_t suns) const;
};

/// Gives a grid's tiles when they are needed: from a file, or worked out while the game runs. Any thread may ask.
class ProbeTileSource {
public:
    virtual ~ProbeTileSource() = default;
    /// The tile if it is in memory. If not: null, and it is on its way. The one asked for first is wanted most. The source
    /// need not hold on to it: who draws with it does.
    virtual std::shared_ptr<const ProbeTile> tile(uint32_t index) = 0;
    /// There is such a tile. False: nothing is known there, and there is nothing to wait for.
    virtual bool has(uint32_t index) const = 0;
};

/// The light in a box, measured at the points of a grid: a directory of tiles, each `tileBricks` of the smallest bricks a side.
/// Only bricks that know something are stored; where nothing is near they are larger. A grid never changes once it is drawn:
/// to replace a tile, copy the grid (it holds pointers), change that one and show the copy. Only new tiles are uploaded.
struct ProbeGrid {
    static constexpr uint32_t kBrickProbes = ProbeTile::kBrickProbes, kBrickCells = ProbeTile::kBrickCells, kLightValues = ProbeTile::kLightValues;
    static constexpr uint32_t kMapSide = ProbeTile::kMapSide, kMapTexels = ProbeTile::kMapTexels, kNone = ProbeTile::kNone;
    static constexpr float kOffSurface = 0.2f;                        // probes are asked this far off a surface, in spacings
    static constexpr float kToViewer = 0.3f;                          // and this far towards who sees it
    static constexpr uint32_t kMostTileBricks = 64;
    using Brick = ProbeTile::Brick;
    using Corner = ProbeTile::Corner;

    float spacing = 1.0f;           // m between the probes of the smallest bricks
    uint32_t bricksX = 0, bricksY = 0, bricksZ = 0;  // the box, in the smallest bricks (the last tiles may reach out of it)
    uint32_t tileBricks = 8;        // a power of two up to kMostTileBricks
    std::vector<std::shared_ptr<const ProbeTile>> tiles;  // x first; null: nothing is known there, or `source` has it
    std::shared_ptr<ProbeTileSource> source;              // none: all there is stands in `tiles`
    /// Towards the suns of ProbeTile::response, unit, along the grid's axes.
    std::vector<Vec3> suns;

    uint32_t tilesX() const { return (bricksX + tileBricks - 1) / tileBricks; }
    uint32_t tilesY() const { return (bricksY + tileBricks - 1) / tileBricks; }
    uint32_t tilesZ() const { return (bricksZ + tileBricks - 1) / tileBricks; }
    uint32_t tileCount() const { return tilesX() * tilesY() * tilesZ(); }
    std::shared_ptr<const ProbeTile> tile(uint32_t index) const {
        if (index < tiles.size() && tiles[index]) return tiles[index];
        return source ? source->tile(index) : nullptr;
    }
    bool has(uint32_t index) const { return (index < tiles.size() && tiles[index]) || (source && source->has(index)); }
    Vec3 size() const { return Vec3{static_cast<float>(bricksX), static_cast<float>(bricksY), static_cast<float>(bricksZ)} * (3.0f * spacing); }
    // of the tiles it holds itself
    uint64_t bytes() const;
    size_t brickCount() const;
    /// False: its numbers make no grid. The tiles are looked at one by one, by who draws them (ProbeTile::valid).
    bool valid() const;
};

/// The light of a tile under another sky, from its `lamps` and `response`: what goes in place of its `light` and `scale`.
/// toSun is along the grid's axes, and the sky's up is the grid's y. Any thread. The second form asks for the distant light at
/// each probe (m from the tile's first probe): for places that do not see the open sky, such as a house in a cave.
struct RelitTile {
    std::vector<uint16_t> light;
    float scale = 1.0f;
};
RelitTile relight(const ProbeGrid& grid, const ProbeTile& tile, const DistantLight& light);
RelitTile relight(const ProbeGrid& grid, const ProbeTile& tile, const std::function<DistantLight(Vec3 at)>& at);
/// How much each of a grid's suns counts for a sun standing there (they add up to 1, or less where it sets).
void sunWeights(const std::vector<Vec3>& suns, Vec3 toSun, std::vector<float>& weights);
/// `count` directions spread over the upper half of the sky, for ProbeGrid::suns. `present`: where the sun stands now (0: anywhere);
/// it takes the place of the one nearest to it, so that the light of now is exact and not a mixture of its neighbours'.
std::vector<Vec3> spreadSuns(uint32_t count, Vec3 present = {});

/// A grid somewhere in the world. Moving it takes no new data: its light turns and moves with it.
struct ProbeVolume {
    std::shared_ptr<const ProbeGrid> grid;
    WorldPosition corner;       // of its box: the first probe
    Quat rotation;              // of its axes
    float strength = 1.0f;
    float blendDistance = 0.0f; // m at its sides over which it gives way to what is around
    int priority = 0;           // where volumes overlap the higher one is asked first; the same: the one with closer probes
    /// m from the camera up to which its tiles are loaded and shown (over the last fifth of it they give way to what is around);
    /// 0: as far as the camera sees.
    float range = 0.0f;
    /// Whose it is (an entity), so that a grid that takes the place of another goes on from there, and copies that stand in
    /// different ways each get their own light of the day. 0: nobody's.
    uint64_t id = 0;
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
/// `normal`: of the surface the light is for; 0 for a place in the air. `toViewer`: half the way to the camera that sees it (m; 0:
/// none does). The grids must be valid().
ProbeSample sampleProbes(const std::vector<ProbeVolume>& volumes, const WorldPosition& position, Vec3 normal, Vec3 toViewer = {});

/// A color of 0..1 in 4 bytes (ProbeTile::response): every channel to 1/512 of the largest one, down to a sixteen millionth.
void packShare(const float (&rgb)[3], uint8_t* bytes);
void unpackShare(const uint8_t* bytes, float (&rgb)[3]);

/// Half floats, as the textures take them.
uint16_t toHalf(float value);
float fromHalf(uint16_t value);

}  // namespace me::render
