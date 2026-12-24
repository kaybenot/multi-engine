// The hierarchical graph of a navigation mesh (HPA*): portals between tiles, made from the baked mesh.
#include "me/navigation/NavHierarchy.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <queue>
#include <unordered_map>

#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include "NavDetour.h"
#include "me/navigation/NavMeshBuild.h"
#include "me/core/VirtualFiles.h"

namespace me::nav {

namespace {

// A node in a file of version 1: its position in floats.
struct NodeV1 {
    int32_t tx, tz;
    uint8_t side;
    uint32_t part;
    float position[3];
    uint64_t poly;
};
static_assert(sizeof(NodeV1) == 40);

float dist(const WorldPosition& a, const WorldPosition& b) {
    const Vec3 d = b - a;
    return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
}

WorldPosition centroid(const dtMeshTile* tile, const dtPoly& p) {
    double c[3] = {0, 0, 0};
    for (int v = 0; v < p.vertCount; ++v) dtVadd(c, c, &tile->verts[p.verts[v] * 3]);
    dtVscale(c, c, 1.0 / std::max<int>(p.vertCount, 1));
    return fromDt(c);
}

struct TileParts {
    std::vector<uint32_t> part;  // per polygon: its connected part inside the tile
};

uint32_t findRoot(std::vector<uint32_t>& parent, uint32_t i) {
    while (parent[i] != i) {
        parent[i] = parent[parent[i]];
        i = parent[i];
    }
    return i;
}

// The connected part of a polygon inside its tile, as buildHierarchy numbers them (the lowest polygon index of the
// part, walked over the links inside the tile), and the sides of the tile it links out of (bit side / 2).
struct Part {
    uint32_t lowest = 0;
    uint32_t sides = 0;
};
Part partOf(const dtNavMesh& mesh, const dtMeshTile* tile, uint64_t poly, std::vector<uint8_t>& seen, std::vector<uint32_t>& stack) {
    unsigned int salt, ti, start;
    mesh.decodePolyId(poly, salt, ti, start);
    const int polyCount = tile->header->polyCount;
    seen.assign(static_cast<size_t>(polyCount), 0);  // (capacity kept: no allocation once grown)
    stack.clear();
    stack.push_back(start);
    seen[start] = 1;
    Part part{start, 0};
    while (!stack.empty()) {
        const uint32_t i = stack.back();
        stack.pop_back();
        part.lowest = std::min(part.lowest, i);
        const dtPoly& p = tile->polys[i];
        for (unsigned int k = p.firstLink; k != DT_NULL_LINK; k = tile->links[k].next) {
            const dtLink& l = tile->links[k];
            if (l.side != 0xff) {
                if (p.getType() == DT_POLYTYPE_GROUND) part.sides |= 1u << (l.side / 2);
                continue;
            }
            unsigned int s2, t2, j;
            mesh.decodePolyId(l.ref, s2, t2, j);
            if (t2 != ti || j >= static_cast<unsigned int>(polyCount) || seen[j]) continue;
            seen[j] = 1;
            stack.push_back(j);
        }
    }
    return part;
}

}  // namespace

size_t NavHierarchy::bytes() const {
    return nodes.size() * sizeof(Node) + first.size() * 4 + to.size() * 4 + cost.size() * 4 + byTile.size() * 4 + tileStart.size() * 12;
}

std::pair<uint32_t, uint32_t> NavHierarchy::nodesOf(int32_t tx, int32_t tz) const {
    const uint64_t key = tileKey(tx, tz);
    auto it = std::lower_bound(tileStart.begin(), tileStart.end(), key, [](const auto& e, uint64_t k) { return e.first < k; });
    if (it == tileStart.end() || it->first != key) return {0, 0};
    const uint32_t begin = it->second;
    const uint32_t end = std::next(it) == tileStart.end() ? static_cast<uint32_t>(byTile.size()) : std::next(it)->second;
    return {begin, end};
}

NavHierarchy buildHierarchy(const dtNavMesh& mesh, const NavigationSettings& settings) {
    NavHierarchy g;
    g.tileSize = static_cast<float>(mesh.getParams()->tileWidth);
    const int maxTiles = mesh.getMaxTiles();
    std::vector<TileParts> parts(static_cast<size_t>(maxTiles));
    // nodes: (tile, part, side) -> index; their edge midpoints are averaged
    std::map<std::tuple<int, uint32_t, uint8_t>, uint32_t> nodeOf;
    std::vector<int> nodeTile;  // tile index of each node
    std::vector<float> weight;
    struct Crossing {
        uint32_t node;
        dtPolyRef other;
    };
    std::vector<Crossing> crossings;
    for (int ti = 0; ti < maxTiles; ++ti) {
        const dtMeshTile* tile = mesh.getTile(ti);
        if (!tile || !tile->header) continue;
        const int polyCount = tile->header->polyCount;
        // connected parts inside the tile (links to polygons of the same tile)
        std::vector<uint32_t> parent(static_cast<size_t>(polyCount));
        for (int i = 0; i < polyCount; ++i) parent[static_cast<size_t>(i)] = static_cast<uint32_t>(i);
        for (int i = 0; i < polyCount; ++i) {
            const dtPoly& p = tile->polys[i];
            for (unsigned int k = p.firstLink; k != DT_NULL_LINK; k = tile->links[k].next) {
                const dtLink& l = tile->links[k];
                if (l.side != 0xff) continue;  // to another tile
                unsigned int salt, it, ip;
                mesh.decodePolyId(l.ref, salt, it, ip);
                if (static_cast<int>(it) != ti) continue;
                const uint32_t a = findRoot(parent, static_cast<uint32_t>(i)), b = findRoot(parent, ip);
                if (a != b) parent[std::max(a, b)] = std::min(a, b);
            }
        }
        TileParts& tp = parts[static_cast<size_t>(ti)];
        tp.part.resize(static_cast<size_t>(polyCount));
        for (int i = 0; i < polyCount; ++i) tp.part[static_cast<size_t>(i)] = findRoot(parent, static_cast<uint32_t>(i));
        // portals: polygons with links to the neighbor tile on a side, per part and side
        for (int i = 0; i < polyCount; ++i) {
            const dtPoly& p = tile->polys[i];
            if (p.getType() != DT_POLYTYPE_GROUND) continue;
            for (unsigned int k = p.firstLink; k != DT_NULL_LINK; k = tile->links[k].next) {
                const dtLink& l = tile->links[k];
                if (l.side == 0xff) continue;
                const auto key = std::make_tuple(ti, tp.part[static_cast<size_t>(i)], static_cast<uint8_t>(l.side));
                auto found = nodeOf.find(key);
                uint32_t node;
                if (found == nodeOf.end()) {
                    node = static_cast<uint32_t>(g.nodes.size());
                    nodeOf.emplace(key, node);
                    NavHierarchy::Node n;
                    n.tx = tile->header->x;
                    n.tz = tile->header->y;
                    n.side = static_cast<uint8_t>(l.side);
                    n.part = tp.part[static_cast<size_t>(i)];
                    n.poly = mesh.getPolyRefBase(tile) | static_cast<dtPolyRef>(i);
                    g.nodes.push_back(n);
                    nodeTile.push_back(ti);
                    weight.push_back(0.0f);
                } else {
                    node = found->second;
                }
                WorldPosition middle;
                if (l.edge < p.vertCount) {
                    double mid[3];
                    dtVlerp(mid, &tile->verts[p.verts[l.edge] * 3], &tile->verts[p.verts[(l.edge + 1) % p.vertCount] * 3], 0.5);
                    middle = fromDt(mid);
                } else {
                    middle = centroid(tile, p);  // where a link from the other tile lands: not at an edge (0xff)
                }
                NavHierarchy::Node& n = g.nodes[node];
                const float w = weight[node];
                if (w == 0.0f) n.position = middle;
                else n.position += (middle - n.position) * (1.0f / (w + 1.0f));
                weight[node] = w + 1.0f;
                crossings.push_back({node, l.ref});
            }
        }
    }
    // edges: across tile borders (to the neighbor's portal of the part that polygon is in, on the opposite side)
    std::vector<std::vector<std::pair<uint32_t, float>>> adjacency(g.nodes.size());
    for (const Crossing& c : crossings) {
        unsigned int salt, it, ip;
        mesh.decodePolyId(c.other, salt, it, ip);
        if (it >= parts.size() || ip >= parts[it].part.size()) continue;
        const uint8_t side = static_cast<uint8_t>((g.nodes[c.node].side + 4) % 8);
        auto found = nodeOf.find(std::make_tuple(static_cast<int>(it), parts[it].part[ip], side));
        if (found == nodeOf.end()) continue;
        auto& list = adjacency[c.node];
        if (std::none_of(list.begin(), list.end(), [&](const auto& e) { return e.first == found->second; }))
            list.emplace_back(found->second, dist(g.nodes[c.node].position, g.nodes[found->second].position));
    }
    // inside a tile: portals of one part, the length of the path between them over the part's polygons
    std::unordered_map<int, std::vector<uint32_t>> nodesByTile;
    for (uint32_t i = 0; i < g.nodes.size(); ++i) nodesByTile[nodeTile[i]].push_back(i);
    for (auto& [ti, list] : nodesByTile) {
        const dtMeshTile* tile = mesh.getTile(ti);
        const int polyCount = tile->header->polyCount;
        std::vector<WorldPosition> centers(static_cast<size_t>(polyCount));
        for (int i = 0; i < polyCount; ++i) centers[static_cast<size_t>(i)] = centroid(tile, tile->polys[i]);
        for (uint32_t a : list) {
            // Dijkstra over the tile's polygons from the portal's polygon
            unsigned int salt, it, start;
            mesh.decodePolyId(g.nodes[a].poly, salt, it, start);
            std::vector<float> d(static_cast<size_t>(polyCount), 1e30f);
            using Item = std::pair<float, uint32_t>;
            std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
            d[start] = 0.0f;
            open.push({0.0f, start});
            while (!open.empty()) {
                const auto [cost, i] = open.top();
                open.pop();
                if (cost > d[i]) continue;
                const dtPoly& p = tile->polys[i];
                for (unsigned int k = p.firstLink; k != DT_NULL_LINK; k = tile->links[k].next) {
                    const dtLink& l = tile->links[k];
                    if (l.side != 0xff) continue;
                    unsigned int s2, it2, j;
                    mesh.decodePolyId(l.ref, s2, it2, j);
                    if (static_cast<int>(it2) != ti || tile->polys[j].getType() != DT_POLYTYPE_GROUND) continue;
                    const float step = dist(centers[i], centers[j]) * settings.areaCost(areaOfDetour(tile->polys[j].getArea()));
                    if (cost + step < d[j]) {
                        d[j] = cost + step;
                        open.push({d[j], j});
                    }
                }
            }
            for (uint32_t b : list) {
                if (a == b || g.nodes[a].part != g.nodes[b].part) continue;
                unsigned int s3, it3, end;
                mesh.decodePolyId(g.nodes[b].poly, s3, it3, end);
                if (d[end] >= 1e29f) continue;
                // from the portal's middle to the polygon's, through the tile, to the other portal's middle
                const float c = d[end] + dist(g.nodes[a].position, centers[start]) + dist(centers[end], g.nodes[b].position);
                adjacency[a].emplace_back(b, c);
            }
        }
    }
    // compact (CSR), and the nodes of each tile
    g.first.assign(g.nodes.size() + 1, 0);
    for (uint32_t i = 0; i < g.nodes.size(); ++i) {
        auto& list = adjacency[i];
        std::sort(list.begin(), list.end());
        g.first[i + 1] = g.first[i] + static_cast<uint32_t>(list.size());
        for (const auto& [t, c] : list) {
            g.to.push_back(t);
            g.cost.push_back(c);
        }
    }
    std::vector<uint32_t> order(g.nodes.size());
    for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
        const uint64_t ka = tileKey(g.nodes[a].tx, g.nodes[a].tz), kb = tileKey(g.nodes[b].tx, g.nodes[b].tz);
        return ka != kb ? ka < kb : a < b;
    });
    g.byTile = order;
    for (uint32_t k = 0; k < order.size(); ++k) {
        const uint64_t key = tileKey(g.nodes[order[k]].tx, g.nodes[order[k]].tz);
        if (g.tileStart.empty() || g.tileStart.back().first != key) g.tileStart.emplace_back(key, k);
    }
    return g;
}

