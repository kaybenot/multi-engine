#include "me/terrain/TerrainStore.h"
#include "me/terrain/GeneratedTerrain.h"
#include "me/terrain/LiveTerrains.h"
#include "me/terrain/TerrainTiles.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/assets/GeneratedAssets.h"
#include "me/core/Json.h"
#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"
#include "me/physics/HeightFieldCollision.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me {

TerrainStore& TerrainStore::instance() {
    static TerrainStore* store = new TerrainStore();  // lives until exit (renderers may outlive statics)
    return *store;
}

namespace {

size_t terrainBytes(const TerrainData& d) {
    // heights (generated, base, final), holes, the paint planes and what is derived from them: an estimate
    const size_t samples = static_cast<size_t>(d.resolution()) * d.resolution();
    const size_t paint = static_cast<size_t>(d.paintResolution()) * d.paintResolution() * 4 * d.paintPlanes();
    const size_t heights = d.runtimeOnly() ? 1 : 3;
    return sizeof(TerrainData) + samples * (heights * sizeof(float) + 1) + paint * (d.runtimeOnly() ? 1 : 2) + d.derived().size();
}

// A coarser copy: a type of its own, so that it is looked at again when its file changes (terrains are not).
struct TerrainLod {
    TerrainData data;
};

AssetLoaderSet& terrainLoaders() {
    static AssetLoaderSet set(
        [](AssetManager& manager) {
            AssetLoaderOptions data;
            data.kind = AssetType::Terrain;
            data.checkKind = false;  // whatever file a Terrain names is read as one
            data.watch = false;      // edited in memory: the store says when a file is read again
            data.label = "terrain";
            manager.registerLoader<TerrainData>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<TerrainData> {
                    auto d = std::make_shared<TerrainData>();
                    // game processes: the final data only; the editor: the base data too
                    return d->load(file, error, !TerrainStore::instance().editing()) ? d : nullptr;
                },
                terrainBytes, data);
            AssetLoaderOptions lod;
            lod.label = "terrain";
            manager.registerLoader<TerrainLod>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<TerrainLod> {
                    auto l = std::make_shared<TerrainLod>();
                    return l->data.load(file, error, true) ? l : nullptr;
                },
                [](const TerrainLod& l) { return terrainBytes(l.data); }, lod);
            const TerrainSettings settings = TerrainStore::instance().settings();
            manager.setBudget<TerrainData>(size_t{settings.memoryMegabytes} << 20);
            manager.setBudget<TerrainLod>(size_t{settings.memoryMegabytes} << 19);
            AssetLoaderOptions material = data;
            material.kind = AssetType::TerrainMaterial;
            material.label = "terrain material";
            manager.registerLoader<TerrainMaterial>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<TerrainMaterial> {
                    auto m = std::make_shared<TerrainMaterial>();
                    if (!m->load(file, error)) return nullptr;
                    // versions must not repeat across reloads (renderers compare them)
                    m->version = TerrainStore::instance().materialVersionBase() + m->version;
                    return m;
                },
                nullptr, material);
        },
        [](AssetManager& manager) {
            manager.unregisterLoader<TerrainData>();
            manager.unregisterLoader<TerrainLod>();
            manager.unregisterLoader<TerrainMaterial>();
        });
    return set;
}

}  // namespace

void TerrainStore::registerLoaders() { terrainLoaders().ensure(); }
void TerrainStore::unregisterLoaders() { terrainLoaders().remove(); }

void TerrainStore::setEditing(bool editing) {
    std::lock_guard lock(mutex_);
    if (editing_ == editing) return;
    editing_ = editing;
    // what was loaded read only has no base data: load again
    data_.clear();
    used_.clear();
    AssetManager::instance().invalidateAll<TerrainData>(true);
    ++generation_;
}

