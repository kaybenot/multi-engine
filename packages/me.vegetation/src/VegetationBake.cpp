// Plants as a bake of the scene's light sees them: every model where it stands, those of terrains and those a game placed, a
// group per cell. Blades of grass are left out: millions of triangles that change little beyond the color of the ground.
#include "VegetationBake.h"

#include <chrono>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "me/core/Hash.h"
#include "me/vegetation/PlantGrids.h"

namespace me {
namespace {

// What stands in a cell, as a number: a cell that was dropped from memory and made again is the same one.
uint64_t contentOf(const PlantCell& cell) {
    using Clock = std::chrono::steady_clock;
    struct Known {
        uint64_t content = 0;
        Clock::time_point used;
    };
    static std::mutex mutex;
    static std::unordered_map<uint64_t, Known> all;  // by PlantCell::serial
    static size_t tidyAt = 1024;
    const std::lock_guard lock(mutex);
    const Clock::time_point now = Clock::now();
    if (all.size() >= tidyAt) {
        std::erase_if(all, [&](const auto& k) { return now - k.second.used > std::chrono::seconds(10); });
        tidyAt = std::max<size_t>(1024, all.size() * 2);
    }
    Known& known = all[cell.serial];
    known.used = now;
    if (known.content == 0) {
        uint64_t h = cell.plants.size();
        for (const PlantInstance& p : cell.plants) {
            const float place[8] = {p.position.x, p.position.y, p.position.z, p.rotation.x, p.rotation.y, p.rotation.z, p.rotation.w, p.scale};
            uint32_t bits[8];
            std::memcpy(bits, place, sizeof(bits));
            for (int i = 0; i < 8; i += 2) h = hashCombine(h, uint64_t{bits[i]} << 32 | bits[i + 1]);
            h = hashCombine(h, p.color);
        }
        known.content = h | 1;
    }
    return known.content;
}

}  // namespace

void vegetationBakeGeometry(const World& world, const BakeRegion& region, std::vector<BakeGeometry>& out) {
    plantsIn(world).each([&](const PlantGrid& grid) {
        const Plant& plant = *grid.plant;
        if (plant.kind != PlantKind::Model || plant.mesh == 0 || (grid.tile && !region.landscape)) return;
        const Vec3 from = region.origin - grid.origin;  // the region's middle, m from the grid's origin
        uint32_t x0 = 0, z0 = 0, x1 = grid.columns - 1, z1 = grid.rows - 1;
        if (region.range > 0.0f) {
            if (grid.distanceTo(from) > region.range) return;
            x0 = grid.column(from.x - region.range);
            x1 = grid.column(from.x + region.range);
            z0 = grid.row(from.z - region.range);
            z1 = grid.row(from.z + region.range);
        }
        for (uint32_t z = z0; z <= z1; ++z)
            for (uint32_t x = x0; x <= x1; ++x) {
                if (region.range > 0.0f && grid.distanceTo(from, x, z) > region.range) continue;
                const std::shared_ptr<const PlantCell> cell = grid.at(x, z, 0.0f, !region.pieces);
                if (!cell) {
                    if (region.missing) *region.missing = true;
                    continue;
                }
                if (cell->plants.empty()) continue;
                BakeGeometry g;
                g.entity = grid.entity;
                g.needsStatic = grid.patch != nullptr;  // (it goes with its entity)
                g.model = plant.mesh;
                g.material = plant.material;
                const Vec3 at = grid.origin - region.origin;
                g.transform.m[3][0] = at.x;
                g.transform.m[3][1] = at.y;
                g.transform.m[3][2] = at.z;
                if (region.pieces) g.stamp = hashCombine(hashCombine(contentOf(*cell), plant.mesh), plant.material) | 1;
                if (!region.pieces || !region.known || !region.known(g.stamp)) {
                    g.places.reserve(cell->plants.size());
                    for (const PlantInstance& p : cell->plants) g.places.push_back({p.position, p.rotation, {p.scale, p.scale, p.scale}, p.color});
                }
                out.push_back(std::move(g));
            }
    });
}

}  // namespace me
