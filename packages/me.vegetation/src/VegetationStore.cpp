#include "me/vegetation/VegetationStore.h"

#include <algorithm>
#include <cmath>

#include <nlohmann/json.hpp>

#include "me/assets/AssetAliases.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/JobSystem.h"
#include "me/core/Json.h"
#include "me/core/Profiler.h"
#include "me/terrain/LiveTerrains.h"
#include "me/terrain/TerrainStore.h"
#include "me/vegetation/PlantGrids.h"
#include "me/world/World.h"
#include "PlantScatter.h"

namespace me {
namespace {

using Clock = std::chrono::steady_clock;

constexpr double kEditBudget = 0.006;  // s of making cells on the editor's thread per frame

// Versions never repeat across reloads: what was made from a set compares them.
std::atomic<uint64_t> g_versions{1};
uint64_t newVersion() { return g_versions.fetch_add(1, std::memory_order_relaxed) << 32; }

AssetLoaderSet& loaders() {
    static AssetLoaderSet set(
        [](AssetManager& manager) {
            AssetLoaderOptions options;
            options.kind = AssetType::Vegetation;
            options.watch = false;  // changed in place by the editor: the store says when a file is read again
            options.label = "vegetation";
            manager.registerLoader<VegetationSet>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<VegetationSet> {
                    auto s = std::make_shared<VegetationSet>();
                    if (!s->load(file, error)) return nullptr;
                    s->version = newVersion();
                    return s;
                },
                nullptr, options);
            options.kind = AssetType::VegetationMap;
            manager.registerLoader<VegetationMap>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<VegetationMap> {
                    auto m = std::make_shared<VegetationMap>();
                    return m->load(file, error) ? m : nullptr;
                },
                [](const VegetationMap& m) { return m.bytes(); }, options);
            manager.setBudget<VegetationMap>(size_t{64} << 20);  // (those that are in use stay anyway)
        },
        [](AssetManager& manager) {
            manager.unregisterLoader<VegetationSet>();
            manager.unregisterLoader<VegetationMap>();
        });
    return set;
}

bool sameObject(const std::weak_ptr<const void>& a, const std::shared_ptr<const void>& b) { return !a.owner_before(b) && !b.owner_before(a); }

size_t bytesOf(const PlantCell& c) { return sizeof(PlantCell) + c.plants.capacity() * sizeof(PlantInstance); }

ScatterRect cellRect(float size, uint32_t side, uint32_t x, uint32_t z) {
    const float cell = size / static_cast<float>(side);
    // (the last one ends exactly at the edge)
    return {static_cast<float>(x) * cell, static_cast<float>(z) * cell, x + 1 == side ? size : static_cast<float>(x + 1) * cell,
            z + 1 == side ? size : static_cast<float>(z + 1) * cell};
}

// A rectangle of samples (`samples` over the terrain's side) may reach into a cell. Plants near it matter too: they keep
// others away (Plant::radius), and normals and curvature reach over a few samples.
bool touches(const TerrainRect& r, float samples, float size, const ScatterRect& cell, float around) {
    if (r.empty()) return false;
    const float m = size / samples, reach = around + 4.0f * m;
    return static_cast<float>(r.x0) * m - reach < cell.x1 && static_cast<float>(r.x1) * m + reach > cell.x0 && static_cast<float>(r.z0) * m - reach < cell.z1 &&
           static_cast<float>(r.z1) * m + reach > cell.z0;
}

float farthestRadius(const VegetationSet& set) {
    float r = 0.0f;
    for (const Plant& p : set.plants) r = std::max(r, p.radius * p.scaleMax);
    return r;
}

}  // namespace

// What a cell is made from.
struct VegetationStore::Ground {
    std::shared_ptr<const TerrainData> terrain;
    std::shared_ptr<const TerrainMaterial> material;
    std::shared_ptr<const VegetationMap> map;
    Source source;
};

