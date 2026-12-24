#pragma once
// Internals of the navigation system (package me.navigation): the pool of paths and the corridor
// operations agents use (Detour's dtPathCorridor works the same way, but owns an array per agent; here the
// polygons live in fixed-size blocks of a pool and the agent keeps only a handle).
#include <cstdint>
#include <memory>
#include <vector>

#include <DetourNavMesh.h>

#include "me/core/Types.h"

class dtNavMeshQuery;
class dtQueryFilter;

namespace me::nav {

inline constexpr int kMaxPathPolys = 256;  // a corridor (longer paths are planned again on the way)

// Blocks of kMaxPathPolys polygon references. A handle is the block index + 1 (20 bits) and a generation
// (12 bits): a freed block's old handles stop working. Pages never move (pointers stay valid while the
// pool grows).
class PathPool {
public:
    uint32_t allocate();
    void release(uint32_t handle);
    bool valid(uint32_t handle) const;
    dtPolyRef* polys(uint32_t handle);
    const dtPolyRef* polys(uint32_t handle) const;
    size_t blocksInUse() const { return used_; }
    size_t bytes() const { return pages_.size() * kBlocksPerPage * kMaxPathPolys * sizeof(dtPolyRef); }

private:
    static constexpr uint32_t kBlocksPerPage = 256;
    static constexpr uint32_t kIndexBits = 20;
    struct Page {
        dtPolyRef refs[kBlocksPerPage * kMaxPathPolys];
    };
    std::vector<std::unique_ptr<Page>> pages_;
    std::vector<uint16_t> generation_;
    std::vector<uint32_t> free_;
    size_t used_ = 0;
};

// A corridor: where the agent is, where it goes and the polygons in between (path[0] = the one it is on).
struct Corridor {
    WorldPosition pos, target;
    uint32_t handle = 0;  // PathPool
    int count = 0;

    bool empty() const { return count == 0; }
};

struct Corners {
    static constexpr int kMax = 4;
    double verts[kMax * 3];
    unsigned char flags[kMax];
    dtPolyRef polys[kMax];
    int count = 0;
};

// The operations of dtPathCorridor on a pooled corridor.
void corridorReset(PathPool& pool, Corridor& c, dtPolyRef poly, const WorldPosition& pos);
void corridorSet(PathPool& pool, Corridor& c, const WorldPosition& target, const dtPolyRef* path, int count);
int corridorFindCorners(const PathPool& pool, const Corridor& c, dtNavMeshQuery& q, Corners& out);
bool corridorMovePosition(PathPool& pool, Corridor& c, const WorldPosition& next, dtNavMeshQuery& q, const dtQueryFilter& f);
void corridorOptimizeVisibility(PathPool& pool, Corridor& c, const WorldPosition& next, float range, dtNavMeshQuery& q, const dtQueryFilter& f);
bool corridorOptimizeTopology(PathPool& pool, Corridor& c, dtNavMeshQuery& q, const dtQueryFilter& f);
// The polygons of the corridor are still on the mesh and pass the filter (first maxLookAhead of them).
bool corridorValid(const PathPool& pool, const Corridor& c, int maxLookAhead, const dtNavMeshQuery& q, const dtQueryFilter& f);
// Moves the corridor over the off-mesh connection `link` (the next corner's polygon): start / end of the link.
bool corridorMoveOverLink(PathPool& pool, Corridor& c, dtPolyRef link, dtPolyRef refs[2], WorldPosition& start, WorldPosition& end, const dtNavMeshQuery& q);

}  // namespace me::nav