void TerrainSettings::read(const nlohmann::json& j) {
    jsonRead(j, "fullDetailDistance", fullDetailDistance);
    jsonRead(j, "memoryMegabytes", memoryMegabytes);
    jsonRead(j, "uploadMegabytes", uploadMegabytes);
    jsonRead(j, "cacheMegabytes", cacheMegabytes);
    jsonRead(j, "changesDistance", changesDistance);
    changesDistance = std::max(0.0f, changesDistance);
    fullDetailDistance = std::max(0.0f, fullDetailDistance);
    uploadMegabytes = std::max(1u, uploadMegabytes);
}

nlohmann::json TerrainSettings::write() const {
    return {{"fullDetailDistance", fullDetailDistance}, {"memoryMegabytes", memoryMegabytes}, {"uploadMegabytes", uploadMegabytes}, {"cacheMegabytes", cacheMegabytes},
            {"changesDistance", changesDistance}};
}

void TerrainStore::configure(const TerrainSettings& settings) {
    {
        std::lock_guard lock(mutex_);
        settings_ = settings;
    }
    terrainLoaders().ensure();
    AssetManager::instance().setBudget<TerrainData>(size_t{settings.memoryMegabytes} << 20);
    AssetManager::instance().setBudget<TerrainLod>(size_t{settings.memoryMegabytes} << 19);
    GeneratedAssets::instance().setLimit(uint64_t{settings.cacheMegabytes} << 20);
}

TerrainSettings TerrainStore::settings() const {
    std::lock_guard lock(mutex_);
    return settings_;
}

// The objects are created by the store's own loaders and handed out for editing in place: the manager keeps
// them as const like every asset, the store is where they are changed.
std::shared_ptr<TerrainData> TerrainStore::data(uint64_t asset) {
    if (!asset) return nullptr;
    if (std::shared_ptr<TerrainData> live = LiveTerrains::instance().data(asset)) return live;
    terrainLoaders().ensure();
    const AssetRef<TerrainData> ref = AssetManager::instance().loadNow<TerrainData>(asset);
    std::shared_ptr<TerrainData> d = std::const_pointer_cast<TerrainData>(ref.get());
    if (d && editing_) {
        std::lock_guard lock(mutex_);
        data_[asset] = ref;
        used_[asset] = std::chrono::steady_clock::now();
    }
    return d;
}

std::shared_ptr<TerrainData> TerrainStore::request(uint64_t asset) {
    if (!asset) return nullptr;
    if (std::shared_ptr<TerrainData> live = LiveTerrains::instance().data(asset)) return live;
    terrainLoaders().ensure();
    const AssetRef<TerrainData> ref = AssetManager::instance().load<TerrainData>(asset);
    std::shared_ptr<TerrainData> d = std::const_pointer_cast<TerrainData>(ref.get());
    if (d && editing_) {
        std::lock_guard lock(mutex_);
        data_[asset] = ref;
        used_[asset] = std::chrono::steady_clock::now();
    }
    return d;
}

std::filesystem::path TerrainStore::lodFile(const AssetDatabase& assets, uint64_t asset, uint32_t level) {
    return assets.importedPath(asset, ("." + std::to_string(level) + ".tlod").c_str());
}

std::shared_ptr<const TerrainData> TerrainStore::lod(uint64_t asset, uint32_t level, bool wait) {
    if (LiveTerrains::instance().has(asset)) return LiveTerrains::instance().lod(asset, level);
    const AssetDatabase* assets = activeAssets();
    if (!asset || !assets || level == 0) return nullptr;
    terrainLoaders().ensure();
    const std::filesystem::path file = lodFile(*assets, asset, level);
    AssetManager& manager = AssetManager::instance();
    const std::shared_ptr<const TerrainLod> l = (wait ? manager.loadFileNow<TerrainLod>(file) : manager.loadFile<TerrainLod>(file)).get();
    return l ? std::shared_ptr<const TerrainData>(l, &l->data) : nullptr;
}

