#pragma once
// All plants of a world in one form, whether they follow from a terrain's rules (VegetationStore.h) or a game placed them
// (PlacedPlants.h): what draws or searches plants goes through this and does not care.
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "me/vegetation/PlacedPlants.h"
#include "me/vegetation/VegetationStore.h"

namespace me {

// The plants of one kind on one terrain or entity, in square cells.
struct PlantGrid {
    EntityId entity = kInvalidEntity;
    const Plant* plant = nullptr;
    WorldPosition origin;                 // positions of plants count from here
    float distance = 1.0f;                // multiplies the distance they are drawn to
    float x0 = 0.0f, z0 = 0.0f, cell = 1.0f;  // `columns` x `rows` squares of `cell` m from (x0, z0), m from the origin
    uint32_t columns = 1, rows = 1;
    // one of the two
    const VegetationTile* tile = nullptr;
    uint32_t index = 0;                   // of the plant in the tile's set
    const PlantPatch* patch = nullptr;

    // `nearest`: how far whoever asks is at least (far away a terrain's plants stand on a coarser copy of it). nullptr: not
    // there yet; `wait`: made before this returns.
    ME_EXPORT std::shared_ptr<const PlantCell> at(uint32_t x, uint32_t z, float nearest, bool wait = false) const;
    PlantKey key(const PlantInstance& p) const { return patch ? PlantKey{static_cast<uint32_t>(patch->id), p.x, 0} : PlantKey{plant->id, p.x, p.z}; }

    float width() const { return cell * static_cast<float>(columns); }
    float depth() const { return cell * static_cast<float>(rows); }
    // The cell a place is in, or the nearest one.
    uint32_t column(float x) const { return static_cast<uint32_t>(std::clamp(std::floor((x - x0) / cell), 0.0f, static_cast<float>(columns - 1))); }
    uint32_t row(float z) const { return static_cast<uint32_t>(std::clamp(std::floor((z - z0) / cell), 0.0f, static_cast<float>(rows - 1))); }
    // m on the ground plane from a place (from the origin) to a cell, and to the nearest one.
    float distanceTo(const Vec3& p, uint32_t x, uint32_t z) const {
        return away(p, x0 + static_cast<float>(x) * cell, z0 + static_cast<float>(z) * cell, cell, cell);
    }
    float distanceTo(const Vec3& p) const { return away(p, x0, z0, width(), depth()); }

private:
    static float away(const Vec3& p, float x, float z, float w, float d) {
        const float dx = std::max({x - p.x, p.x - x - w, 0.0f}), dz = std::max({z - p.z, p.z - z - d, 0.0f});
        return std::sqrt(dx * dx + dz * dz);
    }
};

struct PlantsOfWorld {
    std::vector<VegetationTile> tiles;
    std::vector<PlacedPlants::Placed> placed;

    bool empty() const { return tiles.empty() && placed.empty(); }
    // f(const PlantGrid&) for every kind that is switched on.
    template <class F>
    void each(F&& f) const {
        PlantGrid g;
        for (const VegetationTile& t : tiles) {
            g.entity = t.terrain.entity;
            g.origin = t.terrain.origin;
            g.distance = t.vegetation.distance;
            g.tile = &t;
            for (g.index = 0; g.index < t.set->plants.size(); ++g.index) {
                g.plant = &t.set->plants[g.index];
                if (!g.plant->enabled) continue;
                g.columns = g.rows = VegetationStore::cellsPerSide(t.terrain.info.size, *g.plant);
                g.cell = t.terrain.info.size / static_cast<float>(g.columns);
                f(static_cast<const PlantGrid&>(g));
            }
        }
        g = PlantGrid{};
        for (const PlacedPlants::Placed& p : placed) {
            g.entity = p.patch->entity;
            g.plant = &p.patch->plant;
            g.origin = p.origin;
            g.patch = p.patch.get();
            g.x0 = p.patch->x0;
            g.z0 = p.patch->z0;
            g.cell = p.patch->cell;
            g.columns = p.patch->columns;
            g.rows = p.patch->rows;
            f(static_cast<const PlantGrid&>(g));
        }
    }
};
ME_EXPORT PlantsOfWorld plantsIn(const World& world);

}  // namespace me