// ---------------------------------------------------------------- planning

namespace {
// The portals a plan may start from (end at): those of the point's part of its tile. A tile the instance carved has
// other polygons than the baked one, so its parts are numbered differently: then the portals on the sides the part
// links out of.
template <class Fn>
void portalsOf(const NavHierarchy& g, int32_t tx, int32_t tz, const Part& part, Fn&& fn) {
    const auto [b, e] = g.nodesOf(tx, tz);
    bool any = false;
    for (uint32_t k = b; k < e; ++k)
        if (g.nodes[g.byTile[k]].part == part.lowest) {
            fn(g.byTile[k]);
            any = true;
        }
    if (any) return;
    for (uint32_t k = b; k < e; ++k)
        if (part.sides >> (g.nodes[g.byTile[k]].side / 2) & 1u) fn(g.byTile[k]);
}
}  // namespace

bool HierarchyPlanner::begin(const NavHierarchy& g, const dtNavMesh& mesh, const WorldPosition& start, uint64_t startPoly, const WorldPosition& goal, uint64_t goalPoly) {
    graph_ = nullptr;
    path_.clear();
    if (g.empty()) return false;
    const dtMeshTile *st = nullptr, *gt = nullptr;
    const dtPoly *sp = nullptr, *gp = nullptr;
    if (dtStatusFailed(mesh.getTileAndPolyByRef(startPoly, &st, &sp)) || dtStatusFailed(mesh.getTileAndPolyByRef(goalPoly, &gt, &gp))) return false;
    const uint32_t n = static_cast<uint32_t>(g.nodes.size());
    if (stamp_.size() != n + 1) {
        stamp_.assign(n + 1, 0);
        score_.resize(n + 1);
        from_.resize(n + 1);
        goalPortal_.assign(n, 0);
        generation_ = 0;
    }
    if (++generation_ == 0) {  // wrapped: every stamp is old again
        std::fill(stamp_.begin(), stamp_.end(), 0u);
        std::fill(goalPortal_.begin(), goalPortal_.end(), 0u);
        generation_ = 1;
    }
    graph_ = &g;
    goal_ = goal;
    goalNode_ = n;
    expanded_ = 0;
    open_.clear();
    // only the portals of the part the start (the goal) is in: a roof or a closed yard in the same tile has none
    const Part startPart = partOf(mesh, st, startPoly, seen_, stack_), goalPart = partOf(mesh, gt, goalPoly, seen_, stack_);
    bool goals = false;
    portalsOf(g, gt->header->x, gt->header->y, goalPart, [&](uint32_t i) {
        goalPortal_[i] = generation_;
        goals = true;
    });
    portalsOf(g, st->header->x, st->header->y, startPart, [&](uint32_t i) {
        const float c = dist(start, g.nodes[i].position);
        if (c < score(i)) {
            setScore(i, c, UINT32_MAX);
            push(c + dist(g.nodes[i].position, goal), i);
        }
    });
    if (!goals || open_.empty()) {
        graph_ = nullptr;
        return false;
    }
    return true;
}