TerrainInfo TerrainStore::info(uint64_t asset) {
    if (!asset) return {};
    if (TerrainInfo live; LiveTerrains::instance().info(asset, live)) return live;
    if (TerrainInfo generated; generatedTerrainInfo(asset, generated)) return generated;
    AssetManager& manager = AssetManager::instance();
    const AssetDatabase* assets = activeAssets();
    const AssetInfo* known = assets ? assets->find(asset) : nullptr;
    if (editing_ || !known) {  // what is edited or was made in memory counts, not a file
        terrainLoaders().ensure();
        const std::shared_ptr<const TerrainData> d = manager.find<TerrainData>(asset).get();
        if (d && d->valid() && (!known || d->dirty())) return {d->resolution(), d->size(), d->minHeight(), d->maxHeight(), 1};
        if (!known) return {};
    }
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(mutex_);
    auto [it, added] = infos_.try_emplace(asset);
    KnownInfo& k = it->second;
    if (!added) {
        if (!manager.hotReload() || now - k.checked < std::chrono::seconds(1)) return k.info;
        k.checked = now;
        if (manager.fileStamp(known->path) == k.stamp && k.info.lods == TerrainData::lodCount(std::max(k.info.resolution, TerrainData::kMinResolution))) return k.info;
    }
    k = {};
    k.checked = now;
    if (manager.hotReload()) k.stamp = manager.fileStamp(known->path);
    TerrainData::FileInfo file;
    if (!TerrainData::readInfo(known->path, file)) return k.info;
    k.info = {file.resolution, file.size, file.minHeight, file.maxHeight, 1};
    const uint32_t count = TerrainData::lodCount(file.resolution);
    if (count > 1) {  // all of them or none: they are written together, the last level last
        const std::filesystem::path last = lodFile(*assets, asset, count - 1);
        if (vfs::isFile(last) && (!manager.hotReload() || manager.fileStamp(last) >= k.stamp)) k.info.lods = count;
    }
    return k.info;
}

std::shared_ptr<const TerrainData> TerrainStore::loaded(uint64_t asset) const {
    if (!asset) return nullptr;
    if (std::shared_ptr<const TerrainData> live = LiveTerrains::instance().data(asset)) return live;
    return AssetManager::instance().find<TerrainData>(asset).get();
}

void TerrainStore::releaseUnused(double seconds) {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(mutex_);
    const size_t limit = size_t{settings_.memoryMegabytes} << 20;
    size_t bytes = 0;
    std::vector<std::pair<double, uint64_t>> unneeded;  // seconds since it was asked for
    for (auto it = data_.begin(); it != data_.end();) {
        const auto d = it->second.get();
        const auto used = used_.find(it->first);
        const double age = used == used_.end() ? INFINITY : std::chrono::duration<double>(now - used->second).count();
        if (!(d && d->dirty()) && !AssetManager::instance().isPut<TerrainData>(it->first)) {
            if (age >= seconds) {
                if (used != used_.end()) used_.erase(used);
                it = data_.erase(it);
                continue;
            }
            if (age > 0.5) unneeded.emplace_back(age, it->first);  // (what is on screen is asked for every frame)
        }
        if (d) bytes += terrainBytes(*d);
        ++it;
    }
    // over the limit: a fast camera passes more terrains in that time than there is memory for
    if (limit > 0 && bytes > limit) {
        std::sort(unneeded.begin(), unneeded.end(), std::greater<>());
        for (const auto& [age, asset] : unneeded) {
            if (bytes <= limit) break;
            const auto it = data_.find(asset);
            if (const auto d = it->second.get()) bytes -= std::min(bytes, terrainBytes(*d));
            data_.erase(it);
            used_.erase(asset);
        }
    }
    // (setting the budget drops what is over it now, not when the next terrain is loaded; also what the renderer let go of)
    AssetManager::instance().setBudget<TerrainData>(limit);
}

std::shared_ptr<TerrainMaterial> TerrainStore::material(uint64_t asset) {
    if (asset) {
        terrainLoaders().ensure();
        const AssetRef<TerrainMaterial> ref = AssetManager::instance().loadNow<TerrainMaterial>(asset);
        if (std::shared_ptr<TerrainMaterial> m = std::const_pointer_cast<TerrainMaterial>(ref.get())) {
            if (editing_) {
                std::lock_guard lock(mutex_);
                materials_[asset] = ref;
            }
            return m;
        }
    }
    std::lock_guard lock(mutex_);
    if (!default_) default_ = std::make_shared<TerrainMaterial>(TerrainMaterial::defaultMaterial());
    return default_;
}

