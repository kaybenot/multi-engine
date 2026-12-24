#pragma once
// Navigation meshes of ground that no bake has seen (package me.navigation): terrains made around the players while the
// game runs, and terrains changed by game code. Belongs to one map instance.
//
// The instance walks on meshes of its own: a copy of the map's baked ones (none: empty ones) in which tiles are made,
// replaced and removed.
//   - Generated terrains (a TerrainWorld): tiles within NavRuntimeSettings::liveDistance of players and TerrainAnchors,
//     nearest first; those left behind go.
//   - Changed ground (LiveHeightFields.h): the tiles that touch a change, wherever they are; they stay.
//   - Whatever game code asks for (rebuild()).
// What a tile is made from is gathered on the instance's thread, only around a few tiles at a time; Recast runs in the
// background, and a finished tile goes into the mesh in the tick that finds it. A tile whose polygons came out as they
// were changes nothing, so agents on it do not plan again.
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "me/assets/AssetManager.h"
#include "me/core/Types.h"
#include "me/navigation/NavMesh.h"
#include "me/navigation/NavigationSettings.h"
#include "me/physics/HeightFieldCollision.h"

namespace me {
class AssetDatabase;
class World;
}  // namespace me

namespace me::nav {

// What is known of a terrain without its heights.
struct GroundInfo {
    uint32_t samples = 0;
    float cellSize = 1.0f;
    float minHeight = 0.0f, maxHeight = 0.0f;
};
void registerGroundLoaders(AssetManager& manager);  // GroundInfo, HeightFieldCollision (.hcol)
void unregisterGroundLoaders(AssetManager& manager);

class LiveNavMesh {
public:
    // `baked`: the map's meshes (null: it has none).
    LiveNavMesh(const NavigationSettings& settings, std::shared_ptr<const NavMeshSet> baked, const AssetDatabase* assets);
    ~LiveNavMesh();
    LiveNavMesh(const LiveNavMesh&) = delete;
    LiveNavMesh& operator=(const LiveNavMesh&) = delete;

    // Whether a world has ground that needs this: terrains are generated in it, or its baked ground was changed.
    static bool needed(const World& world, bool baked);

    // The meshes, one per agent type of the settings, in their order. The set stays the same object, its dtNavMesh of an
    // agent type is another one after it had to make room (with the same references).
    const std::shared_ptr<NavMeshSet>& meshes() const { return set_; }

    // Once per tick. `changed`: per agent type, the tiles (tileKey) that are different now are added.
    void update(const World& world, const std::vector<Vec3>& players, std::vector<std::vector<uint64_t>>& changed);
    // The tiles around a place are made again from what is there now.
    void rebuild(const WorldPosition& center, float radius);

    // Is there no mesh at a place yet, but will be?
    bool pending(const WorldPosition& position) const;

    // A tile that is not the baked one: null when it is.
    std::shared_ptr<const TileData> tile(uint32_t agentType, uint64_t key) const;
    // The TileCache layers of every tile there is now (carving obstacles).
    std::shared_ptr<const std::vector<TileData>> layers(uint32_t agentType) const;

    struct Stats {
        uint32_t tiles = 0;    // made here, in the mesh now
        uint32_t waiting = 0;  // to be made, or being made
        uint64_t made = 0;     // since the start
        float msPerTile = 0.0f;  // all agent types of one tile, in the background (average)
    };
    const Stats& stats() const { return stats_; }

private:
    struct Ground {
        EntityId entity = kInvalidEntity;
        uint64_t asset = 0;     // the one with changes, or `original`
        uint64_t original = 0;  // whose file the heights are in
        uint64_t version = 0;   // of the changes (0: there are none)
        WorldPosition origin;
        bool generated = false;
        bool seen = false;
        AssetRef<GroundInfo> info;
        AssetRef<HeightFieldCollision> field;  // held while tiles need it
        float size = 0.0f;                     // m a side (0: not known yet)
        float cellSize = 1.0f, minHeight = 0.0f, maxHeight = 0.0f;
        uint32_t samples = 0;
        bool touches(double x0, double z0, double x1, double z1) const {
            const double x = origin.exactX(), z = origin.exactZ();
            return size > 0.0f && x < x1 && x + size > x0 && z < z1 && z + size > z0;
        }
    };
    struct Tile {
        int32_t x = 0, z = 0;
        bool generated = false;  // near a player, on a terrain that was generated (goes when nobody is near)
        bool kept = false;       // changed ground, or asked for: stays
        bool near = false;       // (scratch of a scan)
        bool queued = false, building = false;
        bool built = false;      // it is in the mesh (or there is nothing to walk on)
        uint64_t grounds = 0;    // which terrains it was made from (a neighbor that came later: it is made again)
        float distance = 0.0f;   // to the nearest player
        std::vector<std::shared_ptr<const TileData>> made;  // per agent type
    };
    struct Job;

    void scan(const World& world, const std::vector<Vec3>& players);
    void mark(const Ground& ground, uint32_t x, uint32_t z, uint32_t width, uint32_t height, bool onlyTouched);
    Tile& tileAt(int32_t x, int32_t z);
    uint64_t groundsOf(const Tile& t) const;
    bool start(const World& world);
    void collect(std::vector<std::vector<uint64_t>>& changed);
    void put(uint32_t agentType, const Tile& t, const TileData* data, std::vector<uint64_t>& changed);

    NavigationSettings settings_;
    std::shared_ptr<const NavMeshSet> baked_;
    const AssetDatabase* assets_ = nullptr;
    std::shared_ptr<NavMeshSet> set_;
    double tileSize_ = 32.0, border_ = 0.0;  // (doubles: exact tiles far from the origin)
    std::unordered_map<EntityId, Ground> grounds_;
    std::unordered_map<uint64_t, Tile> tiles_;
    std::vector<WorldPosition> points_;  // players and anchors
    std::vector<std::shared_ptr<Job>> jobs_;
    CollisionMeshes collisions_;
    uint64_t clock_ = 0;
    Stats stats_;
};

}  // namespace me::nav
