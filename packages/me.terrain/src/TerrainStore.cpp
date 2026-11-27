#include "me/terrain/TerrainStore.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/Log.h"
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
    const size_t paint = static_cast<size_t>(d.paintResolution()) * d.paintResolution();
    return sizeof(TerrainData) + samples * (3 * sizeof(float) + 1) + paint * 8 + d.derived().size();
}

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
    AssetManager::instance().invalidateAll<TerrainData>(true);
    ++generation_;
}

// The objects are created by the store's own loaders and handed out for editing in place: the manager keeps
// them as const like every asset, the store is where they are changed.
std::shared_ptr<TerrainData> TerrainStore::data(uint64_t asset) {
    if (!asset) return nullptr;
    terrainLoaders().ensure();
    const AssetRef<TerrainData> ref = AssetManager::instance().loadNow<TerrainData>(asset);
    std::shared_ptr<TerrainData> d = std::const_pointer_cast<TerrainData>(ref.get());
    if (d && editing_) {
        std::lock_guard lock(mutex_);
        data_[asset] = ref;
    }
    return d;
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
    return d->writeCollision(assets->importedPath(asset, ".hcol"), error);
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
    materials_.clear();
    unsavedMaterials_.clear();
    AssetManager::instance().invalidateAll<TerrainData>(true);
    AssetManager::instance().invalidateAll<TerrainMaterial>(true);
    ++generation_;
}

// ================================================================================ queries

std::vector<TerrainInstance> terrainsIn(const World& world) {
    std::vector<TerrainInstance> out;
    struct Components {  // every terrain query of game code ends up here: resolved once per registry
        Components() = default;
        explicit Components(const ComponentRegistry& r) : terrain(r, kTerrainName), transform(r, kTransformName) {}
        ComponentHandle<Terrain> terrain;
        ComponentHandle<Transform> transform;
    };
    const Components& components = resolvedComponents<Components>(world.registry());
    const ComponentId terrainId = components.terrain.id, transformId = components.transform.id;
    if (terrainId == kInvalidComponent || transformId == kInvalidComponent) return out;
    for (EntityId e : world.entitiesWith(terrainId)) {
        const auto* t = static_cast<const Terrain*>(world.get(terrainId, e));
        const auto* tr = static_cast<const Transform*>(world.get(transformId, e));
        if (!t || !tr || !t->data) continue;
        std::shared_ptr<TerrainData> d = TerrainStore::instance().data(t->data);
        if (!d || !d->valid()) continue;
        out.push_back({e, tr->position, *t, std::move(d)});
    }
    return out;
}

TerrainSample sampleTerrain(const World& world, Vec3 position, bool layers) {
    TerrainSample s;
    for (const TerrainInstance& t : terrainsIn(world)) {
        const float x = position.x - t.origin.x, z = position.z - t.origin.z;
        if (!t.data->contains(x, z)) continue;
        s.found = true;
        s.entity = t.entity;
        s.material = t.terrain.material;
        s.hole = t.data->hole(x, z);
        const float local = t.data->height(x, z);
        s.height = t.origin.y + local;
        s.normal = t.data->normal(x, z);
        s.slope = std::acos(std::clamp(s.normal.y, -1.0f, 1.0f)) * 57.2957795f;
        if (layers) {
            std::shared_ptr<TerrainMaterial> m = TerrainStore::instance().material(t.terrain.material);
            float painted[TerrainData::kMaxLayers];
            t.data->paintWeights(x, z, painted);
            m->layerWeights(local, s.normal, t.data->curvature(x, z), position.x, position.z, painted, s.weights);
            float best = -1.0f;
            for (uint32_t i = 0; i < TerrainData::kMaxLayers; ++i)
                if (s.weights[i] > best) {
                    best = s.weights[i];
                    s.layer = i;
                }
        }
        return s;
    }
    return s;
}

bool raycastTerrain(const World& world, Vec3 origin, Vec3 direction, float maxDistance, float& distance, uint32_t& entity) {
    const float len = std::sqrt(lengthSq(direction));
    if (len < 1e-8f) return false;
    const Vec3 d = direction * (1.0f / len);
    bool hit = false;
    float best = maxDistance;
    for (const TerrainInstance& t : terrainsIn(world)) {
        float tt;
        if (t.data->raycast(origin - t.origin, d, best, tt) && tt < best) {
            best = tt;
            entity = t.entity;
            hit = true;
        }
    }
    if (hit) distance = best;
    return hit;
}

}  // namespace me
