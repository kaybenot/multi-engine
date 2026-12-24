#pragma once
// Digging, building up, painting and cutting holes while the game runs (C#: Terrain.Raise, Lower, Flatten, ...).
//
// The server writes what is changed into TerrainPatch entities (TerrainComponents.h). Being ordinary entities they reach
// the players near them, also those who join later, and are part of a saved game. This system, on the server and on every
// client, lays the patches over the terrains of its world: a terrain under a patch gets a copy of its own (LiveTerrains.h)
// that everything draws, collides with and asks from then on. Works for terrains of a scene and for those a TerrainWorld
// makes; one that is made again later finds its patches again.
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "me/core/Export.h"
#include "me/core/Math.h"
#include "me/runtime/WorldHost.h"
#include "me/terrain/TerrainComponents.h"

namespace me {

struct TerrainEdit {
    enum class Kind : int32_t {
        Raise = 0,    // by `amount` m in the middle (negative: lower)
        Flatten = 1,  // towards the height of `position`, `amount` (0..1) of the way
        Smooth = 2,   // `amount` (0..1): how much of the bumps goes
        Paint = 3,    // a layer, covering `amount` (0..1) of what was there
        Hole = 4,     // no ground
        Fill = 5,     // ground again where there was a hole
        Restore = 6,  // `amount` (0..1) of the way back to how it was
    };
    Kind kind = Kind::Raise;
    WorldPosition position; // the middle; y matters for Flatten only
    float radius = 3.0f;    // m
    float softness = 0.5f;  // 0..1: the outer part of the radius that fades out
    float amount = 1.0f;
    int32_t layer = 0;      // Paint
};

class ME_EXPORT TerrainChanges final : public HostSystem {
public:
    explicit TerrainChanges(WorldHost& host) : host_(host) {}
    ~TerrainChanges() override;

    // after the terrains of a TerrainWorld were made, before anything looks for the ground
    SystemPhase phase() const override { return SystemPhase::Input; }
    std::string_view name() const override { return "me.terrain.changes"; }
    void update(World& world, float dt) override;
    void describe(nlohmann::json& out) const override;

    // Changes the ground, right away for everything on this side. Server only. Returns the ground that was moved (m3,
    // negative: taken away), for Paint, Hole and Fill the area (m2). 0: no terrain there, or nothing to change.
    float edit(World& world, const TerrainEdit& edit);

private:
    struct Tile {  // a terrain of the world
        uint64_t original = 0;
        uint64_t live = 0;  // its changed copy (0: nothing was changed there)
        WorldPosition origin;
        float size = 0.0f, cell = 0.0f;
        int samples = 0;
        bool fresh = true;  // patches are to be looked for
        bool seen = false;
    };
    struct Patch {
        WorldPosition corner;
        float cell = 0.0f;
        uint32_t version = 0;
        bool seen = false;
    };
    struct Key {  // where a patch is, in samples of its size
        int64_t x = 0, z = 0;
        uint32_t cell = 0;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        size_t operator()(const Key& k) const;
    };
    static Key keyOf(const WorldPosition& corner, float cell);
    // Whether a patch lies over a terrain, and as which of its patches.
    static bool over(const Tile& t, const WorldPosition& corner, float cell, int& px, int& pz);

    void refresh(World& world);
    void scan(World& world);
    // The changed copy of a terrain. False: not in memory yet (without wait).
    bool copy(World& world, EntityId e, Tile& t, bool wait);
    bool layOver(World& world, const WorldPosition& corner, float cell, const TerrainPatch* patch);

    WorldHost& host_;
    std::unordered_map<EntityId, Tile> tiles_;
    std::unordered_map<EntityId, Patch> patches_;
    std::unordered_map<Key, EntityId, KeyHash> byPlace_;
    std::vector<Vec3> players_;
};

}  // namespace me
