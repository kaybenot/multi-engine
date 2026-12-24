#pragma once
// The hierarchical graph of a navigation mesh (package me.navigation): HPA* for long paths in open worlds.
// Nodes are portals: the polygons of one connected part of a tile that link to the neighbor tile on one side
// (one node per part and side); edges join the portals of one part of a tile (the length of the path inside the
// tile) and the matching portals of neighbor tiles. A long path is planned over this graph first; the exact
// path (Detour's A*) is computed only for the next few tiles, then again as the agent walks.
//
// Made when a map is baked (saved next to its tiles: <agent>.navgraph) for the mesh as baked: every area at its
// cost from the settings. Carved tiles and switched-off areas are not in it: the exact search handles them.
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "me/core/Types.h"
#include "me/navigation/NavigationSettings.h"

class dtNavMesh;
class dtNavMeshQuery;
class dtQueryFilter;

namespace me::nav {

struct NavHierarchy {
    static constexpr uint32_t kVersion = 2;  // 2: exact positions; 1 is read too
    struct Node {
        int32_t tx = 0, tz = 0;
        uint8_t side = 0;   // Detour's side of the tile: 0 +x, 2 +z, 4 -x, 6 -z
        uint32_t part = 0;  // connected part of the tile (the same part = reachable inside the tile)
        WorldPosition position;  // the middle of its edges
        uint64_t poly = 0;  // a polygon of it (as baked: carved tiles have other references)
    };
    std::vector<Node> nodes;
    std::vector<uint32_t> first;  // edges of node i: [first[i], first[i + 1]) (CSR)
    std::vector<uint32_t> to;
    std::vector<float> cost;
    float tileSize = 32.0f;
    // nodes per tile, for the start and the goal of a search: tile key -> [begin, end) in `byTile`
    std::vector<uint32_t> byTile;  // node indices sorted by tile
    std::vector<std::pair<uint64_t, uint32_t>> tileStart;  // (tileKey, offset into byTile), sorted by key

    bool empty() const { return nodes.empty(); }
    size_t bytes() const;
    // The nodes of a tile (a range of indices into byTile).
    std::pair<uint32_t, uint32_t> nodesOf(int32_t tx, int32_t tz) const;

    bool write(const std::filesystem::path& file, std::string* error = nullptr) const;
    bool read(const std::filesystem::path& file, std::string* error = nullptr);
};

// Builds the graph of a mesh (every tile; costs from the settings' areas).
NavHierarchy buildHierarchy(const dtNavMesh& mesh, const NavigationSettings& settings);

// A plan over the graph, computed a slice at a time (the navigation system's A* budget per tick covers it). Its
// arrays are as large as the graph: allocated at the first plan, reused by every later one.
class HierarchyPlanner {
public:
    enum class Result { Running, Found, NoWay };
    // Starts a plan from `start` (on polygon startPoly) to `goal`. False: the graph cannot help (the points are in
    // tiles it does not know, or in parts of them without portals, like a roof); search the mesh without it.
    bool begin(const NavHierarchy& graph, const dtNavMesh& mesh, const WorldPosition& start, uint64_t startPoly, const WorldPosition& goal, uint64_t goalPoly);
    // Expands at most maxNodes graph nodes (used: how many it took).
    Result update(uint32_t maxNodes, uint32_t& used);
    bool running() const { return graph_ != nullptr; }
    void cancel() { graph_ = nullptr; }
    // After Found: the portals of the plan in order (node indices of the graph); the goal follows the last one.
    const std::vector<uint32_t>& nodes() const { return path_; }
    uint32_t expanded() const { return expanded_; }
    size_t bytes() const;

private:
    float score(uint32_t i) const { return stamp_[i] == generation_ ? score_[i] : 1e30f; }
    void setScore(uint32_t i, float s, uint32_t from) {
        stamp_[i] = generation_;
        score_[i] = s;
        from_[i] = from;
    }
    void push(float f, uint32_t i) {
        open_.emplace_back(f, i);
        std::push_heap(open_.begin(), open_.end(), std::greater<>());
    }
    const NavHierarchy* graph_ = nullptr;
    WorldPosition goal_;
    uint32_t goalNode_ = 0;  // a virtual node after the graph's: reached from the goal's portals
    uint32_t generation_ = 0;
    uint32_t expanded_ = 0;
    std::vector<uint32_t> stamp_;  // per node: the plan its score and `from` belong to
    std::vector<float> score_;
    std::vector<uint32_t> from_;
    std::vector<uint32_t> goalPortal_;  // per node: the plan it is a goal portal of
    std::vector<std::pair<float, uint32_t>> open_;  // a heap
    std::vector<uint32_t> path_;
    std::vector<uint8_t> seen_;    // (finding the parts of the start and the goal)
    std::vector<uint32_t> stack_;
};

// A path over the graph from `start` (on polygon startPoly) to `goal` (on goalPoly) in one go: the positions of the
// portals in order, then the goal. Returns false when the graph has no way there (or the points are in tiles
// it does not know). expanded: graph nodes the search took.
bool planOverHierarchy(const NavHierarchy& graph, const dtNavMesh& mesh, const dtNavMeshQuery& query, const dtQueryFilter& filter, const WorldPosition& start,
                       uint64_t startPoly, const WorldPosition& goal, uint64_t goalPoly, std::vector<WorldPosition>& waypoints, uint32_t* expanded = nullptr);

}  // namespace me::nav
