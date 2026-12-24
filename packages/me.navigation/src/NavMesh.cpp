// Loaded navigation meshes: dtNavMesh from baked tiles, and the process's library of them.
#include "me/navigation/NavMesh.h"

#include <algorithm>
#include <cstring>

#include <DetourAlloc.h>
#include <DetourNavMesh.h>

#include "NavLive.h"
#include "me/assets/AssetManager.h"
#include "me/core/Log.h"
#include "me/navigation/NavMeshFiles.h"
#include "me/core/VirtualFiles.h"

namespace me::nav {

void DtNavMeshDeleter::operator()(dtNavMesh* mesh) const { dtFreeNavMesh(mesh); }

const LoadedAgentMesh* NavMeshSet::find(const std::string& agentName) const {
    for (const LoadedAgentMesh& a : agents)
        if (a.type.name == agentName) return &a;
    return nullptr;
}

uint64_t NavMeshSet::bytes() const {
    uint64_t total = 0;
    for (const LoadedAgentMesh& a : agents) total += a.bytes;
    return total;
}

NavMeshPtr createNavMesh(const AgentMesh& agent, float tileSize, uint32_t maxTiles, uint32_t* polygons, uint64_t* bytes, uint32_t* maxPolys,
                         std::string* error) {
    uint32_t count = 0, most = 1;
    for (const TileData& t : agent.tiles) {
        if (t.mesh.empty()) continue;
        ++count;
        const auto* header = reinterpret_cast<const dtMeshHeader*>(t.mesh.data());
        most = std::max<uint32_t>(most, static_cast<uint32_t>(header->polyCount));
    }
    NavMeshPtr mesh(dtAllocNavMesh());
    if (!mesh) {
        if (error) *error = "out of memory";
        return nullptr;
    }
    dtNavMeshParams params{};
    params.orig[0] = params.orig[1] = params.orig[2] = 0.0f;
    params.tileWidth = tileSize;
    params.tileHeight = tileSize;
    params.maxTiles = static_cast<int>(std::max<uint32_t>({count, maxTiles, 1u}));
    params.maxPolys = static_cast<int>(std::max<uint32_t>(most, 256u));
    if (dtStatusFailed(mesh->init(&params))) {
        if (error) *error = "dtNavMesh::init failed";
        return nullptr;
    }
    uint32_t polys = 0;
    uint64_t size = 0;
    for (const TileData& t : agent.tiles) {
        if (t.mesh.empty()) continue;
        auto* data = static_cast<unsigned char*>(dtAlloc(static_cast<int>(t.mesh.size()), DT_ALLOC_PERM));
        std::memcpy(data, t.mesh.data(), t.mesh.size());
        if (dtStatusFailed(mesh->addTile(data, static_cast<int>(t.mesh.size()), DT_TILE_FREE_DATA, 0, nullptr))) {
            dtFree(data);
            logWarn("navigation: tile {},{} of {} could not be added", t.x, t.z, agent.type.name);
            continue;
        }
        polys += t.polygons;
        size += t.mesh.size();
    }
    if (polygons) *polygons = polys;
    if (bytes) *bytes = size;
    if (maxPolys) *maxPolys = most;
    return mesh;
}

NavMeshPtr copyNavMesh(const dtNavMesh& from, int maxTiles) {
    dtNavMeshParams params = *from.getParams();
    params.maxTiles = std::max(maxTiles, from.getMaxTiles());
    NavMeshPtr mesh(dtAllocNavMesh());
    if (!mesh || dtStatusFailed(mesh->init(&params))) return nullptr;
    for (int i = 0; i < from.getMaxTiles(); ++i) {
        const dtMeshTile* tile = from.getTile(i);
        if (!tile || !tile->header) continue;
        auto* data = static_cast<unsigned char*>(dtAlloc(tile->dataSize, DT_ALLOC_PERM));
        if (!data) return nullptr;
        std::memcpy(data, tile->data, static_cast<size_t>(tile->dataSize));
        if (dtStatusFailed(mesh->addTile(data, tile->dataSize, DT_TILE_FREE_DATA, from.getTileRef(tile), nullptr))) {
            dtFree(data);
            return nullptr;
        }
    }
    return mesh;
}

std::shared_ptr<NavMeshSet> createNavMeshSet(const NavMeshBake& bake, std::string* error) {
    auto set = std::make_shared<NavMeshSet>();
    set->tileSize = bake.tileSize;
    set->cellSize = bake.cellSize;
    set->cellHeight = bake.cellHeight;
    set->mapCellSize = bake.mapCellSize;
    for (const AgentMesh& a : bake.agents) {
        LoadedAgentMesh loaded;
        loaded.type = a.type;
        loaded.settingsHash = a.settingsHash;
        uint32_t polygons = 0;
        loaded.mesh = createNavMesh(a, bake.tileSize, 0, &polygons, &loaded.bytes, &loaded.maxPolys, error);
        if (!loaded.mesh) return nullptr;
        loaded.polygons = polygons;
        for (const TileData& t : a.tiles) loaded.tiles += t.mesh.empty() ? 0 : 1;
        // a bake in memory with its layers: they are here already (a set read without them reads them from its
        // folder when an instance needs them: NavMeshSet::layersOf)
        size_t layerCount = 0;
        for (const TileData& t : a.tiles) layerCount += t.layers.size();
        if (layerCount) {
            auto layers = std::make_shared<std::vector<TileData>>();
            for (const TileData& t : a.tiles) {
                TileData copy;
                copy.x = t.x;
                copy.z = t.z;
                copy.layers = t.layers;
                layers->push_back(std::move(copy));
            }
            set->setLayers(a.type.name, std::move(layers));
        }
        if (a.graph) set->setHierarchy(a.type.name, a.graph);
        set->agents.push_back(std::move(loaded));
    }
    return set;
}

NavMeshLibrary& NavMeshLibrary::instance() {
    static NavMeshLibrary* library = new NavMeshLibrary();  // lives until exit (instances may outlive statics)
    return *library;
}

namespace {

size_t setBytes(const NavMeshSet& set) {
    return sizeof(NavMeshSet) + static_cast<size_t>(set.bytes());
}

AssetLoaderSet& navMeshLoaders() {
    static AssetLoaderSet set(
        [](AssetManager& manager) {
            AssetLoaderOptions options;
            options.label = "navigation";
            options.budget = 1;  // only what is in use stays: a server that ran a map once does not keep its meshes
            manager.registerLoader<NavMeshSet>(
                [](const std::filesystem::path& index, std::string* error) -> std::shared_ptr<NavMeshSet> {
                    const std::filesystem::path folder = index.parent_path();
                    NavMeshBake bake;
                    if (!readNavMeshFolder(folder, bake, false, error)) return nullptr;
                    std::shared_ptr<NavMeshSet> loaded = createNavMeshSet(bake, error);
                    if (!loaded) return nullptr;
                    loaded->folder = folder;
                    loaded->stamp = navMeshStamp(folder);
                    return loaded;
                },
                setBytes, options);
            registerGroundLoaders(manager);
        },
        [](AssetManager& manager) {
            manager.unregisterLoader<NavMeshSet>();
            unregisterGroundLoaders(manager);
        });
    return set;
}

}  // namespace

void NavMeshLibrary::registerLoaders() { navMeshLoaders().ensure(); }
void NavMeshLibrary::unregisterLoaders() { navMeshLoaders().remove(); }

std::shared_ptr<const NavMeshSet> NavMeshLibrary::acquire(const std::filesystem::path& folder, std::string* error) {
    if (navMeshStamp(folder) == 0) {
        if (error) *error = "no navigation mesh in " + folder.string() + " (bake it: Window > Navigation)";
        return nullptr;
    }
    navMeshLoaders().ensure();
    // (a map instance that starts: the folder is looked at now, a new bake is what it gets)
    const AssetRef<NavMeshSet> ref = AssetManager::instance().loadFileFresh<NavMeshSet>(folder / kNavMeshIndexFile);
    std::shared_ptr<const NavMeshSet> set = ref.get();
    if (!set && error) *error = ref.error();
    return set;
}

size_t NavMeshLibrary::loadedCount() { return AssetManager::instance().typeStats<NavMeshSet>().assets; }

}  // namespace me::nav