void TerrainStore::put(uint64_t asset, std::shared_ptr<TerrainData> data) {
    terrainLoaders().ensure();
    AssetManager::instance().put<TerrainData>(asset, std::move(data));
    std::lock_guard lock(mutex_);
    if (editing_) data_[asset] = AssetManager::instance().find<TerrainData>(asset);
    ++generation_;
}

void TerrainStore::putMaterial(uint64_t asset, std::shared_ptr<TerrainMaterial> material) {
    terrainLoaders().ensure();
    material->version = (++generation_ << 32) + 1;
    AssetManager::instance().put<TerrainMaterial>(asset, std::move(material));
    std::lock_guard lock(mutex_);
    if (editing_) materials_[asset] = AssetManager::instance().find<TerrainMaterial>(asset);
}

void TerrainStore::materialChanged(uint64_t asset) {
    if (std::shared_ptr<TerrainMaterial> m = std::const_pointer_cast<TerrainMaterial>(AssetManager::instance().find<TerrainMaterial>(asset).get())) {
        std::lock_guard lock(mutex_);
        ++m->version;
        unsavedMaterials_.insert(asset);
    }
}

bool TerrainStore::save(uint64_t asset, std::string* error) {
    const std::shared_ptr<const TerrainData> loaded = AssetManager::instance().find<TerrainData>(asset).get();
    if (!loaded) return true;  // never loaded: nothing to write
    const std::shared_ptr<TerrainData> d = std::const_pointer_cast<TerrainData>(loaded);
    AssetDatabase* assets = activeAssets();
    const AssetInfo* info = assets ? assets->find(asset) : nullptr;
    if (!info) {
        if (error) *error = "terrain asset not found";
        return false;
    }
    if (!d->save(info->path, error)) return false;
    if (!d->writeCollision(assets->importedPath(asset, ".hcol"), error) || !writeLods(*assets, asset, *d, error)) return false;
    // copies that are in memory: the new ones at once
    for (uint32_t level = 1; level < TerrainData::lodCount(d->resolution()); ++level)
        AssetManager::instance().loadFileFresh<TerrainLod>(lodFile(*assets, asset, level));
    std::lock_guard lock(mutex_);
    infos_.erase(asset);
    return true;
}

bool TerrainStore::writeLods(const AssetDatabase& assets, uint64_t asset, const TerrainData& data, std::string* error) {
    for (uint32_t level = 1; level < TerrainData::lodCount(data.resolution()); ++level)
        if (!data.lod(level).saveFinal(lodFile(assets, asset, level), data.fileMinHeight(), data.fileMaxHeight(), error)) return false;
    return true;
}

bool TerrainStore::derivedFiles(const AssetDatabase& assets, uint64_t asset, DerivedFiles& out) {
    const AssetInfo* info = assets.find(asset);
    TerrainData::FileInfo file;
    if (!info || !TerrainData::readInfo(info->path, file)) return false;
    out = {info->path, assets.importedPath(asset, ".hcol"), {}};
    for (uint32_t level = 1; level < TerrainData::lodCount(file.resolution); ++level) out.lods.push_back(lodFile(assets, asset, level));
    return true;
}

bool TerrainStore::updateDerivedFiles(const DerivedFiles& files, std::string* error) {
    const AssetManager& manager = AssetManager::instance();
    const FileStamp source = manager.fileStamp(files.terrain);
    // (a stamp is a point of the file clock, which may be negative; 0: no such file)
    const auto old = [&](const std::filesystem::path& file) {
        const FileStamp stamp = manager.fileStamp(file);
        return stamp == 0 || stamp < source;
    };
    const bool makeCollision = old(files.collision);
    const bool makeLods = !files.lods.empty() && old(files.lods.back());  // (written last)
    if (!makeCollision && !makeLods) return false;
    TerrainData data;
    if (!data.load(files.terrain, error, true)) return false;
    if (makeCollision && !data.writeCollision(files.collision, error)) return false;
    if (makeLods)
        for (size_t i = 0; i < files.lods.size(); ++i)
            if (!data.lod(static_cast<uint32_t>(i + 1)).saveFinal(files.lods[i], data.fileMinHeight(), data.fileMaxHeight(), error)) return false;
    return true;
}

