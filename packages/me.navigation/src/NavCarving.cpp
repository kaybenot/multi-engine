#include "NavCarving.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <DetourAlloc.h>
#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>

#include "NavDetour.h"
#include "me/navigation/NavMeshBuild.h"
#include "me/navigation/NavigationComponents.h"

namespace me::nav {

dtStatus CopyCompressor::compress(const unsigned char* buffer, const int bufferSize, unsigned char* compressed, const int maxCompressedSize,
                                  int* compressedSize) {
    if (bufferSize > maxCompressedSize) return DT_FAILURE | DT_BUFFER_TOO_SMALL;
    std::memcpy(compressed, buffer, static_cast<size_t>(bufferSize));
    *compressedSize = bufferSize;
    return DT_SUCCESS;
}

dtStatus CopyCompressor::decompress(const unsigned char* compressed, const int compressedSize, unsigned char* buffer, const int maxBufferSize, int* bufferSize) {
    if (compressedSize > maxBufferSize) return DT_FAILURE | DT_BUFFER_TOO_SMALL;
    std::memcpy(buffer, compressed, static_cast<size_t>(compressedSize));
    *bufferSize = compressedSize;
    return DT_SUCCESS;
}

// What a rebuilt tile gets besides its polygons: the walk flag, and the NavLinks the baked tile had.
class CarvedMesh::Process final : public dtTileCacheMeshProcess {
public:
    struct Links {
        std::vector<double> verts, radii;
        std::vector<unsigned short> flags;
        std::vector<unsigned char> areas, dirs;
        std::vector<unsigned int> ids;
    };
    std::unordered_map<uint64_t, Links> byTile;