namespace me::nav {

DebugMesh debugMesh(const dtNavMesh& mesh) {
    DebugMesh out;
    for (int i = 0; i < mesh.getMaxTiles(); ++i) {
        const dtMeshTile* tile = mesh.getTile(i);
        if (!tile || !tile->header) continue;
        const dtMeshHeader& h = *tile->header;
        DebugTile dt;
        dt.x = h.x;
        dt.z = h.y;
        std::memcpy(dt.bmin, h.bmin, sizeof(dt.bmin));
        std::memcpy(dt.bmax, h.bmax, sizeof(dt.bmax));
        dt.polygons = static_cast<uint32_t>(h.polyCount);
        out.tiles.push_back(dt);
        for (int p = 0; p < h.polyCount; ++p) {
            const dtPoly& poly = tile->polys[p];
            if (poly.getType() == DT_POLYTYPE_OFFMESH_CONNECTION) {
                const dtOffMeshConnection* con = nullptr;
                for (int c = 0; c < h.offMeshConCount; ++c)
                    if (tile->offMeshCons[c].poly == p) con = &tile->offMeshCons[c];
                if (!con) continue;
                DebugLink l;
                l.start = {con->pos[0], con->pos[1], con->pos[2]};
                l.end = {con->pos[3], con->pos[4], con->pos[5]};
                l.radius = con->rad;
                l.bidirectional = (con->flags & DT_OFFMESH_CON_BIDIR) != 0;
                l.area = areaOfDetour(poly.getArea());
                l.entity = con->userId;
                out.links.push_back(l);
                continue;
            }
            DebugPolygon dp;
            dp.area = areaOfDetour(poly.getArea());
            dp.count = std::min<uint32_t>(poly.vertCount, 6);
            for (uint32_t v = 0; v < dp.count; ++v) {
                const float* f = &tile->verts[poly.verts[v] * 3];
                dp.verts[v] = {f[0], f[1], f[2]};
            }
            uint8_t linked = 0;
            for (unsigned int k = poly.firstLink; k != DT_NULL_LINK; k = tile->links[k].next)
                if (tile->links[k].edge < 8) linked |= static_cast<uint8_t>(1u << tile->links[k].edge);
            for (uint32_t j = 0; j < dp.count; ++j)
                if (!(linked >> j & 1u)) dp.boundary |= static_cast<uint8_t>(1u << j);
            out.polygons.push_back(dp);
        }
    }
    return out;
}

}  // namespace me::nav

