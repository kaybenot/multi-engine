#pragma once
// Carving obstacles of one map instance and agent type (package me.navigation): NavObstacle with carve = 1
// cuts its shape out of the navigation mesh. The map's mesh is shared by its instances and Detour keeps links
// inside the tiles' data, so the first carving obstacle gives the instance a private copy of the mesh (every
// tile copied in the shared mesh's order: polygon references stay the same) and a dtTileCache over the map's
// shared, compressed heightfield layers. Obstacles rebuild only the tiles they touch, a few per tick; a tile
// no obstacle touches any more gets its baked data back (with its detail mesh).
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <DetourTileCache.h>
#include <DetourTileCacheBuilder.h>

#include "me/core/Types.h"
#include "me/navigation/NavMesh.h"

struct dtMeshTile;

namespace me::nav {

// The tile cache's compressor: layers are stored as they are (see the bake).
class CopyCompressor final : public dtTileCacheCompressor {
public:
    int maxCompressedSize(const int bufferSize) override { return bufferSize; }
    dtStatus compress(const unsigned char* buffer, const int bufferSize, unsigned char* compressed, const int maxCompressedSize, int* compressedSize) override;
    dtStatus decompress(const unsigned char* compressed, const int compressedSize, unsigned char* buffer, const int maxBufferSize, int* bufferSize) override;
};

struct CarveObstacle {
    uint32_t shape = 0;    // NavShape
    WorldPosition position;  // the Transform's position (cylinder: base = position - half height)
    Vec3 halfSize;         // box: half extents; cylinder: x = radius, y = half height
    float yaw = 0.0f;
};

class CarvedMesh {
public:
    CarvedMesh();
    ~CarvedMesh();
    CarvedMesh(const CarvedMesh&) = delete;
    CarvedMesh& operator=(const CarvedMesh&) = delete;

    // The private copy of `shared` and its tile cache. False (error) when the mesh has no layers.
    bool init(const NavMeshSet& set, const LoadedAgentMesh& shared, std::shared_ptr<const std::vector<TileData>> layers, const NavAgentType& type,
              uint32_t maxObstacles, std::string* error, uint32_t spareTiles = 0);
    // `shared` has another tile at a place now (spareTiles: how many layers may be added this way). tile: its layers, null:
    // none. False: there is no room for it; the caller makes a new copy.
    bool replace(int32_t x, int32_t z, std::shared_ptr<const TileData> tile);
    void setShared(const dtNavMesh* shared) { shared_ = shared; }  // (it moved to make room)
    dtNavMesh* mesh() const { return mesh_.get(); }

    // Obstacles of this tick by entity: new ones are added, moved ones (beyond `moveThreshold`) moved, missing
    // ones removed. Returns false when the tile cache has no room for more (they are tried again).
    void sync(const std::unordered_map<EntityId, CarveObstacle>& obstacles, const std::unordered_map<EntityId, float>& thresholds);
    // Up to `budget` tile rebuilds. Adds the tiles whose polygons changed (rebuilt or restored) to `changed`
    // (tileKey). Returns the number of tiles rebuilt.
    int update(int budget, std::vector<uint64_t>& changed);
    bool upToDate() const { return upToDate_; }
    size_t obstacleCount() const { return placed_.size(); }
    size_t bytes() const;

private:
    struct Placed {
        CarveObstacle shape;
        dtObstacleRef ref = 0;
        double minX, maxX, minZ, maxZ;
        bool stale = false;  // the tile under it was replaced: placed again
    };
    class Process;
    bool add(EntityId e, const CarveObstacle& o);
    void remove(EntityId e);
    void tilesOf(const Placed& p, std::set<uint64_t>& out) const;

    NavMeshPtr mesh_;
    dtTileCache* cache_ = nullptr;
    dtTileCacheAlloc alloc_;
    CopyCompressor compressor_;
    std::unique_ptr<Process> process_;
    const dtNavMesh* shared_ = nullptr;
    std::shared_ptr<const std::vector<TileData>> layers_;  // kept alive: the tile cache reads them in place
    std::unordered_map<uint64_t, std::shared_ptr<const TileData>> replaced_;  // (as above)
    void readLinks(const dtMeshTile& tile);
    float tileSize_ = 32.0f;
    std::unordered_map<EntityId, Placed> placed_;
    std::set<uint64_t> touched_;   // tiles obstacles touched (rebuilt from layers), restored when free again
    bool upToDate_ = true;
};

}  // namespace me::nav
