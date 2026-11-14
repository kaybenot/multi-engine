#pragma once
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "me/core/Types.h"

namespace me {

// Uniform 2D grid on the XZ plane for interest management: "which entities are within R of this
// player?" in O(entities nearby) instead of O(all entities).
//
// Incremental: an entity stays in its cell between ticks. update() with a new position only
// writes the position, and moves the entity to another cell when it crossed a cell border.
// Every entity may have its own radius (Relevance): queries pass it to the callback.
class InterestGrid {
public:
    explicit InterestGrid(float cellSize = 64.0f) : cellSize_(cellSize > 0.0f ? cellSize : 64.0f) {}

    // Inserts the entity or updates its position / radius (0 = the querying side's default).
    void update(EntityId e, Vec3 p, float radius = 0.0f) {
        const uint64_t k = key(cell(p.x), cell(p.z));
        auto [it, inserted] = slots_.try_emplace(e);
        Slot& slot = it->second;
        if (!inserted && slot.cell == k) {
            Item& item = cells_[k][slot.index];
            item.pos = p;
            item.radius = radius;
            return;
        }
        if (!inserted) {
            detach(slot);
            ++cellChanges_;
        }
        std::vector<Item>& list = cells_[k];
        slot.cell = k;
        slot.index = static_cast<uint32_t>(list.size());
        list.push_back({e, p, radius});
    }
    void remove(EntityId e) {
        auto it = slots_.find(e);
        if (it == slots_.end()) return;
        detach(it->second);
        slots_.erase(it);
    }
    bool contains(EntityId e) const { return slots_.count(e) != 0; }
    size_t size() const { return slots_.size(); }
    // How many times an entity moved to another cell (statistics, tests).
    uint64_t cellChanges() const { return cellChanges_; }

    // f(entity, distanceSquared, entityRadius) for every entity within `radius` of center (XZ).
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
                    const float dx = item.pos.x - center.x, dz = item.pos.z - center.z;
                    const float d2 = dx * dx + dz * dz;
                    if (d2 <= r2) f(item.id, d2, item.radius);
                }
            }
        }
    }

private:
    struct Item {
        EntityId id;
        Vec3 pos;
        float radius;
    };
    struct Slot {
        uint64_t cell = 0;
        uint32_t index = 0;
    };
    // Takes the entity out of its cell (swap-remove; the moved item's slot follows).
    void detach(const Slot& slot) {
        auto cellIt = cells_.find(slot.cell);
        if (cellIt == cells_.end()) return;
        std::vector<Item>& list = cellIt->second;
        if (slot.index + 1 < list.size()) {
            list[slot.index] = list.back();
            slots_[list[slot.index].id].index = slot.index;
        }
        list.pop_back();
        if (list.empty()) cells_.erase(cellIt);
    }
    int32_t cell(float v) const { return static_cast<int32_t>(std::floor(v / cellSize_)); }
    static uint64_t key(int32_t x, int32_t z) {
        return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(z);
    }

    float cellSize_;
    std::unordered_map<EntityId, Slot> slots_;
    std::unordered_map<uint64_t, std::vector<Item>> cells_;
    uint64_t cellChanges_ = 0;
};

}  // namespace me
