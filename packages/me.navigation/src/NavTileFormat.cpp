#include "NavTileFormat.h"

#include <cstring>

#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourTileCacheBuilder.h>

namespace me::nav {

namespace {

// Detour 1.6 as it is written by its authors: version 7 of the tiles, version 1 of the layers.
struct OldMeshHeader {
    int32_t magic, version, x, y, layer;
    uint32_t userId;
    int32_t polyCount, vertCount, maxLinkCount, detailMeshCount, detailVertCount, detailTriCount, bvNodeCount, offMeshConCount, offMeshBase;
    float walkableHeight, walkableRadius, walkableClimb;
    float bmin[3], bmax[3];
    float bvQuantFactor;
};
static_assert(sizeof(OldMeshHeader) == 100);

struct OldOffMeshConnection {
    float pos[6];
    float rad;
    uint16_t poly;
    uint8_t flags, side;
    uint32_t userId;
};
static_assert(sizeof(OldOffMeshConnection) == 36);

struct OldLayerHeader {
    int32_t magic, version, tx, ty, tlayer;
    float bmin[3], bmax[3];
    uint16_t hmin, hmax;
    uint8_t width, height, minx, maxx, miny, maxy;
};
static_assert(sizeof(OldLayerHeader) == 56);

constexpr int32_t kOldTileVersion = 7, kOldLayerVersion = 1;
constexpr size_t align4(size_t n) { return (n + 3) & ~size_t{3}; }

void widen(const float* from, double* to, size_t count) {
    for (size_t i = 0; i < count; ++i) to[i] = from[i];
}

}  // namespace

bool tileFromFloats(std::vector<uint8_t>& data) {
    OldMeshHeader h;
    if (data.size() < sizeof(h)) return false;
    std::memcpy(&h, data.data(), sizeof(h));
    if (h.magic != DT_NAVMESH_MAGIC || h.version != kOldTileVersion) return false;
    for (const int32_t count : {h.polyCount, h.vertCount, h.maxLinkCount, h.detailMeshCount, h.detailVertCount, h.detailTriCount, h.bvNodeCount, h.offMeshConCount})
        if (count < 0 || count > (1 << 24)) return false;
    const auto n = [](int32_t count) { return static_cast<size_t>(count); };
    // the parts one after another: what holds floats is wider now, the others are the same
    const size_t vertFloats = 3 * n(h.vertCount), detailFloats = 3 * n(h.detailVertCount);
    const size_t same[] = {sizeof(dtPoly) * n(h.polyCount), sizeof(dtLink) * n(h.maxLinkCount), sizeof(dtPolyDetail) * n(h.detailMeshCount)};
    const size_t triangles = 4 * n(h.detailTriCount), volumes = sizeof(dtBVNode) * n(h.bvNodeCount), links = n(h.offMeshConCount);
    size_t expected = align4(sizeof(h)) + align4(4 * vertFloats) + align4(4 * detailFloats) + align4(triangles) + align4(volumes) + align4(sizeof(OldOffMeshConnection) * links);
    for (const size_t size : same) expected += align4(size);
    if (data.size() < expected) return false;

    const auto align = [](size_t size) { return static_cast<size_t>(dtAlign4(static_cast<int>(size))); };
    size_t total = align(sizeof(dtMeshHeader)) + align(8 * vertFloats) + align(8 * detailFloats) + align(triangles) + align(volumes) + align(sizeof(dtOffMeshConnection) * links);
    for (const size_t size : same) total += align(size);
    std::vector<uint8_t> out(total, 0);
    const uint8_t* from = data.data() + align4(sizeof(h));
    uint8_t* to = out.data() + align(sizeof(dtMeshHeader));
    const auto copy = [&](size_t size) {
        if (size) std::memcpy(to, from, size);
        from += align4(size);
        to += align(size);
    };
    const auto copyWider = [&](size_t count) {
        std::vector<float> floats(count);
        if (count) std::memcpy(floats.data(), from, 4 * count);
        std::vector<double> doubles(count);
        widen(floats.data(), doubles.data(), count);
        if (count) std::memcpy(to, doubles.data(), 8 * count);
        from += align4(4 * count);
        to += align(8 * count);
    };

    dtMeshHeader now{};
    now.magic = DT_NAVMESH_MAGIC;
    now.version = DT_NAVMESH_VERSION;
    now.x = h.x;
    now.y = h.y;
    now.layer = h.layer;
    now.userId = h.userId;
    now.polyCount = h.polyCount;
    now.vertCount = h.vertCount;
    now.maxLinkCount = h.maxLinkCount;
    now.detailMeshCount = h.detailMeshCount;
    now.detailVertCount = h.detailVertCount;
    now.detailTriCount = h.detailTriCount;
    now.bvNodeCount = h.bvNodeCount;
    now.offMeshConCount = h.offMeshConCount;
    now.offMeshBase = h.offMeshBase;
    now.walkableHeight = h.walkableHeight;
    now.walkableRadius = h.walkableRadius;
    now.walkableClimb = h.walkableClimb;
    widen(h.bmin, now.bmin, 3);
    widen(h.bmax, now.bmax, 3);
    now.bvQuantFactor = h.bvQuantFactor;
    std::memcpy(out.data(), &now, sizeof(now));

    copyWider(vertFloats);
    for (const size_t size : same) copy(size);
    copyWider(detailFloats);
    copy(triangles);
    copy(volumes);
    for (size_t i = 0; i < links; ++i) {
        OldOffMeshConnection o;
        std::memcpy(&o, from + i * sizeof(o), sizeof(o));
        dtOffMeshConnection c{};
        widen(o.pos, c.pos, 6);
        c.rad = o.rad;
        c.poly = o.poly;
        c.flags = o.flags;
        c.side = o.side;
        c.userId = o.userId;
        std::memcpy(to + i * sizeof(c), &c, sizeof(c));
    }
    data = std::move(out);
    return true;
}

bool layerFromFloats(std::vector<uint8_t>& data) {
    OldLayerHeader h;
    if (data.size() < sizeof(h)) return false;
    std::memcpy(&h, data.data(), sizeof(h));
    if (h.magic != DT_TILECACHE_MAGIC || h.version != kOldLayerVersion) return false;
    dtTileCacheLayerHeader now{};
    now.magic = DT_TILECACHE_MAGIC;
    now.version = DT_TILECACHE_VERSION;
    now.tx = h.tx;
    now.ty = h.ty;
    now.tlayer = h.tlayer;
    widen(h.bmin, now.bmin, 3);
    widen(h.bmax, now.bmax, 3);
    now.hmin = h.hmin;
    now.hmax = h.hmax;
    now.width = h.width;
    now.height = h.height;
    now.minx = h.minx;
    now.maxx = h.maxx;
    now.miny = h.miny;
    now.maxy = h.maxy;
    const auto header = static_cast<size_t>(dtAlign4(sizeof(dtTileCacheLayerHeader)));
    std::vector<uint8_t> out(header + data.size() - sizeof(h), 0);
    std::memcpy(out.data(), &now, sizeof(now));
    std::memcpy(out.data() + header, data.data() + sizeof(h), data.size() - sizeof(h));
    data = std::move(out);
    return true;
}

}  // namespace me::nav