bool TerrainStore::saveMaterial(uint64_t asset, std::string* error) {
    const std::shared_ptr<const TerrainMaterial> m = AssetManager::instance().find<TerrainMaterial>(asset).get();
    if (!m) return true;
    {
        std::lock_guard lock(mutex_);
        unsavedMaterials_.erase(asset);
    }
    AssetDatabase* assets = activeAssets();
    const AssetInfo* info = assets ? assets->find(asset) : nullptr;
    if (!info) {
        if (error) *error = "terrain material asset not found";
        return false;
    }
    return m->save(info->path, error);
}

std::vector<uint64_t> TerrainStore::unsavedData() {
    std::lock_guard lock(mutex_);
    std::vector<uint64_t> out;
    for (const auto& [id, ref] : data_)
        if (const auto d = ref.get(); d && d->dirty()) out.push_back(id);
    return out;
}

std::vector<uint64_t> TerrainStore::unsavedMaterials() {
    std::lock_guard lock(mutex_);
    return {unsavedMaterials_.begin(), unsavedMaterials_.end()};
}

void TerrainStore::fileChanged(uint64_t asset) {
    AssetManager& manager = AssetManager::instance();
    std::lock_guard lock(mutex_);
    const auto d = manager.find<TerrainData>(asset);
    if (d && !(d.get() && d.get()->dirty())) {  // (also one that could not be read: tried again)
        data_.erase(asset);
        infos_.erase(asset);
        manager.invalidate<TerrainData>(asset);
        ++generation_;
    }
    if (manager.find<TerrainMaterial>(asset) && !unsavedMaterials_.count(asset)) {
        materials_.erase(asset);
        manager.invalidate<TerrainMaterial>(asset);
        ++generation_;
    }
}

void TerrainStore::clear() {
    std::lock_guard lock(mutex_);
    data_.clear();
    used_.clear();
    infos_.clear();
    materials_.clear();
    unsavedMaterials_.clear();
    AssetManager::instance().invalidateAll<TerrainData>(true);
    AssetManager::instance().invalidateAll<TerrainLod>(true);
    AssetManager::instance().invalidateAll<TerrainMaterial>(true);
    ++generation_;
}

// ================================================================================ queries

namespace {

struct Components {  // every terrain query of game code ends up here: resolved once per registry
    Components() = default;
    explicit Components(const ComponentRegistry& r) : terrain(r, kTerrainName), transform(r, kTransformName) {}
    ComponentHandle<Terrain> terrain;
    ComponentHandle<Transform> transform;
};

// fn(entity, terrain, position) for the terrains of a world.
template <class F>
void forEachTerrain(const World& world, F&& fn) {
    const Components& components = resolvedComponents<Components>(world.registry());
    const ComponentId terrainId = components.terrain.id, transformId = components.transform.id;
    if (terrainId == kInvalidComponent || transformId == kInvalidComponent) return;
    world.forEachWith(terrainId, [&](EntityId e, const void* data) {
        const auto* t = static_cast<const Terrain*>(data);
        const auto* tr = static_cast<const Transform*>(world.get(transformId, e));
        if (tr && t->data) fn(e, *t, tr->position);
    });
}

// Where the terrains of a world are, by square of the ground plane. Every answer is checked against the world
// (a terrain that moved or is gone), and a miss compares the whole list, so nothing has to tell the index.
struct TileIndex {
    struct Entry {
        EntityId entity;
        uint64_t data;
        WorldPosition origin;
        float size;
    };
    std::vector<Entry> entries;  // entity order
    float cell = 1.0f;
    std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
    size_t terrains = 0;  // of the world, those without a file too
    uint64_t generation = 0;