void VegetationSettings::read(const nlohmann::json& j) {
    jsonRead(j, "distance", distance);
    jsonRead(j, "density", density);
    jsonRead(j, "memoryMegabytes", memoryMegabytes);
    distance = std::isfinite(distance) ? std::max(distance, 0.0f) : 1.0f;
    density = std::isfinite(density) ? std::clamp(density, 0.0f, 1.0f) : 1.0f;
}

nlohmann::json VegetationSettings::write() const { return {{"distance", distance}, {"density", density}, {"memoryMegabytes", memoryMegabytes}}; }

VegetationStore& VegetationStore::instance() {
    static VegetationStore* store = new VegetationStore();  // never destroyed: jobs may still run while the process ends
    return *store;
}

void VegetationStore::registerLoaders() { loaders().ensure(); }
void VegetationStore::unregisterLoaders() {
    instance().finishJobs();
    loaders().remove();
}

void VegetationStore::configure(const VegetationSettings& settings) {
    std::lock_guard lock(mutex_);
    settings_ = settings;
}

VegetationSettings VegetationStore::settings() const {
    std::lock_guard lock(mutex_);
    return settings_;
}

// ================================================================================ assets

std::shared_ptr<const VegetationSet> VegetationStore::set(uint64_t asset) {
    if (!asset) return nullptr;
    if (editing_) {
        std::lock_guard lock(mutex_);
        if (const auto it = sets_.find(asset); it != sets_.end()) return it->second;
    }
    loaders().ensure();
    return AssetManager::instance().loadNow<VegetationSet>(asset).get();
}

std::shared_ptr<const VegetationMap> VegetationStore::map(uint64_t asset) {
    if (!asset) return nullptr;
    if (editing_) {
        std::lock_guard lock(mutex_);
        if (const auto it = maps_.find(asset); it != maps_.end()) return it->second;
    }
    loaders().ensure();
    return AssetManager::instance().loadNow<VegetationMap>(asset).get();
}

// The objects were created by the loaders above; the manager hands them out as const like every asset.
std::shared_ptr<VegetationSet> VegetationStore::editSet(uint64_t asset) {
    std::shared_ptr<VegetationSet> s = std::const_pointer_cast<VegetationSet>(set(asset));
    std::lock_guard lock(mutex_);
    if (s) sets_[asset] = s;
    return s;
}

std::shared_ptr<VegetationMap> VegetationStore::editMap(uint64_t asset) {
    std::shared_ptr<VegetationMap> m = std::const_pointer_cast<VegetationMap>(map(asset));
    std::lock_guard lock(mutex_);
    if (m) maps_[asset] = m;
    return m;
}

void VegetationStore::setChanged(uint64_t asset) {
    std::lock_guard lock(mutex_);
    const auto it = sets_.find(asset);
    if (it == sets_.end()) return;
    it->second->version = newVersion();
    unsaved_.insert(asset);
}

void VegetationStore::mapChanged(uint64_t asset) {
    std::lock_guard lock(mutex_);
    unsaved_.insert(asset);
}

bool VegetationStore::save(uint64_t asset, std::string* error) {
    std::shared_ptr<VegetationSet> s;
    std::shared_ptr<VegetationMap> m;
    {
        std::lock_guard lock(mutex_);
        if (const auto it = sets_.find(asset); it != sets_.end()) s = it->second;
        if (const auto it = maps_.find(asset); it != maps_.end()) m = it->second;
    }
    if (!s && !m) return true;  // never changed: nothing to write
    const AssetDatabase* assets = activeAssets();
    const AssetInfo* info = assets ? assets->find(asset) : nullptr;
    if (!info) {
        if (error) *error = "vegetation asset not found";
        return false;
    }
    if (!(s ? s->save(info->path, error) : m->save(info->path, error))) return false;
    std::lock_guard lock(mutex_);
    unsaved_.erase(asset);
    return true;
}