namespace me::nav {

std::shared_ptr<const std::vector<TileData>> NavMeshSet::layersOf(const std::string& agentName) const {
    std::lock_guard lock(layersMutex_);
    if (auto it = layers_.find(agentName); it != layers_.end()) return it->second;
    std::shared_ptr<const std::vector<TileData>> result;
    if (!folder.empty()) {
        // the agent type's tiles with their layers (only the layers are kept)
        NavMeshBake bake;
        std::string error;
        if (readNavMeshFolder(folder, bake, true, &error))
            if (const AgentMesh* a = bake.find(agentName)) {
                auto tiles = std::make_shared<std::vector<TileData>>();
                for (const TileData& t : a->tiles) {
                    TileData copy;
                    copy.x = t.x;
                    copy.z = t.z;
                    copy.hash = t.hash;
                    copy.layers = t.layers;
                    tiles->push_back(std::move(copy));
                }
                result = std::move(tiles);
            }
        if (!error.empty()) logWarn("navigation: {}", error);
    }
    layers_[agentName] = result;
    return result;
}

void NavMeshSet::setLayers(const std::string& agentName, std::shared_ptr<const std::vector<TileData>> layers) const {
    std::lock_guard lock(layersMutex_);
    layers_[agentName] = std::move(layers);
}

}  // namespace me::nav

namespace me::nav {

std::shared_ptr<const NavHierarchy> NavMeshSet::hierarchyOf(const std::string& agentName) const {
    std::lock_guard lock(layersMutex_);
    if (auto it = graphs_.find(agentName); it != graphs_.end()) return it->second;
    std::shared_ptr<const NavHierarchy> result;
    if (!folder.empty()) {
        auto graph = std::make_shared<NavHierarchy>();
        std::string error;
        const std::filesystem::path file = folder / (agentFileName(agentName) + ".navgraph");
        if (vfs::isFile(file)) {  // loose, or in a game build's content package
            if (graph->read(file, &error)) result = std::move(graph);
            else logWarn("navigation: {}", error);
        }
    }
    graphs_[agentName] = result;
    return result;
}

void NavMeshSet::setHierarchy(const std::string& agentName, std::shared_ptr<const NavHierarchy> graph) const {
    std::lock_guard lock(layersMutex_);
    graphs_[agentName] = std::move(graph);
}

}  // namespace me::nav
