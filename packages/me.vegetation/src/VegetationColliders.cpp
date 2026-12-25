#include "VegetationColliders.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetAliases.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Hash.h"
#include "me/physics/StaticColliders.h"
#include "me/terrain/LiveTerrains.h"
#include "me/terrain/TerrainData.h"
#include "me/terrain/TerrainMaterial.h"
#include "me/terrain/TerrainStore.h"
#include "me/vegetation/PlantGrids.h"
#include "me/vegetation/VegetationStore.h"
#include "me/world/World.h"

namespace me {
namespace {

// What the plants of a terrain are worked out from, read from the files on disk by whoever needs it first, and copies of
// what is small. Shared by nothing else: the editor may go on changing its own.
struct SavedGround {
    std::filesystem::path terrainFile, mapFile;
    VegetationSet set;
    TerrainMaterial material;
    std::once_flag once;
    TerrainData terrain;
    VegetationMap map;
    bool hasMap = false;

    void read() {
        std::call_once(once, [this] {
            terrain.load(terrainFile, nullptr, true);
            hasMap = !mapFile.empty() && map.load(mapFile);
        });
    }
};

// The plants with collision of a world, as they were when it was made.
class PlantField final : public StaticColliderField {
public:
    explicit PlantField(std::vector<VegetationTile> tiles, std::vector<std::shared_ptr<SavedGround>> saved = {}) : tiles_(std::move(tiles)), saved_(std::move(saved)) {
        for (const VegetationTile& t : tiles_) {
            grid_ = std::max(grid_, t.terrain.info.size);
            for (const Plant& p : t.set->plants) {
                if (!collides(p)) continue;
                const bool leans = p.align > 0.0f || p.tilt > 0.0f;
                reach_ = std::max(reach_, p.scaleMax * (p.collisionRadius + (leans ? p.collisionHeight : 0.0f)));
            }
        }
        for (const VegetationTile& t : tiles_) dug_.push_back(dugVersion(t));
        for (uint32_t i = 0; i < tiles_.size(); ++i) forSquares(rectOf(tiles_[i]), [&](uint64_t key) { squares_[key].push_back(i); });
    }

    static bool collides(const Plant& p) { return p.enabled && p.collision && p.collisionRadius > 0.0f; }

    // Of ground that is changed while playing: which state of it (0: ground as in its file).
    static uint64_t dugVersion(const VegetationTile& t) {
        const LiveTerrains::Reading reading = LiveTerrains::instance().reading(t.terrain.terrain.data);
        return reading.keep ? LiveTerrains::instance().data(t.terrain.terrain.data)->version() : 0;
    }

    bool sameAs(const std::vector<VegetationTile>& tiles) const {
        for (size_t i = 0; i < std::min(tiles.size(), dug_.size()); ++i)
            if (dugVersion(tiles[i]) != dug_[i]) return false;
        return std::equal(tiles.begin(), tiles.end(), tiles_.begin(), tiles_.end(), [](const VegetationTile& a, const VegetationTile& b) {
            const Vegetation &v = a.vegetation, &w = b.vegetation;
            return a.terrain.entity == b.terrain.entity && a.terrain.terrain.data == b.terrain.terrain.data && a.terrain.terrain.material == b.terrain.terrain.material &&
                   a.terrain.origin.x == b.terrain.origin.x && a.terrain.origin.y == b.terrain.origin.y && a.terrain.origin.z == b.terrain.origin.z &&
                   a.terrain.info.size == b.terrain.info.size && a.terrain.info.minHeight == b.terrain.info.minHeight &&
                   a.terrain.info.maxHeight == b.terrain.info.maxHeight && a.set == b.set && a.setVersion == b.setVersion && v.map == w.map && v.seed == w.seed &&
                   v.amount == w.amount;
        });
    }