std::vector<uint64_t> VegetationStore::unsaved() {
    std::lock_guard lock(mutex_);
    std::vector<uint64_t> out(unsaved_.begin(), unsaved_.end());
    std::sort(out.begin(), out.end());
    return out;
}

void VegetationStore::putSet(uint64_t asset, std::shared_ptr<VegetationSet> set) {
    loaders().ensure();
    set->version = newVersion();
    std::lock_guard lock(mutex_);
    if (editing_) sets_[asset] = set;
    AssetManager::instance().put<VegetationSet>(asset, std::move(set));
}

void VegetationStore::putMap(uint64_t asset, std::shared_ptr<VegetationMap> map) {
    loaders().ensure();
    std::lock_guard lock(mutex_);
    if (editing_) maps_[asset] = map;
    AssetManager::instance().put<VegetationMap>(asset, std::move(map));
}

void VegetationStore::fileChanged(uint64_t asset) {
    std::lock_guard lock(mutex_);
    if (unsaved_.count(asset)) return;
    sets_.erase(asset);
    maps_.erase(asset);
    AssetManager::instance().invalidate<VegetationSet>(asset);
    AssetManager::instance().invalidate<VegetationMap>(asset);
}

void VegetationStore::clear() {
    finishJobs();
    std::lock_guard lock(mutex_);
    cells_.clear();
    bytes_ = 0;
    sets_.clear();
    maps_.clear();
    unsaved_.clear();
    AssetManager::instance().invalidateAll<VegetationSet>(true);
    AssetManager::instance().invalidateAll<VegetationMap>(true);
}

// ================================================================================ cells

size_t VegetationStore::KeyHash::operator()(const Key& k) const {
    uint64_t h = k.terrain;
    const auto add = [&](uint64_t v) {
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 32;
    };
    add(k.set);
    add(k.map);
    add(static_cast<uint64_t>(std::hash<float>()(k.originX)) * 31 + std::hash<float>()(k.originZ));
    add(uint64_t{k.plant} << 32 | k.seed);
    add(uint64_t{k.x} << 32 | k.z);
    add(k.side + (static_cast<uint64_t>(std::hash<float>()(k.amount)) << 20));
    return static_cast<size_t>(h);
}

uint32_t VegetationStore::cellsPerSide(float size, const Plant& plant) {
    const float cell = std::clamp(plant.spacing * 24.0f, 12.0f, 256.0f);
    return static_cast<uint32_t>(std::clamp(std::ceil(size / cell), 1.0f, 65535.0f));
}

// The data plants are to stand on. False: not in memory yet (asked for).
bool VegetationStore::ground(const VegetationTile& tile, uint32_t level, bool wait, Ground& out) {
    TerrainStore& terrains = TerrainStore::instance();
    const uint64_t asset = tile.terrain.terrain.data;
    out.source.generation = terrains.generation();
    out.terrain = terrains.loaded(asset);
    out.source.level = 0;
    if (level > 0 && !out.terrain) {
        out.terrain = terrains.lod(asset, level, wait);
        out.source.level = level;
        if (!out.terrain && !wait) return false;
    }
    if (!out.terrain) {
        out.terrain = wait ? terrains.data(asset) : terrains.request(asset);
        out.source.level = 0;
    }
    if (!out.terrain || !out.terrain->valid()) return false;
    const LiveTerrains::Reading reading = LiveTerrains::instance().reading(asset);
    out.source.terrain = out.terrain;
    out.source.terrainVersion = out.terrain->version();
    out.material = terrains.material(tile.terrain.terrain.material);
    out.source.material = out.material->version;
    out.source.set = tile.set->version;
    if (tile.vegetation.map) out.map = map(tile.vegetation.map);
    if (out.map) {
        out.source.map = out.map;
        out.source.mapVersion = out.map->version();
    }
    return true;
}