HierarchyPlanner::Result HierarchyPlanner::update(uint32_t maxNodes, uint32_t& used) {
    used = 0;
    if (!graph_) return Result::NoWay;
    const NavHierarchy& g = *graph_;
    while (!open_.empty() && used < maxNodes) {
        std::pop_heap(open_.begin(), open_.end(), std::greater<>());
        const auto [f, i] = open_.back();
        open_.pop_back();
        if (i == goalNode_) {
            // the plan: the portals back from the goal
            for (uint32_t k = from_[goalNode_]; k != UINT32_MAX; k = from_[k]) path_.push_back(k);
            std::reverse(path_.begin(), path_.end());
            graph_ = nullptr;
            return Result::Found;
        }
        ++used;
        ++expanded_;
        const float base = score(i);
        if (f - dist(g.nodes[i].position, goal_) > base + 1e-3f) continue;  // a stale entry
        if (goalPortal_[i] == generation_) {
            const float c = base + dist(g.nodes[i].position, goal_);
            if (c < score(goalNode_)) {
                setScore(goalNode_, c, i);
                push(c, goalNode_);
            }
        }
        for (uint32_t e = g.first[i]; e < g.first[i + 1]; ++e) {
            const uint32_t j = g.to[e];
            const float c = base + g.cost[e];
            if (c < score(j)) {
                setScore(j, c, i);
                push(c + dist(g.nodes[j].position, goal_), j);
            }
        }
    }
    if (!open_.empty()) return Result::Running;
    graph_ = nullptr;
    return Result::NoWay;
}