    void collect(const StaticColliderRect& rect, std::vector<StaticCapsule>& out) const override {
        if (!saved_.empty()) return collectSaved(rect, out);
        forCells(rect, [&](const VegetationTile& t, uint32_t plant, uint32_t x, uint32_t z) {
            const std::shared_ptr<const PlantCell> cell = VegetationStore::instance().cell(t, plant, x, z, 0, true);
            if (!cell) return;
            const Plant& p = t.set->plants[plant];
            for (const PlantInstance& i : cell->plants) {
                const WorldPosition foot = t.terrain.origin + i.position;
                if (foot.x < rect.x0 || foot.x >= rect.x1 || foot.z < rect.z0 || foot.z >= rect.z1) continue;
                out.push_back({t.terrain.entity, foot, i.rotation, p.collisionRadius * i.scale, p.collisionHeight * i.scale});
            }
        });
    }

    std::shared_ptr<const StaticColliderField> saved() const override {
        const AssetDatabase* assets = activeAssets();
        if (!assets) return nullptr;
        std::vector<VegetationTile> tiles;
        std::vector<std::shared_ptr<SavedGround>> grounds;
        for (const VegetationTile& t : tiles_) {
            const AssetInfo* terrain = assets->find(originalAsset(t.terrain.terrain.data));
            if (!terrain) continue;
            const auto ground = std::make_shared<SavedGround>();
            ground->terrainFile = terrain->path;
            if (const AssetInfo* map = t.vegetation.map ? assets->find(t.vegetation.map) : nullptr) ground->mapFile = map->path;
            ground->set = *t.set;
            ground->material = *TerrainStore::instance().material(t.terrain.terrain.material);
            tiles.push_back(t);
            tiles.back().set = std::shared_ptr<const VegetationSet>(ground, &ground->set);
            grounds.push_back(ground);
        }
        return tiles.empty() ? nullptr : std::make_shared<PlantField>(std::move(tiles), std::move(grounds));
    }

    uint64_t savedStamp() const override {
        const AssetDatabase* assets = activeAssets();
        const auto written = [&](uint64_t asset) -> int64_t {
            const AssetInfo* info = assets && asset ? assets->find(asset) : nullptr;
            std::error_code ec;
            const auto time = info ? std::filesystem::last_write_time(info->path, ec) : std::filesystem::file_time_type{};
            return !info || ec ? 0 : static_cast<int64_t>(time.time_since_epoch().count());
        };
        uint64_t sum = 0;  // (the same whatever order the world keeps its entities in)
        for (const VegetationTile& t : tiles_) {
            uint64_t h = std::hash<std::string>{}(t.set->toJson().dump());
            h = hashCombine(h, TerrainStore::instance().material(t.terrain.terrain.material)->version);
            for (const uint64_t asset : {originalAsset(t.terrain.terrain.data), t.vegetation.map}) h = hashCombine(hashCombine(h, asset), static_cast<uint64_t>(written(asset)));
            h = hashCombine(hashCombine(h, t.vegetation.seed), std::hash<float>{}(t.vegetation.amount));
            for (const float v : {t.terrain.origin.x, t.terrain.origin.y, t.terrain.origin.z}) h = hashCombine(h, std::hash<float>{}(v));
            sum += h;
        }
        return sum;
    }

    void prepare(const StaticColliderRect& rect) const override {
        if (!saved_.empty()) return;
        forCells(rect, [](const VegetationTile& t, uint32_t plant, uint32_t x, uint32_t z) { VegetationStore::instance().cell(t, plant, x, z, 0, false); });
    }

    bool heights(const StaticColliderRect& rect, float& low, float& high) const override {
        bool any = false;
        forTiles(rect, [&](const VegetationTile& t) {
            float tallest = 0.0f, deepest = 0.0f;
            for (const Plant& p : t.set->plants) {
                if (!collides(p)) continue;
                tallest = std::max(tallest, p.scaleMax * std::max(p.collisionHeight, 2.0f * p.collisionRadius) - std::min(p.sink, 0.0f) * p.scaleMax);
                deepest = std::max(deepest, p.scaleMax * std::max(p.sink, 0.0f));
            }
            const float a = t.terrain.origin.y + t.terrain.info.minHeight - deepest - 0.1f, b = t.terrain.origin.y + t.terrain.info.maxHeight + tallest + 0.1f;
            low = any ? std::min(low, a) : a;
            high = any ? std::max(high, b) : b;
            any = true;
        });
        return any;
    }

