#include "me/replication/SimulationCells.h"

#include <algorithm>
#include <cmath>

namespace me {

SimulationCells::SimulationCells(const SimulationSettings& settings, float viewDistance)
    : settings_(settings), viewDistance_(std::max(viewDistance, 0.0f)) {
    settings_.cellSize = std::max(settings_.cellSize, 1.0f);
    settings_.farTickInterval = std::max<uint32_t>(settings_.farTickInterval, 1);
    wakeRadius_ = settings_.wakeRadius > 0.0f ? settings_.wakeRadius : viewDistance_ + settings_.cellSize;
}

int32_t SimulationCells::cellOf(float v) const { return static_cast<int32_t>(std::floor(v / settings_.cellSize)); }

void SimulationCells::update(const std::vector<Vec3>& viewers, double time) {
    woke_.clear();
    if (!settings_.sleep) return;
    for (auto& [k, c] : cells_) c.lod = SimulationLod::Far;  // Near again only if a viewer is close
    const float size = settings_.cellSize;
    for (const Vec3& v : viewers) {
        const int32_t x0 = cellOf(v.x - wakeRadius_), x1 = cellOf(v.x + wakeRadius_);
        const int32_t z0 = cellOf(v.z - wakeRadius_), z1 = cellOf(v.z + wakeRadius_);
        for (int32_t x = x0; x <= x1; ++x) {
            for (int32_t z = z0; z <= z1; ++z) {
                // distance from the viewer to the nearest point of the cell
                const float dx = std::max({static_cast<float>(x) * size - v.x, 0.0f, v.x - static_cast<float>(x + 1) * size});
                const float dz = std::max({static_cast<float>(z) * size - v.z, 0.0f, v.z - static_cast<float>(z + 1) * size});
                const float d2 = dx * dx + dz * dz;
                if (d2 > wakeRadius_ * wakeRadius_) continue;
                const uint64_t k = cellKey(x, z);
                auto [it, inserted] = cells_.try_emplace(k);
                if (inserted) {
                    auto slept = sleptAt_.find(k);
                    const double since = slept == sleptAt_.end() ? 0.0 : slept->second;
                    if (slept != sleptAt_.end()) sleptAt_.erase(slept);
                    woke_.push_back(CellWoke{x, z, Vec3{(static_cast<float>(x) + 0.5f) * size, 0.0f, (static_cast<float>(z) + 0.5f) * size},
                                             static_cast<float>(time - since)});
                }
                it->second.lastSeen = time;
                if (d2 <= viewDistance_ * viewDistance_) it->second.lod = SimulationLod::Near;
            }
        }
    }
    for (auto it = cells_.begin(); it != cells_.end();) {
        if (time - it->second.lastSeen > settings_.sleepDelay) {
            sleptAt_[it->first] = time;
            it = cells_.erase(it);
        } else {
            ++it;
        }
    }
}

SimulationLod SimulationCells::lod(Vec3 p) const {
    if (!settings_.sleep) return SimulationLod::Near;
    auto it = cells_.find(cellKey(cellOf(p.x), cellOf(p.z)));
    return it == cells_.end() ? SimulationLod::Asleep : it->second.lod;
}

bool SimulationCells::shouldTick(Vec3 p, EntityId e, Tick tick) const {
    switch (lod(p)) {
        case SimulationLod::Near: return true;
        case SimulationLod::Far: return (tick + e) % settings_.farTickInterval == 0;
        default: return false;
    }
}

}  // namespace me
