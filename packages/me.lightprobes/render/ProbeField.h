#pragma once
// Light probes for worlds that are made while the game runs (docs/design/generated-light.md): the places around the cameras get
// probes in tiles of a grid that stands still in the world, baked on the graphics card a little every frame, nearest first, and
// again where the world changed. The day goes on without a bake: a tile keeps what it gets of the sky and the sun
// (ProbeTile::response), and the renderer works its light out as they change.
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <tuple>
#include <vector>

#include "me/lightbaking/LiveScene.h"
#include "me/lightprobes/ProbeBake.h"
#include "me/raytracing/DistanceTracer.h"
#include "me/raytracing/RayTracer.h"
#include "me/render/ProbeGrid.h"

namespace me::lightprobes {

struct ProbeFieldSettings {
    float spacing = 2.0f;    // m between probes
    float range = 64.0f;     // m around a camera on the ground
    float height = 32.0f;    // m above and below it
    float reach = 16.0f;     // m from a change of the world up to which probes are baked again
    bool skyOnly = false;    // only the light of the sky, with few rays: for weak cards
    uint32_t samples = 64;   // paths per probe
    uint32_t bounces = 4;
    float gpuMs = 1.5f;      // of a frame, at most about that
    uint32_t suns = 12;      // places of the sun kept per probe once it moves
    float intensity = 1.0f;
    int priority = -1;
    std::vector<lightbaking::BakeBox> without;  // prefabs with a bake of their own
};

class ProbeField {
public:
    /// None (and `error`) when the device cannot trace rays.
    static std::unique_ptr<ProbeField> create(rhi::Device& device, const std::string& shaderDirectory, std::string* error = nullptr,
                                              raytracing::PathTracer::Choice choice = raytracing::PathTracer::Choice::Auto);
    ~ProbeField();

    /// Every frame, on the thread that owns the world and the device. Never waits. `day`: what is known of the sky and the sun;
    /// only the sun's direction decides anything here, the renderer lights with its own.
    void update(const World& world, std::span<const WorldPosition> cameras, const ProbeFieldSettings& settings, const render::DistantLight& day, float seconds);
    /// The probes there are, to add to SceneLighting::probes.
    void collect(std::vector<render::ProbeVolume>& out) const;

    raytracing::RayMethod method() const { return tracer_->method(); }

    struct Stats {
        size_t tiles = 0, missing = 0, stale = 0, baking = 0;  // that have light; that have none yet; whose light is of before a change
        uint64_t baked = 0;                                    // since the start
        size_t regions = 0, instances = 0, lamps = 0;
        uint64_t sceneBytes = 0, probeBytes = 0;
        float progress = 1.0f;                                 // of what is around the cameras now
    };
    Stats stats() const;
    const std::string& error() const { return error_; }

    static constexpr uint32_t kTileBricks = 4;

private:
    using Key = std::tuple<int64_t, int64_t, int64_t>;  // z, y, x: in tiles from the world's origin
    struct Tile {
        std::shared_ptr<const render::ProbeTile> tile;  // none: nothing to know there (inside of the ground)
        bool stale = false, near = false;               // the world changed around it; in it
    };
    /// Tiles that fit together: another spacing or other suns make another generation, and the one before stays until it is there.
    struct Generation {
        uint64_t id = 0;
        float spacing = 2.0f;
        bool skyOnly = false, spread = false;
        std::vector<Vec3> suns;
        std::map<Key, Tile> tiles;
        Key first{};           // the grid's first tile
        uint32_t count[3] = {};
        std::shared_ptr<const render::ProbeGrid> grid;
        bool dirty = true;
        float side() const { return spacing * 3.0f * static_cast<float>(kTileBricks); }
    };
    struct Baking {
        Key key;
        uint64_t generation = 0;
        std::unique_ptr<ProbeBake> bake;
        bool stale = false, near = false;  // the world changed since it began
        bool drop = false;
    };
    /// What is around one camera, or several that stand close together.
    struct Region {
        WorldPosition camera;
        float idle = 0.0f;  // s without a camera
        std::unique_ptr<lightbaking::LiveScene> live;
        std::shared_ptr<raytracing::RayScene> scene;
        WorldPosition origin;
        bool lit = false;  // there are lamps or glowing surfaces in it
        size_t instances = 0, lamps = 0;
        std::vector<Generation> generations;  // the last one is the newest
        std::vector<Baking> baking;
    };

    ProbeField() = default;
    void updateRegion(const World& world, Region& r, const ProbeFieldSettings& settings, const render::DistantLight& day, float seconds);
    void arrange(Region& r, Generation& g, const ProbeFieldSettings& settings);
    bool startBake(Region& r, Generation& g, const ProbeFieldSettings& settings, const render::DistantLight& day);
    void rebuild(Generation& g);

    std::unique_ptr<raytracing::PathTracer> tracer_;
    std::unique_ptr<raytracing::DistanceTracer> distances_;
    std::shared_ptr<raytracing::RayPace> pace_ = std::make_shared<raytracing::RayPace>();  // of all bakes together
    std::vector<std::unique_ptr<Region>> regions_;
    float intensity_ = 1.0f, range_ = 64.0f;
    int priority_ = -1;
    uint64_t baked_ = 0;
    Vec3 firstSun_;
    bool sunKnown_ = false, sunMoves_ = false;
    std::string error_;
};

}  // namespace me::lightprobes