    float reach() const override { return reach_; }

private:
    static StaticColliderRect rectOf(const VegetationTile& t) {
        const Vec3 o = t.terrain.origin;
        return {o.x, o.z, o.x + t.terrain.info.size, o.z + t.terrain.info.size};
    }
    // Straight from the rules: nothing of the store is used, and no two calls share anything they change.
    void collectSaved(const StaticColliderRect& rect, std::vector<StaticCapsule>& out) const {
        std::vector<PlantInstance> plants;
        forTiles(rect, [&](const VegetationTile& t) {
            SavedGround& ground = *saved_[static_cast<size_t>(&t - tiles_.data())];
            ground.read();
            if (!ground.terrain.valid()) return;
            const WorldPosition origin = t.terrain.origin;
            const float size = t.terrain.info.size;
            const ScatterInput in{&ground.terrain, &ground.material, &ground.set, ground.hasMap ? &ground.map : nullptr, origin, t.vegetation.seed, t.vegetation.amount};
            const ScatterRect part{std::max(rect.x0 - origin.x, 0.0f), std::max(rect.z0 - origin.z, 0.0f), std::min(rect.x1 - origin.x, size), std::min(rect.z1 - origin.z, size)};
            if (part.x0 >= part.x1 || part.z0 >= part.z1) return;
            for (uint32_t i = 0; i < ground.set.plants.size(); ++i) {
                const Plant& p = ground.set.plants[i];
                if (!collides(p)) continue;
                plants.clear();
                scatterPlants(in, i, part, plants);
                for (const PlantInstance& one : plants)
                    out.push_back({t.terrain.entity, origin + one.position, one.rotation, p.collisionRadius * one.scale, p.collisionHeight * one.scale});
            }
        });
    }

    static bool touch(const StaticColliderRect& a, const StaticColliderRect& b) { return a.x0 <= b.x1 && b.x0 <= a.x1 && a.z0 <= b.z1 && b.z0 <= a.z1; }

    // The squares of the index (as large as the largest terrain) a rectangle touches.
    template <class Each>
    void forSquares(const StaticColliderRect& r, Each&& each) const {
        const auto square = [this](float v) { return static_cast<int>(std::clamp(std::floor(v / grid_), -1.0e9f, 1.0e9f)); };
        for (int z = square(r.z0); z <= square(r.z1); ++z)
            for (int x = square(r.x0); x <= square(r.x1); ++x) each(uint64_t{static_cast<uint32_t>(x)} << 32 | static_cast<uint32_t>(z));
    }
    // The terrains a rectangle touches, once each (it is not larger than a square: at most four of them are looked at).
    template <class Each>
    void forTiles(const StaticColliderRect& r, Each&& each) const {
        std::vector<uint32_t> found;
        forSquares(r, [&](uint64_t key) {
            if (const auto it = squares_.find(key); it != squares_.end()) found.insert(found.end(), it->second.begin(), it->second.end());
        });
        std::sort(found.begin(), found.end());
        found.erase(std::unique(found.begin(), found.end()), found.end());
        for (const uint32_t i : found)
            if (touch(r, rectOf(tiles_[i]))) each(tiles_[i]);
    }
    template <class Each>
    void forCells(const StaticColliderRect& r, Each&& each) const {
        forTiles(r, [&](const VegetationTile& t) {
            for (uint32_t i = 0; i < t.set->plants.size(); ++i) {
                if (!collides(t.set->plants[i])) continue;
                const uint32_t side = VegetationStore::cellsPerSide(t.terrain.info.size, t.set->plants[i]);
                const float cell = t.terrain.info.size / static_cast<float>(side);
                const auto index = [&](float v) { return static_cast<uint32_t>(std::clamp(std::floor(v / cell), 0.0f, static_cast<float>(side - 1))); };
                // (a little more: rounding may put a plant next to its cell's border on the other side of the rectangle's)
                const float x0 = r.x0 - t.terrain.origin.x - 0.01f, x1 = r.x1 - t.terrain.origin.x + 0.01f;
                const float z0 = r.z0 - t.terrain.origin.z - 0.01f, z1 = r.z1 - t.terrain.origin.z + 0.01f;
                for (uint32_t z = index(z0); z <= index(z1); ++z)
                    for (uint32_t x = index(x0); x <= index(x1); ++x) each(t, i, x, z);
            }
        });
    }

