#include "me/navigation/NavWalkable.h"

#include <algorithm>
#include <cmath>
#include <type_traits>
#include <utility>

#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include "me/navigation/NavQuery.h"

namespace me::nav {

namespace {

using Real = std::remove_cvref_t<decltype(dtMeshHeader::walkableHeight)>;  // what Detour calculates with

Vec3 vec(const Real* v) { return {static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2])}; }

class MeshGround final : public WalkableGround {
public:
    MeshGround(std::shared_ptr<const NavMeshSet> set, const LoadedAgentMesh& agent) : set_(std::move(set)), agent_(agent) { query_.init(agent.mesh.get(), 64); }

    float height() const override { return agent_.type.height; }

    void polygons(Vec3 min, Vec3 max, std::vector<Polygon>& out) const override {
        const dtNavMesh& mesh = *agent_.mesh;
        for (int i = 0; i < mesh.getMaxTiles(); ++i) {
            const dtMeshTile* tile = mesh.getTile(i);
            if (!tile || !tile->header) continue;
            const Vec3 low = vec(tile->header->bmin), high = vec(tile->header->bmax);
            if (low.x > max.x || high.x < min.x || low.y > max.y || high.y < min.y || low.z > max.z || high.z < min.z) continue;
            const dtPolyRef base = mesh.getPolyRefBase(tile);
            for (int p = 0; p < tile->header->polyCount; ++p) {
                const dtPoly& poly = tile->polys[p];
                if (poly.getType() == DT_POLYTYPE_OFFMESH_CONNECTION) continue;
                Polygon polygon;
                polygon.id = base | static_cast<dtPolyRef>(p);
                Vec3 from{1e30f, 0, 1e30f}, to{-1e30f, 0, -1e30f};
                for (int v = 0; v < poly.vertCount; ++v) {
                    const Vec3 corner = vec(&tile->verts[poly.verts[v] * 3]);
                    from = {std::min(from.x, corner.x), 0, std::min(from.z, corner.z)};
                    to = {std::max(to.x, corner.x), 0, std::max(to.z, corner.z)};
                    polygon.corners.push_back(corner);
                }
                // (only seen from above: the ground between the corners may be higher or lower than they are)
                if (from.x > max.x || to.x < min.x || from.z > max.z || to.z < min.z) continue;
                for (unsigned int l = poly.firstLink; l != DT_NULL_LINK; l = tile->links[l].next) addPortal(mesh, *tile, poly, tile->links[l], polygon);
                out.push_back(std::move(polygon));
            }
        }
    }

    bool heightAt(uint64_t polygon, Vec3 at, float& y) const override {
        double height = 0.0;
        if (!query_.polyHeight(polygon, at, height)) return false;
        y = static_cast<float>(height);
        return true;
    }

    bool straight(uint64_t polygon, Vec3 from, Vec3 to) const override {
        const Real a[3] = {from.x, from.y, from.z}, b[3] = {to.x, to.y, to.z};
        const float dx = to.x - from.x, dz = to.z - from.z;
        dtPolyRef last = polygon;
        if (dx * dx + dz * dz > 1e-6f) {
            constexpr int kMaxPath = 256;
            dtPolyRef path[kMaxPath];
            Real t = 0, normal[3];
            int count = 0;
            const dtStatus status = query_.detour()->raycast(polygon, a, b, &filter_, &t, normal, path, &count, kMaxPath);
            if (dtStatusFailed(status) || dtStatusDetail(status, DT_BUFFER_TOO_SMALL) || t <= 1 || count == 0) return false;
            last = path[count - 1];
        }
        // there, or on a floor above or below it
        double y = 0.0;
        return !query_.polyHeight(last, to, y) || std::fabs(y - to.y) < static_cast<double>(std::min(0.5f, 0.5f * height()));
    }

private:
    static void addPortal(const dtNavMesh& mesh, const dtMeshTile& tile, const dtPoly& poly, const dtLink& link, Polygon& polygon) {
        const dtMeshTile* otherTile = nullptr;
        const dtPoly* other = nullptr;
        if (link.edge >= poly.vertCount || dtStatusFailed(mesh.getTileAndPolyByRef(link.ref, &otherTile, &other)) ||
            other->getType() == DT_POLYTYPE_OFFMESH_CONNECTION)
            return;
        const Vec3 a = vec(&tile.verts[poly.verts[link.edge] * 3]), b = vec(&tile.verts[poly.verts[(link.edge + 1) % poly.vertCount] * 3]);
        // at a tile's border the link may be only a part of the edge
        const float t = link.side == 0xff ? 0.5f : 0.5f * static_cast<float>(link.bmin + link.bmax) / 255.0f;
        polygon.portals.push_back({link.ref, a + (b - a) * t});
    }

    std::shared_ptr<const NavMeshSet> set_;  // (owns the mesh)
    const LoadedAgentMesh& agent_;
    mutable NavQuery query_;
    dtQueryFilter filter_;  // every area
};

}  // namespace

std::vector<std::shared_ptr<const WalkableGround>> walkableGrounds(std::shared_ptr<const NavMeshSet> set) {
    std::vector<std::shared_ptr<const WalkableGround>> out;
    if (!set) return out;
    for (const LoadedAgentMesh& agent : set->agents)
        if (agent.mesh && agent.polygons > 0) out.push_back(std::make_shared<MeshGround>(set, agent));
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a->height() > b->height(); });
    return out;
}

}  // namespace me::nav
