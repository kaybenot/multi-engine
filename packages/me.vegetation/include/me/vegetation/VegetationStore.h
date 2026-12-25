#pragma once
// The vegetation of a process: the sets and painted maps in memory, and the plants worked out from them.
//
// Plants are made in cells (squares of a terrain, larger for plants that stand far apart) by background jobs, near
// whoever asks: the renderer around its cameras, physics around what moves. Cells are shared by everything in the
// process that shows the same terrain and dropped when nobody asked for them for a while and they take more than
// VegetationSettings::memoryMegabytes. Nothing is ever written to disk: they can be made again at any time.
//
// Far away the ground is only in memory as a coarser copy (TerrainStore::lod); plants there stand on that copy, and
// their cell is made again from the full data when it gets near. Which places are taken hardly differs: a few plants at
// the borders of layers.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/core/Export.h"
#include "me/core/Math.h"
#include "me/terrain/TerrainTiles.h"
#include "me/vegetation/Scatter.h"
#include "me/vegetation/VegetationComponents.h"
#include "me/vegetation/VegetationMap.h"
#include "me/vegetation/VegetationSet.h"

namespace me {

class World;

// Project Settings > Vegetation (ProjectSettings/Vegetation.json).
struct VegetationSettings {
    static constexpr const char* kSection = "Vegetation";
    float distance = 1.0f;           // multiplies the distances all plants are drawn to
    float density = 1.0f;            // 0..1: share of the plants that is drawn (collision stays)
    uint32_t memoryMegabytes = 256;  // plants kept in memory; what is on the screen always is (0: no limit)

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

// A terrain with vegetation.
struct VegetationTile {
    TerrainTile terrain;
    Vegetation vegetation;
    std::shared_ptr<const VegetationSet> set;  // never null
    uint64_t setVersion = 0;                   // VegetationSet::version then (the editor changes sets in place)
};

// Plants of one kind in one square of a terrain.
struct PlantCell {
    std::vector<PlantInstance> plants;  // ordered by PlantInstance::order; positions from the terrain's corner
    float minHeight = 0.0f, maxHeight = 0.0f;  // of their feet, m above the terrain's Transform
    float maxScale = 0.0f;
    uint64_t serial = 0;                // never the same for two cells: what is made from a cell compares it
};

class ME_EXPORT VegetationStore {
public:
    static VegetationStore& instance();

    void configure(const VegetationSettings& settings);
    VegetationSettings settings() const;

    // ---- assets
    std::shared_ptr<const VegetationSet> set(uint64_t asset);  // nullptr: none, or not a set
    std::shared_ptr<const VegetationMap> map(uint64_t asset);
    // The editor changes them in place on its main thread (setEditing first) and says so.
    void setEditing(bool editing) { editing_ = editing; }
    bool editing() const { return editing_; }
    std::shared_ptr<VegetationSet> editSet(uint64_t asset);
    std::shared_ptr<VegetationMap> editMap(uint64_t asset);
    void setChanged(uint64_t asset);  // after changing it: bumps its version, marks it unsaved
    void mapChanged(uint64_t asset);  // marks it unsaved (VegetationMap::changed() was called)
    bool save(uint64_t asset, std::string* error = nullptr);  // a set or a map
    std::vector<uint64_t> unsaved();
    void putSet(uint64_t asset, std::shared_ptr<VegetationSet> set);
    void putMap(uint64_t asset, std::shared_ptr<VegetationMap> map);
    void fileChanged(uint64_t asset);  // on disk: read again on next use, unless it has changes here
    void clear();

    // ---- plants
    // How many cells a side a terrain of `size` m has for a plant.
    static uint32_t cellsPerSide(float size, const Plant& plant);
    // The plants of set->plants[plant] in cell (x, z). nullptr while they are not there yet: a job makes them (the ground
    // is loaded too if it has to be). `level`: the coarsest copy of the ground that is good enough. An older version of
    // the cell is handed out while a new one is made. wait: made before this returns. While editing (sets, maps and
    // terrains change in place) cells are made on the calling thread, a few milliseconds' worth per frame.
    std::shared_ptr<const PlantCell> cell(const VegetationTile& tile, uint32_t plant, uint32_t x, uint32_t z, uint32_t level = 0, bool wait = false);
    // Once a frame: drops cells over the memory limit nobody asked for lately. Cheap.
    void trim();
    struct Stats {
        size_t cells = 0, plants = 0, bytes = 0, jobs = 0;
    };
    Stats stats() const;
    // Waits for every cell that is being made (tests, screenshots).
    void finishJobs();

    static void registerLoaders();
    static void unregisterLoaders();

private:
    struct Key {
        uint64_t terrain = 0, set = 0, map = 0;
        float originX = 0, originZ = 0, amount = 1;
        uint32_t seed = 0, plant = 0;  // Plant::id
        uint32_t side = 0, x = 0, z = 0;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        size_t operator()(const Key& k) const;
    };
    struct Source {
        uint32_t level = 0;
        uint64_t generation = 0, terrainVersion = 0, material = 0, set = 0, mapVersion = 0;
        std::weak_ptr<const void> terrain, map;
    };
    struct Entry {
        std::shared_ptr<const PlantCell> cell;
        bool making = false;
        Source source;  // what it was made from
        std::chrono::steady_clock::time_point used{};
    };
    struct Ground;
    bool ground(const VegetationTile& tile, uint32_t level, bool wait, Ground& out);
    bool upToDate(Entry& e, const VegetationTile& tile, const Plant& plant, const ScatterRect& rect, uint32_t level);
    void keep(const Key& key, const Source& source, std::shared_ptr<PlantCell> made);  // (lock held)

    mutable std::mutex mutex_;
    std::condition_variable idle_;
    VegetationSettings settings_;
    std::unordered_map<Key, Entry, KeyHash> cells_;
    size_t bytes_ = 0, jobs_ = 0;
    std::chrono::steady_clock::time_point trimmed_{};
    double spent_ = 0.0;  // editing: seconds of making cells since the last trim()
    std::unordered_map<uint64_t, std::shared_ptr<VegetationSet>> sets_;  // edited here
    std::unordered_map<uint64_t, std::shared_ptr<VegetationMap>> maps_;
    std::unordered_set<uint64_t> unsaved_;
    std::atomic<bool> editing_{false};
};

// The terrains of a world with vegetation (their sets are read, their ground is not).
ME_EXPORT std::vector<VegetationTile> vegetationIn(const World& world);

// A plant near a place, e.g. the tree an axe hit: the nearest one (its foot) within `radius` m on the ground plane.
struct PlantHit {
    bool found = false;
    uint32_t entity = 0;   // the terrain with the vegetation, or the entity it was placed on (PlacedPlants.h)
    PlantKey key;
    std::string name;      // Plant::name
    uint64_t mesh = 0;
    Vec3 position;         // world
    Quat rotation;
    float scale = 1.0f;
};
// collidingOnly: only plants with collision.
ME_EXPORT PlantHit plantNear(const World& world, Vec3 position, float radius, bool collidingOnly = false);

}  // namespace me