    std::vector<VegetationTile> tiles_;
    std::vector<uint64_t> dug_;  // per tile
    std::vector<std::shared_ptr<SavedGround>> saved_;  // per tile; empty: the store's
    std::unordered_map<uint64_t, std::vector<uint32_t>> squares_;
    float grid_ = 1.0f, reach_ = 0.0f;
};

std::shared_ptr<const StaticColliderField> plantsOf(const World& world, const std::shared_ptr<const StaticColliderField>& last) {
    VegetationStore::instance().trim();  // (a server draws nothing: nobody else does it there)
    std::vector<VegetationTile> tiles = vegetationIn(world);
    std::erase_if(tiles, [](const VegetationTile& t) {
        return !t.vegetation.collision || std::none_of(t.set->plants.begin(), t.set->plants.end(), PlantField::collides);
    });
    if (tiles.empty()) return nullptr;
    if (last && static_cast<const PlantField*>(last.get())->sameAs(tiles)) return last;
    return std::make_shared<PlantField>(std::move(tiles));
}

// The plants a game placed itself (PlacedPlants.h), as they were when it was made: patches do not change.
class PlacedField final : public StaticColliderField {
public:
    explicit PlacedField(std::vector<PlacedPlants::Placed> placed) : placed_(std::move(placed)) {
        for (const PlacedPlants::Placed& p : placed_) {
            reach_ = std::max(reach_, p.patch->overhang());
            square_ = std::max({square_, p.patch->cell * static_cast<float>(p.patch->columns), p.patch->cell * static_cast<float>(p.patch->rows)});
        }
        for (uint32_t i = 0; i < placed_.size(); ++i) forSquares(rectOf(placed_[i]), [&](uint64_t key) { squares_[key].push_back(i); });
    }

    bool sameAs(const std::vector<PlacedPlants::Placed>& placed) const {
        return std::equal(placed.begin(), placed.end(), placed_.begin(), placed_.end(),
                          [](const auto& a, const auto& b) { return a.patch == b.patch && distanceSq(a.origin, b.origin) == 0.0f; });
    }

    void collect(const StaticColliderRect& rect, std::vector<StaticCapsule>& out) const override {
        forCells(rect, [&](const PlacedPlants::Placed& p, const PlantCell& cell) {
            const Plant& kind = p.patch->plant;
            for (const PlantInstance& i : cell.plants) {
                const WorldPosition foot = p.origin + i.position;
                if (foot.x < rect.x0 || foot.x >= rect.x1 || foot.z < rect.z0 || foot.z >= rect.z1) continue;
                out.push_back({p.patch->entity, foot, i.rotation, kind.collisionRadius * i.scale, kind.collisionHeight * i.scale, {}, false});
            }
        });
    }

    bool heights(const StaticColliderRect& rect, float& low, float& high) const override {
        bool any = false;
        forCells(rect, [&](const PlacedPlants::Placed& p, const PlantCell& cell) {
            const float tall = cell.maxScale * std::max(p.patch->plant.collisionHeight, 2.0f * p.patch->plant.collisionRadius);
            const float a = p.origin.y + cell.minHeight - tall, b = p.origin.y + cell.maxHeight + tall;  // (one may hang from a ceiling)
            low = any ? std::min(low, a) : a;
            high = any ? std::max(high, b) : b;
            any = true;
        });
        return any;
    }

