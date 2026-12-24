#pragma once
// Loaded navigation meshes (package me.navigation). A map's meshes are loaded once per process and
// shared by every instance of the map (NavMeshLibrary): Detour's dtNavMesh is only read by queries,
// so many threads may use it at once, each with its own dtNavMeshQuery.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/navigation/NavMeshBuild.h"

class dtNavMesh;

namespace me::nav {

struct DtNavMeshDeleter {
    void operator()(dtNavMesh* mesh) const;
};
using NavMeshPtr = std::unique_ptr<dtNavMesh, DtNavMeshDeleter>;

// One agent type's mesh of a map.
struct LoadedAgentMesh {
    NavAgentType type;
    uint64_t settingsHash = 0;
    NavMeshPtr mesh;
    uint32_t tiles = 0;
    uint64_t polygons = 0;
    uint64_t bytes = 0;      // tile data
    uint32_t maxPolys = 0;   // per tile
};

// The meshes of one map (every agent type it was baked for). Immutable once loaded.
class NavMeshSet {
public:
    std::filesystem::path folder;
    int64_t stamp = 0;  // navMeshStamp() when it was loaded
    float tileSize = 32.0f;
    float cellSize = 0.25f, cellHeight = 0.1f;
    float mapCellSize = 0.0f;
    std::vector<LoadedAgentMesh> agents;

    const LoadedAgentMesh* find(const std::string& agentName) const;
    uint64_t bytes() const;
    // The TileCache layers of an agent type (carving obstacles): read from the folder the first time an instance
    // needs them, then shared (null: none).
    std::shared_ptr<const std::vector<TileData>> layersOf(const std::string& agentName) const;
    void setLayers(const std::string& agentName, std::shared_ptr<const std::vector<TileData>> layers) const;
    // The hierarchical graph of an agent type (long paths): read from the folder the first time it is needed.
    std::shared_ptr<const NavHierarchy> hierarchyOf(const std::string& agentName) const;
    void setHierarchy(const std::string& agentName, std::shared_ptr<const NavHierarchy> graph) const;

private:
    mutable std::mutex layersMutex_;
    mutable std::unordered_map<std::string, std::shared_ptr<const std::vector<TileData>>> layers_;
    mutable std::unordered_map<std::string, std::shared_ptr<const NavHierarchy>> graphs_;
};

// Makes a dtNavMesh from baked tiles (copies of their data; empty tiles are skipped). maxTiles: room
// for at least this many tiles (streaming clients add more later), 0 = as many as there are.
NavMeshPtr createNavMesh(const AgentMesh& agent, float tileSize, uint32_t maxTiles, uint32_t* polygons = nullptr, uint64_t* bytes = nullptr,
                         uint32_t* maxPolys = nullptr, std::string* error = nullptr);
// A copy with room for maxTiles (at least as many as `from` has): the same references to tiles and polygons.
NavMeshPtr copyNavMesh(const dtNavMesh& from, int maxTiles);
// Builds a set from a bake in memory (tests, the benchmark, the editor's preview).
std::shared_ptr<NavMeshSet> createNavMeshSet(const NavMeshBake& bake, std::string* error = nullptr);

// The navigation meshes loaded in this process, by folder: assets of the AssetManager
// (me/assets/AssetManager.h; the folder's index file is the asset). A map's meshes are loaded on the
// first acquire and shared; baking again (a new navmesh.json) gives new users the new meshes while old
// users keep theirs. Meshes nobody uses any more are dropped when others are loaded (their type's
// budget is next to nothing).
class NavMeshLibrary {
public:
    static NavMeshLibrary& instance();
    // Null when the folder has no meshes (error says why).
    std::shared_ptr<const NavMeshSet> acquire(const std::filesystem::path& folder, std::string* error = nullptr);
    size_t loadedCount();
    // The loader: the package registers it when it starts, acquire() when nobody did (tests, tools).
    static void registerLoaders();
    static void unregisterLoaders();
};

}  // namespace me::nav

namespace me::nav {

// What the editor's overlay draws of a mesh (polygons, tiles, links), read once after loading.
struct DebugPolygon {
    uint32_t area = 0;
    uint32_t count = 0;
    WorldPosition verts[6];
    uint8_t boundary = 0;  // bit j: edge j (verts[j] -> verts[j + 1]) has no neighbor
};
struct DebugTile {
    int32_t x = 0, z = 0;
    WorldPosition bmin, bmax;
    uint32_t polygons = 0;
};
struct DebugLink {
    WorldPosition start, end;
    float radius = 0.0f;
    bool bidirectional = true;
    uint32_t area = 0;
    uint32_t entity = 0;
};
struct DebugMesh {
    std::vector<DebugPolygon> polygons;
    std::vector<DebugTile> tiles;
    std::vector<DebugLink> links;
};
DebugMesh debugMesh(const dtNavMesh& mesh);

}  // namespace me::nav