    static uint64_t key(int32_t x, int32_t z) { return (uint64_t{static_cast<uint32_t>(x)} << 32) | static_cast<uint32_t>(z); }
    int32_t cellOf(double v) const { return static_cast<int32_t>(std::floor(v / cell)); }

    void build(const World& world) {
        TerrainStore& store = TerrainStore::instance();
        generation = store.generation();
        entries.clear();
        cells.clear();
        terrains = 0;
        cell = 1.0f;
        forEachTerrain(world, [&](EntityId e, const Terrain& t, const WorldPosition& origin) {
            ++terrains;
            const TerrainInfo info = store.info(t.data);
            entries.push_back({e, t.data, origin, info.size});  // (size 0: contains nothing)
            cell = std::max(cell, info.size);
        });
        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.entity < b.entity; });
        for (uint32_t i = 0; i < entries.size(); ++i) {
            const Entry& t = entries[i];
            if (t.size <= 0.0f) continue;
            for (int32_t z = cellOf(t.origin.exactZ()); z <= cellOf(t.origin.exactZ() + t.size); ++z)
                for (int32_t x = cellOf(t.origin.exactX()); x <= cellOf(t.origin.exactX() + t.size); ++x) cells[key(x, z)].push_back(i);
        }
    }

    bool same(const World& world) const {
        size_t n = 0;
        TerrainStore& store = TerrainStore::instance();
        const bool editing = store.editing();
        bool equal = generation == store.generation();
        forEachTerrain(world, [&](EntityId e, const Terrain& t, const WorldPosition& origin) {
            ++n;
            if (!equal) return;
            const auto it = std::lower_bound(entries.begin(), entries.end(), e, [](const Entry& a, EntityId id) { return a.entity < id; });
            equal = it != entries.end() && it->entity == e && it->data == t.data && it->origin.exactX() == origin.exactX() && it->origin.exactZ() == origin.exactZ() &&
                    (!editing || it->size == store.info(t.data).size);
        });
        return equal && n == terrains;
    }

    enum class Found { No, Yes, Stale };
    Found find(const World& world, double x, double z, TerrainTile& out) const {
        if (generation != TerrainStore::instance().generation()) return Found::Stale;
        const auto it = cells.find(key(cellOf(x), cellOf(z)));
        if (it == cells.end()) return Found::No;
        TerrainStore& store = TerrainStore::instance();
        const Components& components = resolvedComponents<Components>(world.registry());
        for (const uint32_t i : it->second) {
            const Entry& t = entries[i];
            const double tx = t.origin.exactX(), tz = t.origin.exactZ();
            if (x < tx || z < tz || x > tx + t.size || z > tz + t.size) continue;
            const auto* terrain = world.get(components.terrain, t.entity);
            const auto* transform = world.get(components.transform, t.entity);
            if (!terrain || !transform || terrain->data != t.data || transform->position.exactX() != tx || transform->position.exactZ() != tz) return Found::Stale;
            if (store.editing() && store.info(t.data).size != t.size) return Found::Stale;  // (its size is a slider in the editor)
            out.entity = t.entity;
            out.origin = transform->position;
            out.terrain = *terrain;
            out.info.size = t.size;
            return Found::Yes;
        }
        return Found::No;
    }
};

// The indexes this thread used last (a server's threads tick several worlds). They hold no pointers into their
// world and are checked at every use: a world that is gone, or another one at its address, does no harm.
TileIndex& indexOf(const World& world) {
    struct Slot {
        const World* world = nullptr;
        TileIndex index;
        uint64_t used = 0;
    };
    thread_local std::vector<Slot> slots;
    thread_local uint64_t clock = 0;
    ++clock;
    for (Slot& s : slots)
        if (s.world == &world) {
            s.used = clock;
            return s.index;
        }
    if (slots.size() < 16) slots.emplace_back();
    else std::iter_swap(std::min_element(slots.begin(), slots.end(), [](const Slot& a, const Slot& b) { return a.used < b.used; }), slots.end() - 1);
    Slot& s = slots.back();
    s.world = &world;
    s.used = clock;
    s.index.build(world);
    return s.index;
}