    float reach() const override { return reach_; }

private:
    static StaticColliderRect rectOf(const PlacedPlants::Placed& p) {
        const float x = p.origin.x + p.patch->x0, z = p.origin.z + p.patch->z0;
        return {x, z, x + p.patch->cell * static_cast<float>(p.patch->columns), z + p.patch->cell * static_cast<float>(p.patch->rows)};
    }
    // The squares of the index (as large as the largest patch: each is in four of them at most).
    template <class Each>
    void forSquares(const StaticColliderRect& r, Each&& each) const {
        const auto square = [this](float v) { return static_cast<int64_t>(std::clamp(std::floor(v / square_), -1.0e9f, 1.0e9f)); };
        for (int64_t z = square(r.z0); z <= square(r.z1); ++z)
            for (int64_t x = square(r.x0); x <= square(r.x1); ++x) each(uint64_t{static_cast<uint32_t>(x)} << 32 | static_cast<uint32_t>(z));
    }
    template <class Each>
    void forCells(const StaticColliderRect& r, Each&& each) const {
        std::vector<uint32_t> found;
        forSquares(r, [&](uint64_t key) {
            if (const auto it = squares_.find(key); it != squares_.end()) found.insert(found.end(), it->second.begin(), it->second.end());
        });
        std::sort(found.begin(), found.end());
        found.erase(std::unique(found.begin(), found.end()), found.end());
        for (const uint32_t i : found) {
            const PlacedPlants::Placed& p = placed_[i];
            const PlantPatch& patch = *p.patch;
            // (a little more: rounding may put a plant next to its cell's border on the other side of the rectangle's)
            const double left = p.origin.exactX() + static_cast<double>(patch.x0), back = p.origin.exactZ() + static_cast<double>(patch.z0);
            const auto index = [&](float at, double from) { return std::floor((static_cast<double>(at) - from) / static_cast<double>(patch.cell)); };
            const double x0 = index(r.x0 - 0.01f, left), x1 = index(r.x1 + 0.01f, left), z0 = index(r.z0 - 0.01f, back), z1 = index(r.z1 + 0.01f, back);
            const double lastX = patch.columns - 1.0, lastZ = patch.rows - 1.0;
            // (what stands on the last border belongs to the last cell)
            if (x1 < 0.0 || z1 < 0.0 || x0 > lastX + 1.0 || z0 > lastZ + 1.0) continue;
            for (auto z = static_cast<uint32_t>(std::clamp(z0, 0.0, lastZ)); z <= static_cast<uint32_t>(std::min(z1, lastZ)); ++z)
                for (auto x = static_cast<uint32_t>(std::clamp(x0, 0.0, lastX)); x <= static_cast<uint32_t>(std::min(x1, lastX)); ++x)
                    if (const std::shared_ptr<const PlantCell> cell = patch.at(x, z); cell && !cell->plants.empty()) each(p, *cell);
        }
    }

    std::vector<PlacedPlants::Placed> placed_;
    std::unordered_map<uint64_t, std::vector<uint32_t>> squares_;
    float square_ = 32.0f, reach_ = 0.0f;
};

std::shared_ptr<const StaticColliderField> placedOf(const World& world, const std::shared_ptr<const StaticColliderField>& last) {
    std::vector<PlacedPlants::Placed> placed = PlacedPlants::instance().in(world);
    std::erase_if(placed, [](const PlacedPlants::Placed& p) { return !(p.patch->overhang() > 0.0f); });
    if (placed.empty()) return nullptr;
    if (last && static_cast<const PlacedField*>(last.get())->sameAs(placed)) return last;
    return std::make_shared<PlacedField>(std::move(placed));
}

int g_registered = 0;
constexpr const char* kId = "me.vegetation";
constexpr const char* kPlacedId = "me.vegetation.placed";

}  // namespace

void registerVegetationColliders() {
    if (g_registered++ > 0) return;
    addStaticColliderSource(kId, plantsOf);
    addStaticColliderSource(kPlacedId, placedOf);
}

void unregisterVegetationColliders() {
    if (g_registered == 0 || --g_registered > 0) return;
    removeStaticColliderSource(kId);
    removeStaticColliderSource(kPlacedId);
}

}  // namespace me