// Whether a cell is what would be made now (lock held; no file is read for it).
bool VegetationStore::upToDate(Entry& e, const VegetationTile& tile, const Plant& plant, const ScatterRect& rect, uint32_t level) {
    TerrainStore& terrains = TerrainStore::instance();
    Source& s = e.source;
    if (!e.cell || s.level > level || s.generation != terrains.generation() || s.set != tile.set->version) return false;
    // (files do not change in a game: what does bumps generation(), except the ground that is dug up while playing)
    if (!editing_ && !LiveTerrains::instance().has(tile.terrain.terrain.data)) return true;
    if (!plant.layers.empty() && terrains.material(tile.terrain.terrain.material)->version != s.material) return false;
    const float size = tile.terrain.info.size, around = farthestRadius(*tile.set);
    const LiveTerrains::Reading reading = LiveTerrains::instance().reading(tile.terrain.terrain.data);
    if (const std::shared_ptr<const TerrainData> t = terrains.loaded(tile.terrain.terrain.data)) {
        if (s.level > 0 || !sameObject(s.terrain, t)) {
            if (t->dirty()) return false;  // (read again from its file: as it was)
        } else if (t->version() != s.terrainVersion) {
            TerrainRect heights, paint;
            if (!t->changesSince(s.terrainVersion, heights, paint) || touches(heights, static_cast<float>(t->resolution() - 1), size, rect, around) ||
                touches(paint, static_cast<float>(t->paintResolution()), size, rect, around))
                return false;
            s.terrainVersion = t->version();
        }
    }
    const auto m = tile.vegetation.map ? maps_.find(tile.vegetation.map) : maps_.end();
    if (m != maps_.end()) {  // (one that is not changed here is as it was)
        if (!sameObject(s.map, m->second)) return false;
        if (m->second->version() != s.mapVersion) {
            TerrainRect texels;
            if (!m->second->changesSince(s.mapVersion, texels) || touches(texels, static_cast<float>(m->second->resolution()), size, rect, around)) return false;
            s.mapVersion = m->second->version();
        }
    }
    return true;
}

namespace {

std::shared_ptr<PlantCell> makeCell(const ScatterInput& in, uint32_t plant, const ScatterRect& rect) {
    ME_PROFILE_SCOPE("Vegetation: plants of a cell");
    auto cell = std::make_shared<PlantCell>();
    scatterPlants(in, plant, rect, cell->plants);
    finishCell(*cell);
    return cell;
}

}  // namespace

void finishCell(PlantCell& cell) {
    static std::atomic<uint64_t> serial{0};
    cell.plants.shrink_to_fit();
    cell.minHeight = cell.plants.empty() ? 0.0f : INFINITY;
    cell.maxHeight = cell.plants.empty() ? 0.0f : -INFINITY;
    for (const PlantInstance& p : cell.plants) {
        cell.minHeight = std::min(cell.minHeight, p.position.y);
        cell.maxHeight = std::max(cell.maxHeight, p.position.y);
        cell.maxScale = std::max(cell.maxScale, p.scale);
    }
    cell.serial = ++serial;
}

void VegetationStore::keep(const Key& key, const Source& source, std::shared_ptr<PlantCell> made) {
    Entry& e = cells_[key];
    if (e.cell) bytes_ -= bytesOf(*e.cell);
    bytes_ += bytesOf(*made);
    e.cell = std::move(made);
    e.source = source;
    e.making = false;
}

