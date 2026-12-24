#pragma once
// Makes the terrains of every TerrainWorld of a running world (TerrainComponents.h) around its players and cameras, and
// removes those that were left behind. A terrain appears as an entity of its own when its files are there
// (GeneratedTerrain.h; made in the background, the nearest first), so nothing that meets it has to wait: physics,
// drawing and queries find an ordinary Terrain. Only the ground right under a player is waited for: a character is
// never without floor, at worst the first tick at a new place takes as long as one terrain does.
//
// The entities are local: ServerOnly on a server, with a client's own ids on a client.
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "me/core/Export.h"
#include "me/runtime/WorldHost.h"
#include "me/terrain/GeneratedTerrain.h"
#include "me/terrain/TerrainComponents.h"

namespace me {

// A component that terrains of a TerrainWorld get a copy of when the world's entity has it (package me.vegetation:
// "MultiEngine.Vegetation"). For packages when they start; every name once.
ME_EXPORT void addTerrainWorldPart(const char* component);
ME_EXPORT void removeTerrainWorldPart(const char* component);

class ME_EXPORT TerrainWorldSystem final : public HostSystem {
public:
    explicit TerrainWorldSystem(WorldHost& host) : host_(host) {}
    ~TerrainWorldSystem() override;

    // before anything looks for the ground
    SystemPhase phase() const override { return SystemPhase::Input; }
    std::string_view name() const override { return "me.terrain.world"; }
    void update(World& world, float dt) override;
    void describe(nlohmann::json& out) const override;

    struct Stats {
        uint32_t terrains = 0;  // there
        uint32_t making = 0;    // in the background now
        uint32_t waiting = 0;   // wanted, not started
        uint32_t failed = 0;
        uint64_t waited = 0;    // times a tick or frame had to wait for the ground under a player
    };
    Stats stats() const;

private:
    enum class Made : int { No = 0, Yes = 1, Failed = 2 };
    struct Job {
        std::atomic<Made> result{Made::No};
        std::atomic<bool> unwanted{false};
    };
    struct Tile {
        int32_t x = 0, z = 0;
        EntityId entity = kInvalidEntity;
        uint64_t shown = 0;   // the id the entity has
        uint64_t wanted = 0;  // the id of the recipe as it is now
        std::shared_ptr<Job> job;  // makes `wanted`
        bool failed = false;
        uint32_t epoch = 0;  // of the recipe `shown` or `wanted` was worked out with
        float distance = INFINITY;
    };
    struct Ground {  // one TerrainWorld
        TerrainWorld settings;
        Terrain look;
        Vec3 origin;
        uint64_t probe = 0;  // the id of the middle terrain: another one says that the recipe changed
        uint32_t epoch = 0;
        bool seen = false;
        std::unordered_map<uint64_t, Tile> tiles;
    };
    struct Point {
        Vec3 position;
        float reach;
        bool player;  // the ground under it is waited for
    };

    void updateGround(World& world, EntityId owner, Ground& g, const std::vector<Point>& points, int& slots);
    void clear(World& world, Ground& g);
    void dropTile(World& world, Tile& t);
    void show(World& world, EntityId owner, const Ground& g, Tile& t);
    TerrainRecipe recipe(const Ground& g, int32_t x, int32_t z) const;

    WorldHost& host_;
    std::unordered_map<EntityId, Ground> grounds_;
    std::vector<std::shared_ptr<Job>> jobs_;  // running, also those nobody waits for any more
    double probeClock_ = 0.0;
    uint64_t waited_ = 0;
};

}  // namespace me
