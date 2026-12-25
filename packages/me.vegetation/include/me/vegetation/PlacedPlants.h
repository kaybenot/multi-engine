#pragma once
// Plants a game puts somewhere itself, for worlds whose ground is not the engine's terrain (meshes made in C#, tiles, a
// planet): a patch of plants stands on an entity - the piece of the world they belong to - and goes with it. Either the game
// says where each one is (trees, bushes, stones), or it gives the ground's heights over a rectangle and grass is spread on
// it. From there on they are plants like those of a terrain (VegetationStore.h): cells, levels of detail, flat pictures far
// away, collision. docs/design/vegetation-without-terrain.md
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

#include "me/core/Export.h"
#include "me/core/Math.h"
#include "me/core/Types.h"
#include "me/vegetation/VegetationSet.h"

namespace me {

class World;
struct PlantCell;

// One plant of a list (the same bytes as PlantPlace in C#).
struct PlantPlace {
    Vec3 position;                 // m from the entity
    Quat rotation;
    float scale = 1.0f;            // not above 0: left out
    uint32_t color = 0xFFFFFFFFu;  // sRGB RGBA8
};
static_assert(sizeof(PlantPlace) == 36);

// The ground under a rectangle as heights in a grid, bilinear in between.
struct GroundGrid {
    float x0 = 0.0f, z0 = 0.0f;       // m from the entity: the first sample
    float step = 1.0f;                // m between samples
    uint32_t columns = 0, rows = 0;   // samples along x and z, at least 2
    std::vector<float> heights;       // m above the entity, row by row; not a number: nothing grows around that sample
    std::vector<float> amounts;       // 0..1 per sample: how much grows there; empty: everything everywhere
    ME_EXPORT bool valid() const;
    float width() const { return static_cast<float>(columns - 1) * step; }
    float depth() const { return static_cast<float>(rows - 1) * step; }
    // False: outside, or no ground there.
    ME_EXPORT bool at(float x, float z, float& height, Vec3& normal, float& amount) const;
};

// Plants of one kind on one entity, in square cells. Does not change once made: any thread may read it.
class ME_EXPORT PlantPatch : public std::enable_shared_from_this<PlantPatch> {
public:
    PlantPatch(uint64_t id, EntityId entity, Plant kind, std::span<const PlantPlace> places);
    // `corner`: where the entity is; the grass of patches side by side continues across their border.
    PlantPatch(uint64_t id, EntityId entity, Plant kind, GroundGrid ground, const WorldPosition& corner, uint32_t seed);
    ~PlantPatch();
    PlantPatch(const PlantPatch&) = delete;
    PlantPatch& operator=(const PlantPatch&) = delete;

    const uint64_t id;
    const EntityId entity;
    const Plant plant;
    // the cells: `columns` x `rows` squares of `cell` m from (x0, z0), in m from the entity
    float x0 = 0.0f, z0 = 0.0f, cell = 1.0f;
    uint32_t columns = 0, rows = 0;

    // nullptr: not made yet (grass: a background job does it; `wait`: made before this returns).
    std::shared_ptr<const PlantCell> at(uint32_t x, uint32_t z, bool wait = false) const;
    // Between which heights their feet are, m above the entity. False: a patch of grass, or no plants.
    bool heights(float& low, float& high) const;
    // How many plants it was given (grass: 0).
    size_t listed() const { return listed_; }
    float maxScale() const { return maxScale_; }
    // Plants to bump into: how far the capsule of one gets from its foot on the ground plane (m); 0: there are none.
    float overhang() const { return overhang_; }

private:
    friend class PlacedPlants;
    struct Slot {
        std::shared_ptr<const PlantCell> cell;
        bool making = false;
        std::chrono::steady_clock::time_point used{};
    };
    std::shared_ptr<PlantCell> grow(uint32_t x, uint32_t z) const;
    void dropUnused(std::chrono::steady_clock::time_point before) const;

    GroundGrid ground_;
    double cornerX_ = 0.0, cornerZ_ = 0.0;
    uint32_t seed_ = 0;
    size_t listed_ = 0;
    float overhang_ = 0.0f, maxScale_ = 0.0f;
    mutable std::mutex mutex_;
    mutable std::vector<Slot> slots_;
};

// The patches of every world in this process.
class ME_EXPORT PlacedPlants {
public:
    static PlacedPlants& instance();

    // A name for the patch, never used twice; 0: there is no such entity, or nothing in it that can stand anywhere.
    uint64_t add(const World& world, EntityId entity, const Plant& kind, std::span<const PlantPlace> places);
    uint64_t addGrass(const World& world, EntityId entity, const Plant& kind, GroundGrid ground, uint32_t seed);
    bool remove(uint64_t patch);  // false: it is gone already
    bool has(uint64_t patch) const;
    // The world is destroyed.
    void forget(const World& world);

    struct Placed {
        std::shared_ptr<const PlantPatch> patch;
        WorldPosition origin;  // of its entity now
    };
    // Those of a world, in the order they came. Patches whose entity is gone go here.
    std::vector<Placed> in(const World& world);

    // Once a frame: grass nobody looked at for a while goes (it can be made again).
    void trim();
    void finishJobs();

private:
    friend class PlantPatch;
    using List = std::vector<std::shared_ptr<const PlantPatch>>;  // by id
    uint64_t keep(const World& world, std::shared_ptr<const PlantPatch> patch);
    bool startJob();
    void endJob();

    mutable std::mutex mutex_;
    std::unordered_map<const World*, List> worlds_;
    std::unordered_map<uint64_t, const World*> worldOf_;
    uint64_t lastId_ = 0;
    size_t tidyAt_ = 256;
    std::chrono::steady_clock::time_point trimmed_{};
    std::mutex jobsMutex_;
    std::condition_variable idle_;
    size_t jobs_ = 0;
};

}  // namespace me
