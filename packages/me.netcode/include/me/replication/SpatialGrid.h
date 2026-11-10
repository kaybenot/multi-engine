#pragma once
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "me/core/Types.h"

namespace me {

// Uniform 2D grid on the XZ plane, rebuilt every server tick.
// Interest management asks "which entities are within R of this player?" and this answers
// it in O(entities nearby) instead of O(all entities).
class SpatialGrid {
public:
    explicit SpatialGrid(float cellSize = 64.0f) : cellSize_(cellSize) {}

    void clear() {
        for (auto& [key, list] : cells_) list.clear();
    }
    void insert(EntityId e, Vec3 p) { cells_[key(cell(p.x), cell(p.z))].push_back({e, p}); }

    template <class F>
    void query(Vec3 center, float radius, F&& f) const {
        const float r2 = radius * radius;
        const int32_t x0 = cell(center.x - radius), x1 = cell(center.x + radius);
        const int32_t z0 = cell(center.z - radius), z1 = cell(center.z + radius);
        for (int32_t x = x0; x <= x1; ++x) {
            for (int32_t z = z0; z <= z1; ++z) {
                auto it = cells_.find(key(x, z));
                if (it == cells_.end()) continue;
                for (const Item& item : it->second) {
                    float dx = item.pos.x - center.x, dz = item.pos.z - center.z;
                    float d2 = dx * dx + dz * dz;
                    if (d2 <= r2) f(item.id, d2);
                }
            }
        }
    }

private:
    struct Item {
        EntityId id;
        Vec3 pos;
    };
    int32_t cell(float v) const { return static_cast<int32_t>(std::floor(v / cellSize_)); }
    static uint64_t key(int32_t x, int32_t z) {
        return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(z);
    }

    float cellSize_;
    std::unordered_map<uint64_t, std::vector<Item>> cells_;
};

}  // namespace me
