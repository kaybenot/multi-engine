#pragma once
// Baking light probes (docs/design/light-probes.md): a grid of probes in a box, lit by the path tracer of me.raytracing.
//
//   ProbeBakeSettings settings;
//   settings.size = {20, 6, 20};
//   auto bake = ProbeBake::create(*tracer, *distances, scene, settings, &error);
//   ... every frame: if (bake->update()) use(bake->grid());   // never waits for the GPU
//
// What keeps light out of places it does not reach:
//   - a probe inside a wall is not lit but takes its neighbours' light, so that the GPU's filtering may read it
//   - a probe right at a wall is measured a little off it, where its map can tell the wall from what is beside it
//   - a cell whose probes do not see each other (a wall, a floor between them), or whose probe inside a wall has neighbours on
//     both sides of it, is guarded: there the probes are asked one by one, each with a map of how far it sees
//   - a brick in which no probe is outside of walls is left out
//
// Where nothing is near, probes may stand farther apart (ProbeBakeSettings::widest). The bake starts with the largest bricks and
// divides those in which something stands that they are too coarse for, or in which the light changes too fast.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "me/raytracing/DistanceTracer.h"
#include "me/raytracing/RayTracer.h"
#include "me/render/ProbeGrid.h"

namespace me::lightprobes {

struct ProbeBakeSettings {
    // the box: positions of the ray scene
    Vec3 center;
    Quat rotation;
    Vec3 size{10, 4, 10};
    float spacing = 1.0f;     // m between probes, where they are closest
    /// m between probes where they may be farthest apart: spacing times a power of two is used, at most this. Up to `spacing`:
    /// they are as close everywhere.
    float widest = 0.0f;
    /// Bricks are divided until reading between their probes is off by no more than this share of the light there.
    float tolerance = 0.05f;
    uint32_t tileBricks = 8;  // ProbeGrid::tileBricks (made larger for bricks that do not fit into it)
    bool everywhere = true;   // false: only near `points`
    /// Probes placed by hand (positions of the ray scene): the grid's probes within `range` around each are baked.
    struct Point {
        Vec3 position;
        float range = 2.0f;
    };
    std::vector<Point> points;
    uint32_t samples = 4096;  // paths per probe (512: neighbours differ visibly)
    /// Probes whose light is less certain than this share of it (its standard error) are traced on, with up to `mostTimes` as many
    /// paths: a few places in the dark, where 4096 paths find the light only now and then. 1: every probe gets the same.
    float noise = 0.05f;
    uint32_t mostTimes = 1;
    uint32_t bounces = 8;
    float portionMs = 8.0f;   // GPU time of one portion of work
    std::shared_ptr<raytracing::RayPace> pace;  // shared with other bakes beside a game (TraceSettings::pace)

    /// The time of day: besides the light, what every probe gets of the sky and of suns in these directions (towards them, in the
    /// ray scene) is kept, and the renderer works the light out anew as they change (ProbeTile::response). The sun must not be one
    /// of the scene's lights then. `sky` and `sun` are what it is lit with at first.
    bool followDay = false;
    std::vector<Vec3> suns;       // none: only the sky changes
    uint32_t daySamples = 512;    // paths per probe for each of the sky's three colors and each sun
    render::DistantLight day;     // (toSun: in the ray scene)

    /// The place of the first probe in a larger grid, in probes: grids that lie side by side in it get the same light at the
    /// probes they share.
    int64_t place[3] = {};
};

/// What a box gets: as many bricks of probes as cover it, around its center.
struct ProbeLayout {
    uint32_t bricks[3] = {};
    Vec3 corner;  // the first probe, from the box' center in its axes
    Vec3 size;    // what they cover
    uint64_t probes() const { return (uint64_t{bricks[0]} * 3 + 1) * (uint64_t{bricks[1]} * 3 + 1) * (uint64_t{bricks[2]} * 3 + 1); }
};
ProbeLayout probeLayout(Vec3 size, float spacing);

/// How many times probes 2^level times as far apart fit between `spacing` and `widest`: the largest level.
uint32_t widestLevel(float spacing, float widest);

class ProbeBake {
public:
    ~ProbeBake();
    ProbeBake(const ProbeBake&) = delete;
    ProbeBake& operator=(const ProbeBake&) = delete;
    /// None (and `error`) when the box and spacing make no grid the renderer can take.
    static std::unique_ptr<ProbeBake> create(raytracing::PathTracer& tracer, raytracing::DistanceTracer& distances, std::shared_ptr<raytracing::RayScene> scene,
                                             const ProbeBakeSettings& settings, std::string* error = nullptr);
    /// Goes on with the work; true once it is done (or failed: grid() is empty and error() says why). Never waits.
    bool update();
    void finish();
    float progress() const;
    const std::string& error() const { return error_; }
    std::shared_ptr<const render::ProbeGrid> grid() const { return grid_; }

    struct Stats {
        uint32_t probes = 0;     // that were measured
        uint32_t inWalls = 0;
        uint32_t bricks = 0, guardedCells = 0;
        uint32_t levels[10] = {};  // bricks of each level
        float noise = 0.0f;      // the largest standard error of a probe's luminance, as a share of its light
    };
    const Stats& stats() const { return stats_; }

    /// What is known of a probe; packing them into a grid needs no GPU (packProbes, for tests).
    struct Light {
        Vec3 l0, l1[3];  // in the grid's axes
    };
    struct Probe : Light {
        raytracing::DistanceResult around{};
        Vec3 moved;      // where it is measured, in spacings from its place along the grid's axes: off a wall it stands at
        bool wanted = false, inWall = false;
    };

private:
    friend std::shared_ptr<render::ProbeGrid> packProbes(const ProbeLayout& layout, float spacing, const std::vector<Probe>& probes, Stats* stats);
    struct Work;  // what its jobs on other threads share with it: it may be dropped at any time
    ProbeBake(raytracing::PathTracer& tracer, raytracing::DistanceTracer& distances, std::shared_ptr<raytracing::RayScene> scene, const ProbeBakeSettings& settings);
    bool fail(std::string why);
    bool startDistances(std::string* why);
    void beginLight();
    bool startLight(std::string* why);
    void background(void (*piece)(Work&));

    enum class Stage : uint8_t { Preparing, Distances, MovedDistances, Light, Choosing, Packing, Done };
    raytracing::PathTracer& tracer_;
    raytracing::DistanceTracer& distances_;
    std::shared_ptr<raytracing::RayScene> scene_;
    std::shared_ptr<Work> work_;
    Stage stage_ = Stage::Preparing;
    size_t next_ = 0, running_ = 0;           // of the probes of this stage: finished, in the job
    size_t pass_ = 0;                         // of the kinds of light that are traced
    uint32_t times_ = 1, done_ = 0, count_ = 0;  // of that light's paths: times the usual number, now and before; how many now
    bool ending_ = false;                     // a round of them is through, other threads see to what comes next
    std::unique_ptr<raytracing::DistanceJob> distanceJob_;
    std::unique_ptr<raytracing::TraceJob> lightJob_;
    std::shared_ptr<const render::ProbeGrid> grid_;
    Stats stats_;
    float progress_ = 0.0f;
    std::string error_;
};

/// Makes the grid of the renderer from what was measured, with probes as close everywhere. `probes`: all of the layout's, x first.
std::shared_ptr<render::ProbeGrid> packProbes(const ProbeLayout& layout, float spacing, const std::vector<ProbeBake::Probe>& probes, ProbeBake::Stats* stats = nullptr);

}  // namespace me::lightprobes
