// Queries on a navigation mesh: Detour behind a small API (points, rays, lines, paths).
#include "me/navigation/NavQuery.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <vector>

#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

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
    float getCost(const float* pa, const float* pb, const dtPolyRef, const dtMeshTile*, const dtPoly*, const dtPolyRef, const dtMeshTile*,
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
const float kExtents[3] = {2.0f, 4.0f, 2.0f};  // findNearestPoly's box around a point (half sizes)

thread_local uint32_t* t_rng = nullptr;
float randomFloat() {
    uint32_t& s = *t_rng;  // xorshift32
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return static_cast<float>(s >> 8) * (1.0f / 16777216.0f);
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

bool NavQuery::polyHeight(uint64_t poly, Vec3 position, float& height) const {
    const float p[3] = {position.x, position.y, position.z};
    return mesh_ && dtStatusSucceed(query_->getPolyHeight(poly, p, &height));
}

bool NavQuery::samplePosition(Vec3 position, float maxDistance, const AreaFilter& filter, NavPoint& out) const {
    if (!mesh_) return false;
    const float p[3] = {position.x, position.y, position.z};
    const float r = std::max(maxDistance, 0.01f);
    const float ext[3] = {r, std::max(2.0f * r, 2.0f), r};
    dtPolyRef ref = 0;
    float nearest[3];
    bool overPoly = false;
    if (dtStatusFailed(query_->findNearestPoly(p, ext, &filter.detour(), &ref, nearest, &overPoly)) || !ref) return false;
    const float dx = nearest[0] - p[0], dz = nearest[2] - p[2];
    if (dx * dx + dz * dz > r * r) return false;
    out.position = {nearest[0], nearest[1], nearest[2]};
    out.poly = ref;
    out.area = areaOf(ref);
    return true;
}

bool NavQuery::randomPointInRadius(Vec3 center, float radius, const AreaFilter& filter, uint32_t& rngState, NavPoint& out) const {
    NavPoint start;
    if (!samplePosition(center, std::max(radius, 1.0f), filter, start)) return false;
    if (rngState == 0) rngState = 0x9E3779B9u;
    t_rng = &rngState;
    // Detour picks a polygon reachable within the radius and a point anywhere in it: big polygons put
    // points outside. A few tries keep the first inside the circle, else the closest one.
    const float c[3] = {start.position.x, start.position.y, start.position.z};
    const float r = std::max(radius, 0.01f);
    dtPolyRef best = 0;
    float bestPoint[3] = {0, 0, 0}, bestDistance = 1e30f;
    for (int attempt = 0; attempt < 8; ++attempt) {
        dtPolyRef ref = 0;
        float pt[3];
        if (dtStatusFailed(query_->findRandomPointAroundCircle(start.poly, c, r, &filter.detour(), randomFloat, &ref, pt)) || !ref) break;
        const float dx = pt[0] - c[0], dz = pt[2] - c[2], d = dx * dx + dz * dz;
        if (d < bestDistance) {
            bestDistance = d;
            best = ref;
            dtVcopy(bestPoint, pt);
        }
        if (d <= r * r) break;
    }
    t_rng = nullptr;
    if (!best) return false;
    out.position = {bestPoint[0], bestPoint[1], bestPoint[2]};
    out.poly = best;
    out.area = areaOf(best);
    return true;
}

float raycastStep(const dtNavMesh& mesh) { return std::max(1.0f, mesh.getParams()->tileWidth * 0.5f); }

namespace {

// Ray (o + t d) against triangle (a, b, c), both sides. t in [0, tmax].
bool rayTriangle(const float* o, const float* d, const float* a, const float* b, const float* c, float tmax, float& t) {
    float e1[3], e2[3], p[3], q[3], s[3];
    dtVsub(e1, b, a);
    dtVsub(e2, c, a);
    dtVcross(p, d, e2);
    const float det = dtVdot(e1, p);
    if (std::abs(det) < 1e-10f) return false;
    const float inv = 1.0f / det;
    dtVsub(s, o, a);
    const float u = dtVdot(s, p) * inv;
    if (u < 0.0f || u > 1.0f) return false;
    dtVcross(q, s, e1);
    const float v = dtVdot(d, q) * inv;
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

bool NavQuery::raycast(Vec3 origin, Vec3 direction, float maxDistance, const AreaFilter& filter, NavHit& out) const {
    if (!mesh_ || maxDistance <= 0.0f) return false;
    Vec3 dir = normalize(direction);
    if (dot(dir, dir) < 0.5f) return false;
    const float o[3] = {origin.x, origin.y, origin.z}, d[3] = {dir.x, dir.y, dir.z};
    const float step = raycastStep(*mesh_);
    float best = maxDistance;
    bool found = false;
    std::vector<dtPolyRef> polys;
    PolyCollector collector;
    collector.out = &polys;
    // pieces of the ray in order: the nearest hit is in the first piece that has one (or a later
    // piece's polygons reach back into it: they are tested too, so keep going while best > piece start)
    for (float t0 = 0.0f; t0 < best; t0 += step) {
        const float t1 = std::min(t0 + step, best);
        float a[3], b[3], center[3], half[3];
        dtVmad(a, o, d, t0);
        dtVmad(b, o, d, t1);
        for (int k = 0; k < 3; ++k) {
            center[k] = 0.5f * (a[k] + b[k]);
            half[k] = 0.5f * std::abs(b[k] - a[k]) + 0.05f;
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
                const float* v[3];
                for (int k = 0; k < 3; ++k)
                    v[k] = tri[k] < poly->vertCount ? &tile->verts[poly->verts[tri[k]] * 3] : &tile->detailVerts[(pd->vertBase + (tri[k] - poly->vertCount)) * 3];
                float t = 0.0f;
                if (rayTriangle(o, d, v[0], v[1], v[2], best, t) && (!found || t < best)) {
                    best = t;
                    found = true;
                    float e1[3], e2[3], n[3];
                    dtVsub(e1, v[1], v[0]);
                    dtVsub(e2, v[2], v[0]);
                    dtVcross(n, e1, e2);
                    dtVnormalize(n);
                    if (n[1] < 0.0f) dtVscale(n, n, -1.0f);  // the walkable side is up
                    out.normal = {n[0], n[1], n[2]};
                    out.poly = ref;
                    out.area = areaOfDetour(poly->getArea());
                }
            }
        }
        if (found && best <= t1) break;
    }
    if (!found) return false;
    out.distance = best;
    out.position = origin + dir * best;
    return true;
}

bool NavQuery::linecast(Vec3 a, Vec3 b, const AreaFilter& filter, NavHit& out) const {
    out = NavHit{};
    NavPoint start;
    if (!samplePosition(a, 1.0f, filter, start)) return false;
    const float s[3] = {start.position.x, start.position.y, start.position.z}, e[3] = {b.x, b.y, b.z};
    float t = 0.0f, normal[3] = {0, 0, 0};
    dtPolyRef path[256];
    int count = 0;
    if (dtStatusFailed(query_->raycast(start.poly, s, e, &filter.detour(), &t, normal, path, &count, 256))) return false;
    const dtPolyRef last = count > 0 ? path[count - 1] : start.poly;
    const bool blocked = t <= 1.0f;
    const float f = blocked ? t : 1.0f;
    Vec3 p{s[0] + (e[0] - s[0]) * f, s[1] + (e[1] - s[1]) * f, s[2] + (e[2] - s[2]) * f};
    float h = p.y;
    if (polyHeight(last, p, h)) p.y = h;
    out.position = p;
    out.normal = {normal[0], normal[1], normal[2]};
    out.poly = last;
    out.area = areaOf(last);
    const float dx = p.x - s[0], dz = p.z - s[2];
    out.distance = std::sqrt(dx * dx + dz * dz);
    return blocked;
}

int NavQuery::findPath(Vec3 a, Vec3 b, const AreaFilter& filter, Vec3* corners, int maxCorners, PathResult* result) {
    if (result) *result = PathResult::None;
    if (!mesh_ || maxCorners < 2) return 0;
    NavPoint start, end;
    if (!samplePosition(a, 2.0f, filter, start) || !samplePosition(b, 2.0f, filter, end)) return 0;
    std::vector<dtPolyRef> path(std::max<uint32_t>(maxNodes_, 256));
    int count = 0;
    const float s[3] = {start.position.x, start.position.y, start.position.z}, e[3] = {end.position.x, end.position.y, end.position.z};
    const dtStatus status = query_->findPath(start.poly, end.poly, s, e, &filter.detour(), path.data(), &count, static_cast<int>(path.size()));
    if (dtStatusFailed(status) || count == 0) return 0;
    float target[3] = {e[0], e[1], e[2]};
    const bool complete = path[count - 1] == end.poly;
    if (!complete) query_->closestPointOnPoly(path[count - 1], e, target, nullptr);  // as close as it gets
    std::vector<float> straight(static_cast<size_t>(maxCorners) * 3);
    int n = 0;
    if (dtStatusFailed(query_->findStraightPath(s, target, path.data(), count, straight.data(), nullptr, nullptr, &n, maxCorners))) return 0;
    for (int i = 0; i < n; ++i) corners[i] = {straight[3 * i], straight[3 * i + 1], straight[3 * i + 2]};
    if (result) *result = complete && !dtStatusDetail(status, DT_PARTIAL_RESULT) ? PathResult::Complete : PathResult::Partial;
    return n;
}

bool NavQuery::isReachable(Vec3 a, Vec3 b, const AreaFilter& filter) {
    PathResult result = PathResult::None;
    Vec3 buffer[64];  // only whether the polygon path is complete matters
    return findPath(a, b, filter, buffer, 64, &result) > 0 && result == PathResult::Complete;
}

}  // namespace me::nav
