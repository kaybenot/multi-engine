#pragma once
// Baking navigation meshes (package me.navigation): what the editor does with Bake, the tests and
// the benchmark too. Two steps:
//
//   1. gatherBakeInput(world): a copy of what the mesh is made from: Static entities with a
//      Collider (primitives as triangles, Mesh colliders from their .col files) on the layers of
//      the bake settings, terrains (.hcol height fields), plants with collision, NavModifier volumes, NavLinks and water
//      surfaces. Fast (main thread); nothing of the world is used afterwards.
//   2. bakeNavMesh(input, previous): tiles of every agent type (Recast), in parallel. A tile whose
//      input hash (the geometry around it and the settings) is the same as in `previous` is kept
//      as it was: moving one object rebuilds only the tiles it touches.
//
// The result is written with writeNavMeshFolder (NavMeshFiles.h).
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/core/Types.h"
#include "me/navigation/NavHierarchy.h"
#include "me/navigation/NavigationSettings.h"
#include "me/physics/HeightFieldCollision.h"
#include "me/physics/StaticColliders.h"

namespace me {

class World;
class AssetDatabase;
struct CollisionMesh;

namespace nav {

struct Bounds {
    double min[3] = {1e30, 1e30, 1e30};
    double max[3] = {-1e30, -1e30, -1e30};
    bool empty() const { return min[0] > max[0]; }
    void add(double x, double y, double z) {
        const double p[3] = {x, y, z};
        for (int i = 0; i < 3; ++i) {
            min[i] = p[i] < min[i] ? p[i] : min[i];
            max[i] = p[i] > max[i] ? p[i] : max[i];
        }
    }
    void add(const WorldPosition& p) { add(p.exactX(), p.exactY(), p.exactZ()); }
    void add(const Bounds& b) {
        if (b.empty()) return;
        add(b.min[0], b.min[1], b.min[2]);
        add(b.max[0], b.max[1], b.max[2]);
    }
    bool overlapsXZ(const double bmin[3], const double bmax[3]) const {
        return !(min[0] > bmax[0] || max[0] < bmin[0] || min[2] > bmax[2] || max[2] < bmin[2]);
    }
};

// Triangles of one collider, around a place of their own: far from the world's origin floats cannot hold them.
struct MeshSource {
    WorldPosition origin;
    std::vector<float> vertices;    // x, y, z from `origin`
    std::vector<int32_t> triangles;  // three indices each
    Bounds bounds;
    uint64_t hash = 0;              // what it is and where (the tile hashes are made from it)
    // One closed convex shape (a box, sphere or capsule collider): rasterized as a solid, so the ground inside it is
    // not walkable (only its surface would be, under a roof high enough). Set by appendBox / appendCapsule on an
    // empty source; meshes (.col files) are surfaces.
    bool solid = false;
};

// A terrain: heights above `origin`, samples x right, z down the rows (me/physics/HeightFieldCollision.h).
struct HeightFieldSource {
    std::shared_ptr<const HeightFieldCollision> field;
    WorldPosition origin;
    Bounds bounds;
    uint64_t hash = 0;  // the asset and the position (the samples are hashed per tile)
};

// A NavModifier volume (also NavObstacle with carve, at run time).
struct VolumeSource {
    uint32_t shape = 0;    // NavShape
    WorldPosition center;  // world
    Vec3 halfSize;         // box: half extents (local axes); cylinder: x = radius, y = half height
    float yaw = 0.0f;      // box: radians around Y (other rotations are ignored)
    uint32_t area = 0;     // area index; kNavAreaNotWalkable = cut
    uint32_t agentTypes = ~0u;
    Bounds bounds;
    uint64_t hash = 0;
};

struct LinkSource {
    EntityId entity = kInvalidEntity;  // the NavLink entity (its scene id: the server finds it by that id)
    WorldPosition start, end;          // world
    float width = 0.0f;
    bool bidirectional = true;
    uint32_t area = kNavAreaJump;
    uint32_t agentTypes = ~0u;
    Bounds bounds;
    uint64_t hash = 0;
};

// A water surface (package me.water): an ocean (everywhere at `height`) or a box of water.
struct WaterSource {
    bool ocean = true;
    float height = 0.0f;   // world Y of the surface
    WorldPosition center;  // box: the surface's center
    float halfX = 0.0f, halfZ = 0.0f, depth = 0.0f;
    float yaw = 0.0f;
    Bounds bounds;         // ocean: unbounded on XZ
    uint64_t hash = 0;
};

struct BakeInput {
    NavigationSettings settings;
    std::vector<MeshSource> meshes;
    std::vector<HeightFieldSource> heightFields;
    std::vector<VolumeSource> volumes;
    std::vector<LinkSource> links;
    std::vector<WaterSource> waters;
    // Things that stand on the ground and are no entities (trees of a vegetation package): each tile asks for its own.
    std::vector<std::shared_ptr<const StaticColliderField>> placed;
    Bounds bounds;  // of the walkable geometry (meshes and terrains)
    // Streaming maps: tiles are grouped into files per map cell of this size (0: one file).
    float mapCellSize = 0.0f;
    // What gatherBakeInput skipped (not Static, missing collision files, ...): shown by the editor.
    std::vector<std::string> notes;
    uint32_t skippedNotStatic = 0;
};

// Triangles of Mesh colliders, kept between gathers that follow each other (building tiles while playing).
struct CollisionMeshes {
    struct Entry {
        std::shared_ptr<const ::me::CollisionMesh> mesh;  // null: it has no collision file
        float reach = 0.0f;                               // m: the farthest vertex from the origin
    };
    std::unordered_map<uint64_t, Entry> meshes;
};

// What to gather, when it is not everything.
struct GatherOptions {
    const Bounds* area = nullptr;       // only what reaches into this rectangle (x, z)
    CollisionMeshes* meshes = nullptr;  // where the triangles of Mesh colliders are kept
    bool terrains = true;               // false: the caller adds the height fields
    // The things that stand on the ground as they are now, not as the editor saved them.
    bool playing = false;
};

// Everything bakeNavMesh needs from a world. `assets` resolves Mesh colliders (.col) and terrains
// (.hcol); without it they are skipped.
BakeInput gatherBakeInput(const World& world, const NavigationSettings& settings, const AssetDatabase* assets, const GatherOptions& options = {});

// What gatherBakeInput would read, as one number, without reading any geometry: the components the bake
// looks at, when the collision files (.col, .hcol) were written and what of the settings a mesh depends on.
// The same stamp: the same input, so the same tile hashes. Cheap enough to ask every few seconds (the
// editor gathers a big scene's triangles again only when the stamp changes).
uint64_t bakeInputStamp(const World& world, const NavigationSettings& settings, const AssetDatabase* assets);

// The triangles of a box (tests, the benchmark, gatherBakeInput). The first one in a source gives it its origin.
void appendBox(MeshSource& out, const WorldPosition& center, Vec3 halfSize, const Quat& rotation);
void finishSource(MeshSource& m);  // bounds and hash from the triangles

// ---- results

// One tile of one agent type: what dtCreateNavMeshData made (ready for dtNavMesh::addTile), and the
// compressed heightfield layers TileCache rebuilds it from around carving obstacles.
struct TileData {
    int32_t x = 0, z = 0;
    uint64_t hash = 0;  // of its input
    std::vector<uint8_t> mesh;
    std::vector<std::vector<uint8_t>> layers;
    uint32_t polygons = 0;
};

// The side of a tile as it is baked (m): the settings' size in whole voxels.
float bakedTileSize(const NavigationSettings& settings);
// How far beyond its edges a tile looks at what is there (m).
float tileBorder(const NavigationSettings& settings, uint32_t agentType);
// Builds one tile of one agent type (any thread; the input is only read). False with an error: it could not be built.
// Nothing walkable in it: true, without a mesh.
bool buildNavTile(const BakeInput& input, uint32_t agentType, int32_t x, int32_t z, TileData& out, std::string* error = nullptr);

struct AgentMesh {
    NavAgentType type;
    uint64_t settingsHash = 0;   // NavigationSettings::bakeHash
    std::vector<TileData> tiles;  // sorted by (z, x)
    std::shared_ptr<NavHierarchy> graph;  // portals between tiles (long paths), made from the tiles
    const TileData* find(int32_t x, int32_t z) const;
};

// A baked map: every agent type's tiles.
struct NavMeshBake {
    static constexpr uint32_t kVersion = 1;
    float tileSize = 32.0f;
    float cellSize = 0.25f, cellHeight = 0.1f;
    float mapCellSize = 0.0f;  // streaming maps: tiles grouped per map cell in files
    std::vector<AgentMesh> agents;
    const AgentMesh* find(const std::string& agentName) const;
};

struct BakeProgress {
    std::atomic<uint32_t> tilesTotal{0};
    std::atomic<uint32_t> tilesDone{0};     // built or kept
    std::atomic<uint32_t> tilesBuilt{0};    // built again (input changed)
    std::atomic<uint32_t> tilesKept{0};
    std::atomic<bool> cancel{false};
};

struct BakeOptions {
    uint32_t threads = 0;  // 0: one per CPU core
};

// Bakes every agent type of input.settings. `previous` (may be null): tiles with the same input
// hash are copied from it instead of being built. Returns false when cancelled (out is incomplete).
bool bakeNavMesh(const BakeInput& input, const NavMeshBake* previous, NavMeshBake& out, BakeProgress* progress = nullptr,
                 const BakeOptions& options = {}, std::vector<std::string>* warnings = nullptr);

// Input hash of every tile of one agent type, without building anything (the editor's "out of date"
// tiles). Tile keys: (x, z) packed by tileKey().
struct TileHash {
    int32_t x = 0, z = 0;
    uint64_t hash = 0;
};
std::vector<TileHash> tileHashes(const BakeInput& input, uint32_t agentType);

inline uint64_t tileKey(int32_t x, int32_t z) { return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(z); }

// Recast's area ids: area index + 1 (0 = RC_NULL_AREA: not walkable).
inline uint8_t detourArea(uint32_t area) { return area == kNavAreaNotWalkable || area >= 32 ? 0 : static_cast<uint8_t>(area + 1); }
inline uint32_t areaOfDetour(uint8_t detour) { return detour == 0 ? kNavAreaNotWalkable : static_cast<uint32_t>(detour - 1); }
inline constexpr uint16_t kPolyFlagWalk = 1;

}  // namespace nav
}  // namespace me
