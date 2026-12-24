#include "NavCorridor.h"

#include <algorithm>
#include <cstring>

#include <DetourCommon.h>
#include <DetourNavMeshQuery.h>
#include <DetourPathCorridor.h>

#include "NavDetour.h"

namespace me::nav {

// ---------------------------------------------------------------- pool

uint32_t PathPool::allocate() {
    if (free_.empty()) {
        const auto first = static_cast<uint32_t>(pages_.size() * kBlocksPerPage);
        pages_.push_back(std::make_unique<Page>());
        generation_.resize(generation_.size() + kBlocksPerPage, 1);
        for (uint32_t i = kBlocksPerPage; i-- > 0;) free_.push_back(first + i);  // lowest first
    }
    const uint32_t index = free_.back();
    free_.pop_back();
    ++used_;
    return (index + 1) | (static_cast<uint32_t>(generation_[index] & 0xFFFu) << kIndexBits);
}

bool PathPool::valid(uint32_t handle) const {
    const uint32_t index = (handle & ((1u << kIndexBits) - 1)) - 1;
    return handle != 0 && index < generation_.size() && (generation_[index] & 0xFFFu) == handle >> kIndexBits;
}

void PathPool::release(uint32_t handle) {
    if (!valid(handle)) return;
    const uint32_t index = (handle & ((1u << kIndexBits) - 1)) - 1;
    generation_[index] = static_cast<uint16_t>(generation_[index] % 4095 + 1);  // 1..4095 (0 never)
    free_.push_back(index);
    --used_;
}

dtPolyRef* PathPool::polys(uint32_t handle) {
    const uint32_t index = (handle & ((1u << kIndexBits) - 1)) - 1;
    return pages_[index / kBlocksPerPage]->refs + static_cast<size_t>(index % kBlocksPerPage) * kMaxPathPolys;
}
const dtPolyRef* PathPool::polys(uint32_t handle) const { return const_cast<PathPool*>(this)->polys(handle); }

// ---------------------------------------------------------------- corridor

void corridorReset(PathPool& pool, Corridor& c, dtPolyRef poly, const WorldPosition& pos) {
    if (!c.handle || !pool.valid(c.handle)) c.handle = pool.allocate();
    c.pos = pos;
    c.target = pos;
    pool.polys(c.handle)[0] = poly;
    c.count = poly ? 1 : 0;
}

void corridorSet(PathPool& pool, Corridor& c, const WorldPosition& target, const dtPolyRef* path, int count) {
    if (!c.handle || !pool.valid(c.handle)) c.handle = pool.allocate();
    count = std::min(count, kMaxPathPolys);
    std::memcpy(pool.polys(c.handle), path, sizeof(dtPolyRef) * static_cast<size_t>(count));
    c.count = count;
    c.target = target;
}

int corridorFindCorners(const PathPool& pool, const Corridor& c, dtNavMeshQuery& q, Corners& out) {
    out.count = 0;
    if (c.count == 0) return 0;
    constexpr double kMinTargetDist = 0.01;
    const DtPos pos(c.pos), target(c.target);
    int n = 0;
    q.findStraightPath(pos, target, pool.polys(c.handle), c.count, out.verts, out.flags, out.polys, &n, Corners::kMax);
    // too close at the start
    while (n) {
        if ((out.flags[0] & DT_STRAIGHTPATH_OFFMESH_CONNECTION) || dtVdist2DSqr(&out.verts[0], pos) > kMinTargetDist * kMinTargetDist) break;
        --n;
        if (n) {
            std::memmove(out.flags, out.flags + 1, sizeof(unsigned char) * static_cast<size_t>(n));
            std::memmove(out.polys, out.polys + 1, sizeof(dtPolyRef) * static_cast<size_t>(n));
            std::memmove(out.verts, out.verts + 3, sizeof(double) * 3 * static_cast<size_t>(n));
        }
    }
    // nothing after an off-mesh connection
    for (int i = 0; i < n; ++i)
        if (out.flags[i] & DT_STRAIGHTPATH_OFFMESH_CONNECTION) {
            n = i + 1;
            break;
        }
    out.count = n;
    return n;
}

bool corridorMovePosition(PathPool& pool, Corridor& c, const WorldPosition& next, dtNavMeshQuery& q, const dtQueryFilter& f) {
    if (c.count == 0) return false;
    dtPolyRef* path = pool.polys(c.handle);
    const DtPos pos(c.pos), npos(next);
    double result[3];
    constexpr int kMaxVisited = 16;
    dtPolyRef visited[kMaxVisited];
    int nvisited = 0;
    if (dtStatusFailed(q.moveAlongSurface(path[0], pos, npos, &f, result, visited, &nvisited, kMaxVisited))) return false;
    c.count = dtMergeCorridorStartMoved(path, c.count, kMaxPathPolys, visited, nvisited);
    double h = pos.v[1];
    q.getPolyHeight(path[0], result, &h);
    c.pos = WorldPosition::at(result[0], h, result[2]);
    return true;
}

void corridorOptimizeVisibility(PathPool& pool, Corridor& c, const WorldPosition& next, float range, dtNavMeshQuery& q, const dtQueryFilter& f) {
    if (c.count == 0) return;
    double goal[3] = {next.exactX(), next.exactY(), next.exactZ()};
    const DtPos pos(c.pos);
    double dist = dtVdist2D(pos, goal);
    if (dist < 0.01) return;
    dist = dtMin(dist + 0.01, static_cast<double>(range));
    double delta[3];
    dtVsub(delta, goal, pos);
    dtVmad(goal, pos, delta, range / dist);
    constexpr int kMaxRes = 32;
    dtPolyRef res[kMaxRes];
    double t = 0.0, norm[3];
    int nres = 0;
    dtPolyRef* path = pool.polys(c.handle);
    q.raycast(path[0], pos, goal, &f, &t, norm, res, &nres, kMaxRes);
    if (nres > 1 && t > 0.99) c.count = dtMergeCorridorStartShortcut(path, c.count, kMaxPathPolys, res, nres);
}

bool corridorOptimizeTopology(PathPool& pool, Corridor& c, dtNavMeshQuery& q, const dtQueryFilter& f) {
    if (c.count < 3) return false;
    constexpr int kMaxIter = 32, kMaxRes = 32;
    dtPolyRef res[kMaxRes];
    int nres = 0;
    dtPolyRef* path = pool.polys(c.handle);
    const DtPos pos(c.pos), target(c.target);
    q.initSlicedFindPath(path[0], path[c.count - 1], pos, target, &f);
    q.updateSlicedFindPath(kMaxIter, nullptr);
    const dtStatus status = q.finalizeSlicedFindPathPartial(path, c.count, res, &nres, kMaxRes);
    if (dtStatusSucceed(status) && nres > 0) {
        c.count = dtMergeCorridorStartShortcut(path, c.count, kMaxPathPolys, res, nres);
        return true;
    }
    return false;
}

bool corridorValid(const PathPool& pool, const Corridor& c, int maxLookAhead, const dtNavMeshQuery& q, const dtQueryFilter& f) {
    const dtPolyRef* path = pool.polys(c.handle);
    const int n = std::min(c.count, maxLookAhead);
    for (int i = 0; i < n; ++i)
        if (!q.isValidPolyRef(path[i], &f)) return false;
    return true;
}

bool corridorMoveOverLink(PathPool& pool, Corridor& c, dtPolyRef link, dtPolyRef refs[2], WorldPosition& start, WorldPosition& end, const dtNavMeshQuery& q) {
    dtPolyRef* path = pool.polys(c.handle);
    dtPolyRef prev = 0, poly = path[0];
    int n = 0;
    while (n < c.count && poly != link) {
        prev = poly;
        poly = path[n];
        ++n;
    }
    if (n == c.count) return false;
    for (int i = n; i < c.count; ++i) path[i - n] = path[i];
    c.count -= n;
    refs[0] = prev;
    refs[1] = poly;
    double s[3], e[3];
    if (dtStatusFailed(q.getAttachedNavMesh()->getOffMeshConnectionPolyEndPoints(refs[0], refs[1], s, e))) return false;
    start = fromDt(s);
    end = fromDt(e);
    c.pos = end;
    return true;
}

}  // namespace me::nav