// The terrain next to one that is walked on: read in the background before anybody stands on it.
void readAhead(const World& world, const TerrainTile& tile, double x, double z) {
    const float reach = std::min(64.0f, tile.info.size * 0.1f);
    const double tx = x - tile.origin.exactX(), tz = z - tile.origin.exactZ();
    const float dx = tx < reach ? -reach : tile.info.size - tx < reach ? reach : 0.0f;
    const float dz = tz < reach ? -reach : tile.info.size - tz < reach ? reach : 0.0f;
    const Vec3 ahead[3] = {{dx, 0, 0}, {0, 0, dz}, {dx, 0, dz}};
    for (const Vec3& a : ahead) {
        if (a.x == 0.0f && a.z == 0.0f) continue;
        TerrainTile next;
        if (indexOf(world).find(world, x + a.x, z + a.z, next) == TileIndex::Found::Yes && next.entity != tile.entity) TerrainStore::instance().request(next.terrain.data);
    }
}

// Where a ray enters and leaves a box (false: it misses it).
bool rayBox(Vec3 o, Vec3 d, Vec3 lo, Vec3 hi, float maxDistance, float& enter) {
    float t0 = 0.0f, t1 = maxDistance;
    const float org[3] = {o.x, o.y, o.z}, dir[3] = {d.x, d.y, d.z}, mn[3] = {lo.x, lo.y, lo.z}, mx[3] = {hi.x, hi.y, hi.z};
    for (int a = 0; a < 3; ++a) {
        if (std::abs(dir[a]) < 1e-12f) {
            if (org[a] < mn[a] || org[a] > mx[a]) return false;
            continue;
        }
        const float a0 = (mn[a] - org[a]) / dir[a], a1 = (mx[a] - org[a]) / dir[a];
        t0 = std::max(t0, std::min(a0, a1));
        t1 = std::min(t1, std::max(a0, a1));
        if (t0 > t1) return false;
    }
    enter = t0;
    return true;
}

}  // namespace

float TerrainTile::distance(const WorldPosition& p) const {
    const Vec3 at = p - origin;
    const float dx = std::max({-at.x, 0.0f, at.x - info.size}), dz = std::max({-at.z, 0.0f, at.z - info.size});
    return std::sqrt(dx * dx + dz * dz);
}

std::vector<TerrainTile> terrainTiles(const World& world) {
    std::vector<TerrainTile> out;
    TerrainStore& store = TerrainStore::instance();
    forEachTerrain(world, [&](EntityId e, const Terrain& t, const WorldPosition& origin) {
        const TerrainInfo info = store.info(t.data);
        if (info.valid()) out.push_back({e, origin, t, info});
    });
    std::sort(out.begin(), out.end(), [](const TerrainTile& a, const TerrainTile& b) { return a.entity < b.entity; });
    return out;
}

bool terrainTileAt(const World& world, double x, double z, TerrainTile& out) {
    TileIndex& index = indexOf(world);
    TileIndex::Found found = index.find(world, x, z, out);
    if (found == TileIndex::Found::Stale || (found == TileIndex::Found::No && !index.same(world))) {
        index.build(world);
        found = index.find(world, x, z, out);
    }
    if (found != TileIndex::Found::Yes) return false;
    out.info = TerrainStore::instance().info(out.terrain.data);
    return true;
}

std::vector<TerrainInstance> terrainsIn(const World& world) { return terrainsNear(world, {}, INFINITY); }

std::vector<TerrainInstance> terrainsNear(const World& world, const WorldPosition& position, float reach) {
    std::vector<TerrainInstance> out;
    for (const TerrainTile& t : terrainTiles(world)) {
        if (t.distance(position) > reach) continue;
        std::shared_ptr<TerrainData> d = TerrainStore::instance().data(t.terrain.data);
        if (d && d->valid()) out.push_back({t.entity, t.origin, t.terrain, std::move(d)});
    }
    return out;
}