std::shared_ptr<const PlantCell> VegetationStore::cell(const VegetationTile& tile, uint32_t plant, uint32_t x, uint32_t z, uint32_t level, bool wait) {
    if (!tile.set || plant >= tile.set->plants.size()) return nullptr;
    const Plant& p = tile.set->plants[plant];
    const float size = tile.terrain.info.size;
    const uint32_t side = cellsPerSide(size, p);
    if (x >= side || z >= side) return nullptr;
    level = std::min(level, std::max(tile.terrain.info.lods, 1u) - 1);
    const Vegetation& v = tile.vegetation;
    const Vec3 origin = tile.terrain.origin;
    const Key key{tile.terrain.terrain.data, v.set, v.map, origin.x, origin.z, v.amount, v.seed, p.id, side, x, z};
    const ScatterRect rect = cellRect(size, side, x, z);
    std::shared_ptr<const PlantCell> old;
    {
        std::unique_lock lock(mutex_);
        if (const uint64_t original = originalAsset(key.terrain); original != key.terrain && !cells_.count(key)) {
            // the ground was dug up for the first time: its plants are those of the terrain it was, but for where it changed
            Key before = key;
            before.terrain = original;
            if (const auto it = cells_.find(before); it != cells_.end() && it->second.cell) {
                Entry same = it->second;
                same.making = false;
                if (same.source.level == 0) same.source.terrain = TerrainStore::instance().loaded(key.terrain);
                bytes_ += bytesOf(*same.cell);
                cells_.emplace(key, std::move(same));
            }
        }
        Entry& e = cells_[key];
        e.used = Clock::now();
        if (upToDate(e, tile, p, rect, level)) return e.cell;
        if (wait) idle_.wait(lock, [&] { return !cells_[key].making; });
        Entry& now = cells_[key];
        if (wait && upToDate(now, tile, p, rect, level)) return now.cell;
        if (now.making) return now.cell;
        old = now.cell;
        const size_t most = std::max<size_t>(JobSystem::instance().workers(), 1) * 2;
        if (!wait && (editing_ ? spent_ > kEditBudget : jobs_ >= most)) return old;
    }
    Ground g;
    if (!ground(tile, level, wait, g)) return old;
    const auto make = [this, g, ground = key.terrain, key, rect, plant, origin, set = tile.set, seed = v.seed, amount = v.amount] {
        const LiveTerrains::Reading reading = LiveTerrains::instance().reading(ground);  // (nobody digs while the plants are placed)
        const ScatterInput in{g.terrain.get(), g.material.get(), set.get(), g.map.get(), origin, seed, amount};
        return makeCell(in, plant, rect);
    };
    if (wait || editing_) {
        const Clock::time_point start = Clock::now();
        std::shared_ptr<PlantCell> made = make();
        std::lock_guard lock(mutex_);
        spent_ += std::chrono::duration<double>(Clock::now() - start).count();
        std::shared_ptr<const PlantCell> result = made;
        keep(key, g.source, std::move(made));
        cells_[key].used = start;
        return result;
    }
    {
        std::lock_guard lock(mutex_);
        Entry& e = cells_[key];
        if (e.making) return e.cell;
        e.making = true;
        ++jobs_;
    }
    JobSystem::instance().run(
        [this, make, key, source = g.source] {
            std::shared_ptr<PlantCell> made = make();
            std::lock_guard lock(mutex_);
            keep(key, source, std::move(made));
            --jobs_;
            idle_.notify_all();
        },
        JobSystem::Priority::Background);
    return old;
}

void VegetationStore::trim() {
    PlacedPlants::instance().trim();
    const Clock::time_point now = Clock::now();
    std::lock_guard lock(mutex_);
    spent_ = 0.0;
    const size_t limit = size_t{settings_.memoryMegabytes} << 20;
    if (limit == 0 || bytes_ <= limit || now - trimmed_ < std::chrono::milliseconds(500)) return;
    trimmed_ = now;
    std::vector<std::pair<Clock::time_point, Key>> old;
    for (const auto& [key, e] : cells_)
        if (!e.making && now - e.used > std::chrono::seconds(1)) old.emplace_back(e.used, key);
    std::sort(old.begin(), old.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [used, key] : old) {
        if (bytes_ <= limit) break;
        const auto it = cells_.find(key);
        if (it->second.cell) bytes_ -= bytesOf(*it->second.cell);
        cells_.erase(it);
    }
}