size_t HierarchyPlanner::bytes() const {
    return stamp_.capacity() * 4 + score_.capacity() * 4 + from_.capacity() * 4 + goalPortal_.capacity() * 4 + open_.capacity() * sizeof(open_[0]) +
           path_.capacity() * 4 + seen_.capacity() + stack_.capacity() * 4;
}

bool planOverHierarchy(const NavHierarchy& g, const dtNavMesh& mesh, const dtNavMeshQuery& /*query*/, const dtQueryFilter& /*filter*/, const WorldPosition& start,
                       uint64_t startPoly, const WorldPosition& goal, uint64_t goalPoly, std::vector<WorldPosition>& waypoints, uint32_t* expanded) {
    waypoints.clear();
    HierarchyPlanner planner;
    uint32_t used = 0;
    const bool found = planner.begin(g, mesh, start, startPoly, goal, goalPoly) && planner.update(UINT32_MAX, used) == HierarchyPlanner::Result::Found;
    if (expanded) *expanded = used;
    if (!found) return false;
    for (uint32_t i : planner.nodes()) waypoints.push_back(g.nodes[i].position);
    waypoints.push_back(goal);
    return true;
}

// ---------------------------------------------------------------- files

bool NavHierarchy::write(const std::filesystem::path& file, std::string* error) const {
    const std::filesystem::path temp = std::filesystem::path(file).concat(".tmp");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        auto put = [&](const void* p, size_t n) { out.write(static_cast<const char*>(p), static_cast<std::streamsize>(n)); };
        const uint32_t header[4] = {0x5047454Du /* "MEGP" */, kVersion, static_cast<uint32_t>(nodes.size()), static_cast<uint32_t>(to.size())};
        put(header, sizeof(header));
        put(&tileSize, 4);
        put(nodes.data(), nodes.size() * sizeof(Node));
        put(first.data(), first.size() * 4);
        put(to.data(), to.size() * 4);
        put(cost.data(), cost.size() * 4);
        put(byTile.data(), byTile.size() * 4);
        const uint32_t tiles = static_cast<uint32_t>(tileStart.size());
        put(&tiles, 4);
        put(tileStart.data(), tileStart.size() * sizeof(tileStart[0]));
        if (!out) {
            if (error) *error = "cannot write " + temp.string();
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(temp, file, ec);
    if (ec) {
        std::filesystem::copy_file(temp, file, std::filesystem::copy_options::overwrite_existing, ec);
        std::error_code ignored;
        std::filesystem::remove(temp, ignored);
    }
    if (ec && error) *error = "cannot write " + file.string();
    return !ec;
}

bool NavHierarchy::read(const std::filesystem::path& file, std::string* error) {
    vfs::IStream in(file);
    auto get = [&](void* p, size_t n) {
        in.read(static_cast<char*>(p), static_cast<std::streamsize>(n));
        return static_cast<bool>(in);
    };
    uint32_t header[4];
    if (!in || !get(header, sizeof(header)) || header[0] != 0x5047454Du || (header[1] != kVersion && header[1] != 1) || header[2] > (1u << 26) || header[3] > (1u << 28)) {
        if (error) *error = file.string() + ": not a navigation graph of this version";
        return false;
    }
    nodes.resize(header[2]);
    first.resize(header[2] + 1);
    to.resize(header[3]);
    cost.resize(header[3]);
    byTile.resize(header[2]);
    const auto getNodes = [&] {
        if (header[1] == kVersion) return get(nodes.data(), nodes.size() * sizeof(Node));
        std::vector<NodeV1> old(nodes.size());
        if (!get(old.data(), old.size() * sizeof(NodeV1))) return false;
        for (size_t i = 0; i < old.size(); ++i) {
            const NodeV1& o = old[i];
            nodes[i] = {o.tx, o.tz, o.side, o.part, Vec3{o.position[0], o.position[1], o.position[2]}, o.poly};
        }
        return true;
    };
    uint32_t tiles = 0;
    if (!get(&tileSize, 4) || !getNodes() || !get(first.data(), first.size() * 4) || !get(to.data(), to.size() * 4) ||
        !get(cost.data(), cost.size() * 4) || !get(byTile.data(), byTile.size() * 4) || !get(&tiles, 4) || tiles > (1u << 26)) {
        if (error) *error = file.string() + ": truncated";
        return false;
    }
    tileStart.resize(tiles);
    if (!get(tileStart.data(), tileStart.size() * sizeof(tileStart[0]))) {
        if (error) *error = file.string() + ": truncated";
        return false;
    }
    return true;
}

}  // namespace me::nav