TerrainSample sampleTerrain(const World& world, const WorldPosition& position, bool layers) {
    TerrainSample s;
    TerrainTile t;
    if (!terrainTileAt(world, position.exactX(), position.exactZ(), t)) return s;
    TerrainStore& store = TerrainStore::instance();
    const std::shared_ptr<TerrainData> data = store.data(t.terrain.data);
    if (!data || !data->valid()) return s;
    if (!store.editing()) readAhead(world, t, position.exactX(), position.exactZ());
    const Vec3 at = position - t.origin;
    const float x = at.x, z = at.z;
    s.found = true;
    s.entity = t.entity;
    s.material = t.terrain.material;
    s.hole = data->hole(x, z);
    const float local = data->height(x, z);
    s.height = t.origin.y + local;
    s.normal = data->normal(x, z);
    s.slope = std::acos(std::clamp(s.normal.y, -1.0f, 1.0f)) * 57.2957795f;
    if (layers) {
        const std::shared_ptr<TerrainMaterial> m = store.material(t.terrain.material);
        float painted[TerrainData::kMaxLayers];
        data->paintWeights(x, z, painted);
        m->layerWeights(local, s.normal, data->curvature(x, z), position.x, position.z, painted, s.weights);
        float best = -1.0f;
        for (uint32_t i = 0; i < TerrainData::kMaxLayers; ++i)
            if (s.weights[i] > best) {
                best = s.weights[i];
                s.layer = i;
            }
    }
    return s;
}

bool terrainHeightInMemory(const World& world, double x, double z, float& height) {
    TerrainTile t;
    if (!terrainTileAt(world, x, z, t)) return false;
    TerrainStore& store = TerrainStore::instance();
    std::shared_ptr<const TerrainData> data = store.loaded(t.terrain.data);
    if (!data && t.info.lods > 1) data = store.lod(t.terrain.data, t.info.lods - 1);
    if (!data || !data->valid()) return false;
    height = t.origin.y + data->height(static_cast<float>(x - t.origin.exactX()), static_cast<float>(z - t.origin.exactZ()));
    return true;
}

bool loadTerrains(const World& world, const WorldPosition& position, float reach) {
    if (!std::isfinite(position.x) || !std::isfinite(position.z) || std::isnan(reach)) return true;
    TerrainStore& store = TerrainStore::instance();
    bool all = true;
    for (const TerrainTile& t : terrainTiles(world))
        if (t.distance(position) <= reach && !store.request(t.terrain.data)) all = false;
    return all;
}

bool raycastTerrain(const World& world, const WorldPosition& origin, Vec3 direction, float maxDistance, float& distance, uint32_t& entity) {
    const float len = std::sqrt(lengthSq(direction));
    if (len < 1e-8f) return false;
    const Vec3 d = direction * (1.0f / len);
    // the terrains whose box the ray meets, nearest first: only what it really reaches is loaded
    std::vector<std::pair<float, TerrainTile>> tiles;
    for (const TerrainTile& t : terrainTiles(world)) {
        const Vec3 lo{0.0f, t.info.minHeight - 0.1f, 0.0f}, hi{t.info.size, t.info.maxHeight + 0.1f, t.info.size};
        float enter = 0.0f;
        if (rayBox(origin - t.origin, d, lo, hi, maxDistance, enter)) tiles.emplace_back(enter, t);
    }
    std::stable_sort(tiles.begin(), tiles.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    bool hit = false;
    float best = maxDistance;
    for (const auto& [enter, t] : tiles) {
        if (hit && enter > best) break;
        const std::shared_ptr<TerrainData> data = TerrainStore::instance().data(t.terrain.data);
        float tt;
        if (data && data->valid() && data->raycast(origin - t.origin, d, best, tt) && tt < best) {
            best = tt;
            entity = t.entity;
            hit = true;
        }
    }
    if (hit) distance = best;
    return hit;
}

}  // namespace me
