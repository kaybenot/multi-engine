#include "me/terrain/TerrainStore.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me {

TerrainStore& TerrainStore::instance() {
    static TerrainStore* store = new TerrainStore();  // lives until exit (renderers may outlive statics)
    return *store;
}

void TerrainStore::setEditing(bool editing) {
    std::lock_guard lock(mutex_);
    if (editing_ == editing) return;
    editing_ = editing;
    // what was loaded read only has no base data: load again
    data_.clear();
    missing_.clear();
    ++generation_;
}

std::shared_ptr<TerrainData> TerrainStore::data(uint64_t asset) {
    if (!asset) return nullptr;
    std::lock_guard lock(mutex_);
    if (auto it = data_.find(asset); it != data_.end()) return it->second;
    if (missing_.count(asset)) return nullptr;
    AssetDatabase* assets = activeAssets();
    const AssetInfo* info = assets ? assets->find(asset) : nullptr;
    if (!info) {
        missing_.insert(asset);
        return nullptr;
    }
    auto d = std::make_shared<TerrainData>();
    std::string error;
    if (!d->load(info->path, &error, !editing_)) {
        logError("terrain: {}", error);
        missing_.insert(asset);
        return nullptr;
    }
    data_[asset] = d;
    return d;
}

std::shared_ptr<TerrainMaterial> TerrainStore::material(uint64_t asset) {
    std::lock_guard lock(mutex_);
    if (!default_) default_ = std::make_shared<TerrainMaterial>(TerrainMaterial::defaultMaterial());
    if (!asset) return default_;
    if (auto it = materials_.find(asset); it != materials_.end()) return it->second;
    if (missing_.count(asset)) return default_;
    AssetDatabase* assets = activeAssets();
    const AssetInfo* info = assets ? assets->find(asset) : nullptr;
    auto m = std::make_shared<TerrainMaterial>();
    std::string error;
    if (!info || !m->load(info->path, &error)) {
        if (!error.empty()) logError("terrain material: {}", error);
        missing_.insert(asset);
        return default_;
    }
    // versions must not repeat across reloads (renderers compare them)
    m->version = (generation_ << 32) + m->version;
    materials_[asset] = m;
    return m;
}

void TerrainStore::put(uint64_t asset, std::shared_ptr<TerrainData> data) {
    std::lock_guard lock(mutex_);
    missing_.erase(asset);
    data_[asset] = std::move(data);
    ++generation_;
}

void TerrainStore::putMaterial(uint64_t asset, std::shared_ptr<TerrainMaterial> material) {
    std::lock_guard lock(mutex_);
    missing_.erase(asset);
    material->version = (++generation_ << 32) + 1;
    materials_[asset] = std::move(material);
}

void TerrainStore::materialChanged(uint64_t asset) {
    std::lock_guard lock(mutex_);
    if (auto it = materials_.find(asset); it != materials_.end()) {
        ++it->second->version;
        unsavedMaterials_.insert(asset);
    }
}

bool TerrainStore::save(uint64_t asset, std::string* error) {
    std::shared_ptr<TerrainData> d;
    {
        std::lock_guard lock(mutex_);
        auto it = data_.find(asset);
        if (it == data_.end()) return true;  // never loaded: nothing to write
        d = it->second;
    }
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
    std::shared_ptr<TerrainMaterial> m;
    {
        std::lock_guard lock(mutex_);
        auto it = materials_.find(asset);
        if (it == materials_.end()) return true;
        m = it->second;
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
    for (const auto& [id, d] : data_)
        if (d->dirty()) out.push_back(id);
    return out;
}

std::vector<uint64_t> TerrainStore::unsavedMaterials() {
    std::lock_guard lock(mutex_);
    return {unsavedMaterials_.begin(), unsavedMaterials_.end()};
}

void TerrainStore::fileChanged(uint64_t asset) {
    std::lock_guard lock(mutex_);
    missing_.erase(asset);
    if (auto it = data_.find(asset); it != data_.end() && !it->second->dirty()) {
        data_.erase(it);
        ++generation_;
    }
    if (auto it = materials_.find(asset); it != materials_.end() && !unsavedMaterials_.count(asset)) {
        materials_.erase(it);
        ++generation_;
    }
}

void TerrainStore::clear() {
    std::lock_guard lock(mutex_);
    data_.clear();
    materials_.clear();
    missing_.clear();
    unsavedMaterials_.clear();
    ++generation_;
}

// ================================================================================ queries

std::vector<TerrainInstance> terrainsIn(const World& world) {
    std::vector<TerrainInstance> out;
    const ComponentRegistry& reg = world.registry();
    const ComponentId terrainId = reg.idOf(kTerrainName), transformId = reg.idOf(kTransformName);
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
