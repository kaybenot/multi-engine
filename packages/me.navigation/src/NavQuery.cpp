// Queries on a navigation mesh: Detour behind a small API (points, rays, lines, paths).
#include "me/navigation/NavQuery.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <vector>

#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include "NavDetour.h"
#include "me/core/Math.h"
#include "me/navigation/NavMeshBuild.h"

namespace me::nav {

// ---------------------------------------------------------------- filter

class AreaFilter::Impl final : public dtQueryFilter {
public:
    explicit Impl(const AreaFilter& owner) : owner_(owner) { setIncludeFlags(kPolyFlagWalk); }
    bool passFilter(const dtPolyRef ref, const dtMeshTile* tile, const dtPoly* poly) const override {
        if (!dtQueryFilter::passFilter(ref, tile, poly)) return false;
        const uint32_t area = areaOfDetour(poly->getArea());
        if (area >= 32 || !(owner_.mask_ >> area & 1u)) return false;
        return !owner_.disabled_ || owner_.disabled_->empty() || !owner_.disabled_->count(ref);
    }
    double getCost(const double* pa, const double* pb, const dtPolyRef, const dtMeshTile*, const dtPoly*, const dtPolyRef, const dtMeshTile*,
                  const dtPoly* curPoly, const dtPolyRef, const dtMeshTile*, const dtPoly*) const override {
        const uint32_t area = areaOfDetour(curPoly->getArea());
        return dtVdist(pa, pb) * (area < 32 ? owner_.costs_[area] : 1.0f);
    }

private:
    const AreaFilter& owner_;
};

AreaFilter::AreaFilter() {
    std::fill(std::begin(costs_), std::end(costs_), 1.0f);
    filter_ = new Impl(*this);
}
AreaFilter::~AreaFilter() { delete filter_; }
AreaFilter::AreaFilter(const AreaFilter& o) : mask_(o.mask_), disabled_(o.disabled_) {
    std::copy(std::begin(o.costs_), std::end(o.costs_), std::begin(costs_));
    filter_ = new Impl(*this);
}
AreaFilter& AreaFilter::operator=(const AreaFilter& o) {
    mask_ = o.mask_;
    disabled_ = o.disabled_;
    std::copy(std::begin(o.costs_), std::end(o.costs_), std::begin(costs_));
    return *this;
}
void AreaFilter::setAreas(const NavigationSettings& settings, uint32_t areaMask) {
    for (uint32_t i = 0; i < 32; ++i) costs_[i] = settings.areaCost(i);
    mask_ = areaMask & ~(1u << kNavAreaNotWalkable);
}
void AreaFilter::setMask(uint32_t areaMask) { mask_ = areaMask & ~(1u << kNavAreaNotWalkable); }

// ---------------------------------------------------------------- query

namespace {
thread_local uint32_t* t_rng = nullptr;
double randomFloat() {
    uint32_t& s = *t_rng;  // xorshift32
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return static_cast<double>(s >> 8) * (1.0 / 16777216.0);
}
}  // namespace

NavQuery::NavQuery() : query_(dtAllocNavMeshQuery()) {}
NavQuery::~NavQuery() { dtFreeNavMeshQuery(query_); }

bool NavQuery::init(const dtNavMesh* mesh, uint32_t maxNodes) {
    if (mesh == mesh_ && maxNodes == maxNodes_) return mesh_ != nullptr;
    mesh_ = mesh;
    maxNodes_ = maxNodes;
    if (!mesh) return false;
    return dtStatusSucceed(query_->init(mesh, static_cast<int>(std::clamp<uint32_t>(maxNodes, 64, 65535))));
}

uint32_t NavQuery::areaOf(uint64_t poly) const {
    const dtMeshTile* tile = nullptr;
    const dtPoly* p = nullptr;
    if (!mesh_ || dtStatusFailed(mesh_->getTileAndPolyByRef(poly, &tile, &p))) return kNavAreaWalkable;
    return areaOfDetour(p->getArea());
}

bool NavQuery::polyHeight(uint64_t poly, const WorldPosition& position, double& height) const {
    return mesh_ && dtStatusSucceed(query_->getPolyHeight(poly, DtPos(position), &height));
}

bool NavQuery::samplePosition(const WorldPosition& position, float maxDistance, const AreaFilter& filter, NavPoint& out) const {
    if (!mesh_) return false;
    const DtPos at(position);
    const double* p = at;
    const float r = std::max(maxDistance, 0.01f);
    const double ext[3] = {r, std::max(2.0f * r, 2.0f), r};
    dtPolyRef ref = 0;
    double nearest[3];
    bool overPoly = false;
    if (dtStatusFailed(query_->findNearestPoly(p, ext, &filter.detour(), &ref, nearest, &overPoly)) || !ref) return false;
    const double dx = nearest[0] - p[0], dz = nearest[2] - p[2];
    if (dx * dx + dz * dz > r * r) return false;
    out.position = fromDt(nearest);
    out.poly = ref;
    out.area = areaOf(ref);
    return true;
}

bool NavQuery::randomPointInRadius(const WorldPosition& center, float radius, const AreaFilter& filter, uint32_t& rngState, NavPoint& out) const {
    NavPoint start;
    if (!samplePosition(center, std::max(radius, 1.0f), filter, start)) return false;
    if (rngState == 0) rngState = 0x9E3779B9u;
    t_rng = &rngState;
    // Detour picks a polygon reachable within the radius and a point anywhere in it: big polygons put
    // points outside. A few tries keep the first inside the circle, else the closest one.
    const DtPos middle(start.position);
    const double* c = middle;
    const float r = std::max(radius, 0.01f);
    dtPolyRef best = 0;
    double bestPoint[3] = {0, 0, 0}, bestDistance = 1e30;
    for (int attempt = 0; attempt < 8; ++attempt) {
        dtPolyRef ref = 0;
        double pt[3];
        if (dtStatusFailed(query_->findRandomPointAroundCircle(start.poly, c, r, &filter.detour(), randomFloat, &ref, pt)) || !ref) break;
        const double dx = pt[0] - c[0], dz = pt[2] - c[2], d = dx * dx + dz * dz;
        if (d < bestDistance) {
            bestDistance = d;
            best = ref;
            dtVcopy(bestPoint, pt);
        }
        if (d <= r * r) break;
    }
    t_rng = nullptr;
    if (!best) return false;
    out.position = fromDt(bestPoint);
    out.poly = best;
    out.area = areaOf(best);
    return true;
}

float raycastStep(const dtNavMesh& mesh) { return std::max(1.0f, static_cast<float>(mesh.getParams()->tileWidth) * 0.5f); }

namespace {

// Ray (o + t d) against triangle (a, b, c), both sides. t in [0, tmax].
bool rayTriangle(const double* o, const double* d, const double* a, const double* b, const double* c, double tmax, double& t) {
    double e1[3], e2[3], p[3], q[3], s[3];
    dtVsub(e1, b, a);
    dtVsub(e2, c, a);
    dtVcross(p, d, e2);
    const double det = dtVdot(e1, p);
    if (std::abs(det) < 1e-10) return false;
    const double inv = 1.0 / det;
    dtVsub(s, o, a);
    const double u = dtVdot(s, p) * inv;
    if (u < 0.0f || u > 1.0f) return false;
    dtVcross(q, s, e1);
    const double v = dtVdot(d, q) * inv;
    if (v < 0.0f || u + v > 1.0f) return false;
    t = dtVdot(e2, q) * inv;
    return t >= 0.0f && t <= tmax;
}

// Collects the polygons queryPolygons finds (no limit).
class PolyCollector final : public dtPolyQuery {
public:
    std::vector<dtPolyRef>* out = nullptr;
    void process(const dtMeshTile*, dtPoly** polys, dtPolyRef* refs, int count) override {
        for (int i = 0; i < count; ++i)
            if (polys[i]->getType() == DT_POLYTYPE_GROUND) out->push_back(refs[i]);
    }
};

}  // namespace

bool NavQuery::raycast(const WorldPosition& origin, Vec3 direction, float maxDistance, const AreaFilter& filter, NavHit& out) const {
    if (!mesh_ || maxDistance <= 0.0f) return false;
    Vec3 dir = normalize(direction);
    if (dot(dir, dir) < 0.5f) return false;
    const DtPos from(origin);
    const double* o = from;
    const double d[3] = {dir.x, dir.y, dir.z};
    const double step = raycastStep(*mesh_);
    double best = maxDistance;
    if (best > 64.0 * step) {  // "as far as it goes": only as far as there is mesh
        double end = 0.0;
        for (int i = 0; i < mesh_->getMaxTiles(); ++i) {
            const dtMeshTile* tile = mesh_->getTile(i);
            if (!tile || !tile->header) continue;
            for (int corner = 0; corner < 8; ++corner) {
                const double at[3] = {corner & 1 ? tile->header->bmax[0] : tile->header->bmin[0], corner & 2 ? tile->header->bmax[1] : tile->header->bmin[1],
                                      corner & 4 ? tile->header->bmax[2] : tile->header->bmin[2]};
                double to[3];
                dtVsub(to, at, o);
                end = std::max(end, dtVdot(to, d));
            }
        }
        best = std::min(best, end + 1.0);
    }
    bool found = false;
    std::vector<dtPolyRef> polys;
    PolyCollector collector;
    collector.out = &polys;
    // pieces of the ray in order: the nearest hit is in the first piece that has one (or a later
    // piece's polygons reach back into it: they are tested too, so keep going while best > piece start)
    for (double t0 = 0.0; t0 < best; t0 += step) {
        const double t1 = std::min(t0 + step, best);
        double a[3], b[3], center[3], half[3];
        dtVmad(a, o, d, t0);
        dtVmad(b, o, d, t1);
        for (int k = 0; k < 3; ++k) {
            center[k] = 0.5 * (a[k] + b[k]);
            half[k] = 0.5 * std::abs(b[k] - a[k]) + 0.05;
        }
        polys.clear();
        query_->queryPolygons(center, half, &filter.detour(), &collector);
        for (dtPolyRef ref : polys) {
            const dtMeshTile* tile = nullptr;
            const dtPoly* poly = nullptr;
            if (dtStatusFailed(mesh_->getTileAndPolyByRef(ref, &tile, &poly))) continue;
            const auto pi = static_cast<unsigned int>(poly - tile->polys);
            const dtPolyDetail* pd = &tile->detailMeshes[pi];
            for (int j = 0; j < pd->triCount; ++j) {
                const unsigned char* tri = &tile->detailTris[(pd->triBase + static_cast<unsigned int>(j)) * 4];
                const double* v[3];
                for (int k = 0; k < 3; ++k)
                    v[k] = tri[k] < poly->vertCount ? &tile->verts[poly->verts[tri[k]] * 3] : &tile->detailVerts[(pd->vertBase + (tri[k] - poly->vertCount)) * 3];
                double t = 0.0;
                if (rayTriangle(o, d, v[0], v[1], v[2], best, t) && (!found || t < best)) {
                    best = t;
                    found = true;
                    double e1[3], e2[3], n[3];
                    dtVsub(e1, v[1], v[0]);
                    dtVsub(e2, v[2], v[0]);
                    dtVcross(n, e1, e2);
                    dtVnormalize(n);
                    if (n[1] < 0.0) dtVscale(n, n, -1.0);  // the walkable side is up
                    out.normal = fromDt(n);
                    out.poly = ref;
                    out.area = areaOfDetour(poly->getArea());
                }
            }
        }
        if (found && best <= t1) break;
    }
    if (!found) return false;
    double hit[3];
    dtVmad(hit, o, d, best);
    out.distance = static_cast<float>(best);
    out.position = fromDt(hit);
    return true;
}

bool NavQuery::linecast(const WorldPosition& a, const WorldPosition& b, const AreaFilter& filter, NavHit& out) const {
    out = NavHit{};
    NavPoint start;
    if (!samplePosition(a, 1.0f, filter, start)) return false;
    const DtPos from(start.position), to(b);
    const double *s = from, *e = to;
    double t = 0.0, normal[3] = {0, 0, 0};
    dtPolyRef path[256];
    int count = 0;
    if (dtStatusFailed(query_->raycast(start.poly, s, e, &filter.detour(), &t, normal, path, &count, 256))) return false;
    const dtPolyRef last = count > 0 ? path[count - 1] : start.poly;
    const bool blocked = t <= 1.0;
    double p[3];
    dtVlerp(p, s, e, blocked ? t : 1.0);
    query_->getPolyHeight(last, p, &p[1]);  // (outside the polygon: left as it is)
    out.position = fromDt(p);
    out.normal = fromDt(normal);
    out.poly = last;
    out.area = areaOf(last);
    const double dx = p[0] - s[0], dz = p[2] - s[2];
    out.distance = static_cast<float>(std::sqrt(dx * dx + dz * dz));
    return blocked;
}

int NavQuery::findPath(const WorldPosition& a, const WorldPosition& b, const AreaFilter& filter, WorldPosition* corners, int maxCorners, PathResult* result) {
    if (result) *result = PathResult::None;
    if (!mesh_ || maxCorners < 2) return 0;
    NavPoint start, end;
    if (!samplePosition(a, 2.0f, filter, start) || !samplePosition(b, 2.0f, filter, end)) return 0;
    std::vector<dtPolyRef> path(std::max<uint32_t>(maxNodes_, 256));
    int count = 0;
    const DtPos from(start.position), to(end.position);
    const double *s = from, *e = to;
    const dtStatus status = query_->findPath(start.poly, end.poly, s, e, &filter.detour(), path.data(), &count, static_cast<int>(path.size()));
    if (dtStatusFailed(status) || count == 0) return 0;
    double target[3] = {e[0], e[1], e[2]};
    const bool complete = path[count - 1] == end.poly;
    if (!complete) query_->closestPointOnPoly(path[count - 1], e, target, nullptr);  // as close as it gets
    std::vector<double> straight(static_cast<size_t>(maxCorners) * 3);
    int n = 0;
    if (dtStatusFailed(query_->findStraightPath(s, target, path.data(), count, straight.data(), nullptr, nullptr, &n, maxCorners))) return 0;
    for (int i = 0; i < n; ++i) corners[i] = fromDt(&straight[static_cast<size_t>(3 * i)]);
    if (result) *result = complete && !dtStatusDetail(status, DT_PARTIAL_RESULT) ? PathResult::Complete : PathResult::Partial;
    return n;
}

bool NavQuery::isReachable(const WorldPosition& a, const WorldPosition& b, const AreaFilter& filter) {
    PathResult result = PathResult::None;
    WorldPosition buffer[64];  // only whether the polygon path is complete matters
    return findPath(a, b, filter, buffer, 64, &result) > 0 && result == PathResult::Complete;
}

}  // namespace me::nav
