#pragma once
// Queries on a navigation mesh (package me.navigation): nearest point, random point, a 3D ray into the
// mesh's surface, a straight line along it, paths. One NavQuery belongs to one thread at a time (it
// holds Detour's search state); the mesh may be shared.
#include <cstdint>
#include <unordered_set>

#include "me/core/Types.h"
#include "me/navigation/NavigationSettings.h"

class dtNavMesh;
class dtNavMeshQuery;
class dtQueryFilter;

namespace me::nav {

// A point on the mesh.
struct NavPoint {
    WorldPosition position;
    uint64_t poly = 0;
    uint32_t area = 0;     // area index
};

struct NavHit {
    WorldPosition position;
    Vec3 normal;          // Raycast: the surface's normal; Linecast: the edge's normal (horizontal)
    uint64_t poly = 0;
    uint32_t area = 0;
    float distance = 0.0f;  // from the origin / the start, m
};

// Which polygons a query may use and what walking on them costs (areas), plus polygons switched off by
// game code (NavigationSystem: SetAreaEnabled).
class AreaFilter {
public:
    AreaFilter();
    ~AreaFilter();
    AreaFilter(const AreaFilter& o);
    AreaFilter& operator=(const AreaFilter& o);
    void setAreas(const NavigationSettings& settings, uint32_t areaMask);
    void setMask(uint32_t areaMask);
    uint32_t mask() const { return mask_; }
    // Polygons nobody may enter (null: none). Not owned; must outlive the queries.
    void setDisabled(const std::unordered_set<uint64_t>* disabled) { disabled_ = disabled; }
    const dtQueryFilter& detour() const { return *filter_; }

private:
    class Impl;
    uint32_t mask_ = ~0u;
    float costs_[32];
    const std::unordered_set<uint64_t>* disabled_ = nullptr;
    dtQueryFilter* filter_ = nullptr;
};

enum class PathResult { None, Complete, Partial };

class NavQuery {
public:
    NavQuery();
    ~NavQuery();
    NavQuery(const NavQuery&) = delete;
    NavQuery& operator=(const NavQuery&) = delete;

    // (Re)binds to a mesh; maxNodes: the A* node pool (how big a search may get).
    bool init(const dtNavMesh* mesh, uint32_t maxNodes = 4096);
    const dtNavMesh* mesh() const { return mesh_; }
    dtNavMeshQuery* detour() { return query_; }

    // The nearest point of the mesh within maxDistance (horizontally; vertically twice as far, at
    // least 2 m: a point slightly above the ground finds it).
    bool samplePosition(const WorldPosition& position, float maxDistance, const AreaFilter& filter, NavPoint& out) const;
    // A random point on the mesh connected to the polygon at `center`, about within `radius`.
    bool randomPointInRadius(const WorldPosition& center, float radius, const AreaFilter& filter, uint32_t& rngState, NavPoint& out) const;
    // A 3D ray (e.g. through the cursor) against the triangles of the mesh's surface: the nearest hit.
    bool raycast(const WorldPosition& origin, Vec3 direction, float maxDistance, const AreaFilter& filter, NavHit& out) const;
    // Walks a straight line along the surface from a towards b. True when an edge stops it (out: where).
    // False when it gets to b (out.position = b on the mesh) or a is not on the mesh (out.poly = 0).
    bool linecast(const WorldPosition& a, const WorldPosition& b, const AreaFilter& filter, NavHit& out) const;
    // A path's corners from a to b (a first, b — or the closest reachable point — last). Returns how
    // many were written (0: no path).
    int findPath(const WorldPosition& a, const WorldPosition& b, const AreaFilter& filter, WorldPosition* corners, int maxCorners, PathResult* result = nullptr);
    // Whether b can be reached from a (a complete path exists within the node pool).
    bool isReachable(const WorldPosition& a, const WorldPosition& b, const AreaFilter& filter);
    // The height of the mesh's detail surface on a polygon at (x, z); false if (x, z) is outside it.
    bool polyHeight(uint64_t poly, const WorldPosition& position, double& height) const;
    uint32_t areaOf(uint64_t poly) const;

private:
    const dtNavMesh* mesh_ = nullptr;
    dtNavMeshQuery* query_ = nullptr;
    uint32_t maxNodes_ = 0;
};

// Steps of the 3D ray along its length (in tiles of the mesh), exposed for tests.
float raycastStep(const dtNavMesh& mesh);

}  // namespace me::nav