    void process(dtNavMeshCreateParams* params, unsigned char* /*polyAreas*/, unsigned short* polyFlags) override {
        for (int i = 0; i < params->polyCount; ++i) polyFlags[i] = kPolyFlagWalk;
        auto it = byTile.find(tileKey(params->tileX, params->tileY));
        if (it == byTile.end() || params->tileLayer != 0) return;
        const Links& l = it->second;
        params->offMeshConVerts = l.verts.data();
        params->offMeshConRad = l.radii.data();
        params->offMeshConFlags = l.flags.data();
        params->offMeshConAreas = l.areas.data();
        params->offMeshConDir = l.dirs.data();
        params->offMeshConUserID = l.ids.data();
        params->offMeshConCount = static_cast<int>(l.radii.size());
    }
};

CarvedMesh::CarvedMesh() : process_(std::make_unique<Process>()) {}
CarvedMesh::~CarvedMesh() {
    if (cache_) dtFreeTileCache(cache_);
}

bool CarvedMesh::init(const NavMeshSet& set, const LoadedAgentMesh& shared, std::shared_ptr<const std::vector<TileData>> layers, const NavAgentType& type,
                      uint32_t maxObstacles, std::string* error, uint32_t spareTiles) {
    if (!layers || (layers->empty() && !spareTiles)) {
        if (error) *error = "the map's navigation mesh has no tile cache layers (bake it again)";
        return false;
    }
    shared_ = shared.mesh.get();
    layers_ = std::move(layers);
    tileSize_ = set.tileSize;
    // the private mesh: room for every layer of every tile as its own tile (rebuilt tiles are per layer)
    size_t layerCount = spareTiles;
    for (const TileData& t : *layers_) layerCount += t.layers.size();
    // every tile where the shared mesh has it (the same tile indices and salts: polygon references stay valid)
    mesh_ = copyNavMesh(*shared_, static_cast<int>(static_cast<size_t>(shared_->getMaxTiles()) + layerCount));
    if (!mesh_) {
        if (error) *error = "cannot make the instance's copy of the navigation mesh";
        return false;
    }
    const dtNavMeshParams& params = *mesh_->getParams();
    // the links of every tile, for when it is rebuilt from layers
    for (int i = 0; i < shared_->getMaxTiles(); ++i) {
        const dtMeshTile* tile = shared_->getTile(i);
        if (tile && tile->header) readLinks(*tile);
    }
    dtTileCacheParams tcp{};
    tcp.orig[0] = params.orig[0];
    tcp.orig[1] = params.orig[1];
    tcp.orig[2] = params.orig[2];
    tcp.ch = set.cellHeight;
    const long cells = std::max(1l, std::lround(set.tileSize / set.cellSize));
    tcp.cs = static_cast<double>(set.tileSize) / static_cast<double>(cells);  // (exactly the mesh's grid of tiles, also far out)
    tcp.width = tcp.height = static_cast<int>(cells);
    tcp.walkableHeight = type.height;
    tcp.walkableRadius = type.radius;
    tcp.walkableClimb = type.maxClimb;
    tcp.maxSimplificationError = 1.3f;
    tcp.maxTiles = static_cast<int>(std::max<size_t>(layerCount, 1));
    tcp.maxObstacles = static_cast<int>(std::max<uint32_t>(maxObstacles, 1));
    cache_ = dtAllocTileCache();
    if (!cache_ || dtStatusFailed(cache_->init(&tcp, &alloc_, &compressor_, process_.get()))) {
        if (error) *error = "cannot make the instance's tile cache";
        return false;
    }
    // the layers are read where they are (shared, never changed: the tile cache does not free them)
    for (const TileData& t : *layers_)
        for (const auto& layer : t.layers)
            cache_->addTile(const_cast<unsigned char*>(layer.data()), static_cast<int>(layer.size()), 0, nullptr);
    return true;
}

void CarvedMesh::readLinks(const dtMeshTile& tile) {
    const dtMeshHeader& h = *tile.header;
    if (h.offMeshConCount == 0) return;
    Process::Links& l = process_->byTile[tileKey(h.x, h.y)];
    for (int c = 0; c < h.offMeshConCount; ++c) {
        const dtOffMeshConnection& con = tile.offMeshCons[c];
        l.verts.insert(l.verts.end(), con.pos, con.pos + 6);
        l.radii.push_back(con.rad);
        l.flags.push_back(kPolyFlagWalk);
        l.areas.push_back(tile.polys[con.poly].getArea());
        l.dirs.push_back((con.flags & DT_OFFMESH_CON_BIDIR) ? DT_OFFMESH_CON_BIDIR : 0);
        l.ids.push_back(con.userId);
    }
}

bool CarvedMesh::replace(int32_t x, int32_t z, std::shared_ptr<const TileData> tile) {
    const uint64_t key = tileKey(x, z);
    // what is there now, rebuilt around obstacles or not
    dtMeshTile const* old[32];
    const int count = static_cast<const dtNavMesh&>(*mesh_).getTilesAt(x, z, old, 32);
    for (int i = 0; i < count; ++i) mesh_->removeTile(mesh_->getTileRef(old[i]), nullptr, nullptr);
    dtCompressedTileRef layers[32];
    const int layerCount = cache_->getTilesAt(x, z, layers, 32);
    for (int i = 0; i < layerCount; ++i) cache_->removeTile(layers[i], nullptr, nullptr);
    process_->byTile.erase(key);
    replaced_[key] = tile;
    if (tile)
        for (const auto& layer : tile->layers)
            if (dtStatusFailed(cache_->addTile(const_cast<unsigned char*>(layer.data()), static_cast<int>(layer.size()), 0, nullptr))) return false;
    if (const dtMeshTile* now = shared_->getTileAt(x, z, 0); now && now->header) {
        auto* data = static_cast<unsigned char*>(dtAlloc(now->dataSize, DT_ALLOC_PERM));
        if (!data) return false;
        std::memcpy(data, now->data, static_cast<size_t>(now->dataSize));
        if (dtStatusFailed(mesh_->addTile(data, now->dataSize, DT_TILE_FREE_DATA, 0, nullptr))) {
            dtFree(data);
            return false;
        }
        readLinks(*now);
    }
    // obstacles know the layers they cut by reference: those here are placed again (the next sync() adds them)
    std::vector<EntityId> here;
    for (const auto& [e, p] : placed_) {
        std::set<uint64_t> tiles;
        tilesOf(p, tiles);
        if (tiles.count(key)) here.push_back(e);
    }
    std::sort(here.begin(), here.end());
    for (const EntityId e : here) {
        placed_[e].stale = true;  // (when there is no room for the request this tick)
        remove(e);
    }
    if (here.empty()) touched_.erase(key);
    return true;
}

void CarvedMesh::tilesOf(const Placed& p, std::set<uint64_t>& out) const {
    const auto x0 = static_cast<int32_t>(std::floor(p.minX / tileSize_)), x1 = static_cast<int32_t>(std::floor(p.maxX / tileSize_));
    const auto z0 = static_cast<int32_t>(std::floor(p.minZ / tileSize_)), z1 = static_cast<int32_t>(std::floor(p.maxZ / tileSize_));
    for (int32_t z = z0; z <= z1; ++z)
        for (int32_t x = x0; x <= x1; ++x) out.insert(tileKey(x, z));
}

bool CarvedMesh::add(EntityId e, const CarveObstacle& o) {
    Placed p;
    p.shape = o;
    float r = 0.0f;
    dtStatus status;
    if (o.shape == static_cast<uint32_t>(NavShape::Cylinder)) {
        const DtPos base(o.position - Vec3{0.0f, o.halfSize.y, 0.0f});
        status = cache_->addObstacle(base, o.halfSize.x, 2.0f * o.halfSize.y, &p.ref);
        r = o.halfSize.x;
    } else {
        const DtPos center(o.position);
        const double half[3] = {o.halfSize.x, o.halfSize.y, o.halfSize.z};
        status = cache_->addBoxObstacle(center, half, o.yaw, &p.ref);
        r = std::sqrt(o.halfSize.x * o.halfSize.x + o.halfSize.z * o.halfSize.z);
    }
    if (dtStatusFailed(status)) return false;  // no room for requests this tick: tried again
    // a margin of the agent's erosion: the tile cache touches the tiles around the obstacle's bounds
    r += 1.0f;
    p.minX = o.position.exactX() - r;
    p.maxX = o.position.exactX() + r;
    p.minZ = o.position.exactZ() - r;
    p.maxZ = o.position.exactZ() + r;
    tilesOf(p, touched_);
    placed_[e] = p;
    upToDate_ = false;
    return true;
}

void CarvedMesh::remove(EntityId e) {
    auto it = placed_.find(e);
    if (it == placed_.end()) return;
    if (dtStatusFailed(cache_->removeObstacle(it->second.ref))) return;  // tried again next tick
    placed_.erase(it);
    upToDate_ = false;
}

void CarvedMesh::sync(const std::unordered_map<EntityId, CarveObstacle>& obstacles, const std::unordered_map<EntityId, float>& thresholds) {
    // removed (or no longer carving)
    std::vector<EntityId> gone;
    for (const auto& [e, p] : placed_)
        if (!obstacles.count(e)) gone.push_back(e);
    std::sort(gone.begin(), gone.end());
    for (EntityId e : gone) remove(e);
    // new and moved, in entity order
    std::vector<EntityId> ids;
    for (const auto& [e, o] : obstacles) ids.push_back(e);
    std::sort(ids.begin(), ids.end());
    for (EntityId e : ids) {
        const CarveObstacle& o = obstacles.at(e);
        auto it = placed_.find(e);
        if (it != placed_.end()) {
            const Vec3 d = it->second.shape.position - o.position;
            auto th = thresholds.find(e);
            const float threshold = th == thresholds.end() ? 0.5f : std::max(th->second, 0.01f);
            const bool moved = it->second.stale || it->second.shape.shape != o.shape || d.x * d.x + d.y * d.y + d.z * d.z > threshold * threshold || std::abs(it->second.shape.yaw - o.yaw) > 0.05f ||
                               std::abs(it->second.shape.halfSize.x - o.halfSize.x) > 0.01f || std::abs(it->second.shape.halfSize.y - o.halfSize.y) > 0.01f ||
                               std::abs(it->second.shape.halfSize.z - o.halfSize.z) > 0.01f;
            if (!moved) continue;
            remove(e);
            if (placed_.count(e)) continue;  // could not remove yet
        }
        add(e, o);
    }
}

int CarvedMesh::update(int budget, std::vector<uint64_t>& changed) {
    int rebuilt = 0;
    for (int i = 0; i < budget && !upToDate_; ++i) {
        bool done = false;
        cache_->update(0.0f, mesh_.get(), &done);
        ++rebuilt;
        upToDate_ = done;
    }
    if (rebuilt) changed.insert(changed.end(), touched_.begin(), touched_.end());  // (a superset: tiles of this tick's work)
    if (!upToDate_) return rebuilt;
    // tiles no obstacle touches any more: the baked tile again (with its detail mesh), not the rebuilt layers
    std::set<uint64_t> stillTouched;
    for (const auto& [e, p] : placed_) tilesOf(p, stillTouched);
    for (auto it = touched_.begin(); it != touched_.end();) {
        if (stillTouched.count(*it)) {
            ++it;
            continue;
        }
        const auto tx = static_cast<int32_t>(static_cast<uint32_t>(*it >> 32)), tz = static_cast<int32_t>(static_cast<uint32_t>(*it & 0xffffffffu));
        dtMeshTile const* tiles[32];
        const int n = mesh_->getTilesAt(tx, tz, tiles, 32);
        for (int k = 0; k < n; ++k) mesh_->removeTile(mesh_->getTileRef(tiles[k]), nullptr, nullptr);
        if (const dtMeshTile* baked = shared_->getTileAt(tx, tz, 0); baked && baked->header) {
            auto* data = static_cast<unsigned char*>(dtAlloc(baked->dataSize, DT_ALLOC_PERM));
            std::memcpy(data, baked->data, static_cast<size_t>(baked->dataSize));
            if (dtStatusFailed(mesh_->addTile(data, baked->dataSize, DT_TILE_FREE_DATA, 0, nullptr))) dtFree(data);
        }
        changed.push_back(*it);
        it = touched_.erase(it);
    }
    return rebuilt;
}

size_t CarvedMesh::bytes() const {
    size_t total = 0;
    for (int i = 0; mesh_ && i < mesh_->getMaxTiles(); ++i)
        if (const dtMeshTile* t = static_cast<const dtNavMesh&>(*mesh_).getTile(i); t && t->header) total += static_cast<size_t>(t->dataSize);
    return total;
}

}  // namespace me::nav