VegetationStore::Stats VegetationStore::stats() const {
    std::lock_guard lock(mutex_);
    Stats s;
    for (const auto& [key, e] : cells_)
        if (e.cell) {
            ++s.cells;
            s.plants += e.cell->plants.size();
        }
    s.bytes = bytes_;
    s.jobs = jobs_;
    return s;
}

void VegetationStore::finishJobs() {
    PlacedPlants::instance().finishJobs();
    std::unique_lock lock(mutex_);
    idle_.wait(lock, [&] { return jobs_ == 0; });
}

// ================================================================================ worlds

std::vector<VegetationTile> vegetationIn(const World& world) {
    std::vector<VegetationTile> out;
    const ComponentId id = world.registry().idOf(kVegetationName);
    if (id == kInvalidComponent) return out;
    VegetationStore& store = VegetationStore::instance();
    bool any = false;
    world.forEachWith(id, [&](EntityId, const void* data) { any |= static_cast<const Vegetation*>(data)->set != 0; });
    if (!any) return out;
    for (const TerrainTile& t : terrainTiles(world)) {
        const auto* v = static_cast<const Vegetation*>(world.get(id, t.entity));
        if (!v || !v->set) continue;
        if (const std::shared_ptr<const VegetationSet> set = store.set(v->set)) out.push_back({t, *v, set, set->version});
    }
    return out;
}

PlantHit plantNear(const World& world, Vec3 position, float radius, bool collidingOnly) {
    PlantHit best;
    float nearest = radius * radius;
    if (!(radius >= 0.0f) || !std::isfinite(radius) || !std::isfinite(position.x) || !std::isfinite(position.z)) return best;
    plantsIn(world).each([&](const PlantGrid& grid) {
        if (collidingOnly && (!grid.plant->collision || (grid.tile && !grid.tile->vegetation.collision))) return;
        const Vec3 at = WorldPosition(position) - grid.origin;
        if (grid.distanceTo(at) > radius) return;
        for (uint32_t z = grid.row(at.z - radius); z <= grid.row(at.z + radius); ++z)
            for (uint32_t x = grid.column(at.x - radius); x <= grid.column(at.x + radius); ++x) {
                const std::shared_ptr<const PlantCell> c = grid.at(x, z, 0.0f, true);
                for (size_t k = 0; c && k < c->plants.size(); ++k) {
                    const PlantInstance& plant = c->plants[k];
                    const float dx = plant.position.x - at.x, dz = plant.position.z - at.z, d = dx * dx + dz * dz;
                    if (d > nearest || (best.found && d == nearest)) continue;
                    nearest = d;
                    best = {true, grid.entity, grid.key(plant), grid.plant->name, grid.plant->mesh, grid.origin + plant.position, plant.rotation, plant.scale};
                }
            }
    });
    return best;
}

PlantsOfWorld plantsIn(const World& world) { return {vegetationIn(world), PlacedPlants::instance().in(world)}; }

namespace {

// The coarsest copy of the ground that is good enough to stand on at a distance: its squares are small on the screen.
uint32_t groundLevel(float distance, const TerrainInfo& info) {
    const float cell = info.resolution > 1 ? info.size / static_cast<float>(info.resolution - 1) : 1.0f;
    return static_cast<uint32_t>(std::clamp(std::floor(std::log2(std::max(distance, 1.0f) / (256.0f * std::max(cell, 1e-3f)))), 0.0f, 31.0f));
}

}  // namespace

std::shared_ptr<const PlantCell> PlantGrid::at(uint32_t x, uint32_t z, float nearest, bool wait) const {
    if (patch) return patch->at(x, z, wait);
    // (blades are only seen near the camera: they stand on the ground itself)
    return VegetationStore::instance().cell(*tile, index, x, z, plant->kind == PlantKind::Grass ? 0 : groundLevel(nearest, tile->terrain.info), wait);
}

}  // namespace me
