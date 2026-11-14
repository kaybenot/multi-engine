#pragma once
// Server: which parts of the world are simulated, and how often.
//
// The world is divided into square cells on the XZ plane (SimulationSettings::cellSize). A cell is
// awake while some player's viewer is within wakeRadius of it, and falls asleep sleepDelay
// seconds after the last one left. Every position has a level of detail:
//   Near:   within the view distance of a player: simulate fully, every tick,
//   Far:    awake, but no player sees it: simulate every farTickInterval-th tick (shouldTick),
//   Asleep: nobody near: do not simulate (NPC characters stand still). When a cell wakes up, the
//           CellWoke event says how long it slept, so game code catches up (timers kept as
//           timestamps instead of counted down every tick need nothing).
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "me/core/Types.h"

namespace me {

struct SimulationSettings {
    bool sleep = true;              // false: everything is always Near (no cells sleep)
    float cellSize = 128.0f;        // m
    float wakeRadius = 0.0f;        // m; 0 = the view distance + one cell
    float sleepDelay = 10.0f;       // s without players nearby before a cell sleeps
    uint32_t farTickInterval = 4;   // Far: simulated every Nth tick
};

// A cell woke up (emitted into the server world's events, C#: MultiEngine.CellWoke).
struct CellWoke {
    int32_t cellX = 0;
    int32_t cellZ = 0;
    Vec3 center;               // the cell's center (y = 0)
    float sleptSeconds = 0.0f; // since it fell asleep (or since the server started)
};
inline constexpr const char* kCellWokeName = "MultiEngine.CellWoke";

enum class SimulationLod : uint8_t { Near = 0, Far = 1, Asleep = 2 };

class SimulationCells {
public:
    SimulationCells(const SimulationSettings& settings, float viewDistance);

    // Once per tick, with the positions of the players' viewers and the server time (s).
    void update(const std::vector<Vec3>& viewers, double time);

    SimulationLod lod(Vec3 p) const;
    bool awake(Vec3 p) const { return lod(p) != SimulationLod::Asleep; }
    // Near: always; Far: every farTickInterval-th tick (spread over entities by their id); Asleep: never.
    bool shouldTick(Vec3 p, EntityId e, Tick tick) const;

    const SimulationSettings& settings() const { return settings_; }
    int32_t cellOf(float v) const;
    // Cells that woke up in the last update().
    const std::vector<CellWoke>& woke() const { return woke_; }
    size_t awakeCount() const { return cells_.size(); }
    // Every awake cell (key = cellKey(x, z)) and whether a player sees it (Near) or not (Far).
    template <class F>
    void forEachAwake(F&& f) const {
        for (const auto& [k, c] : cells_) f(static_cast<int32_t>(k >> 32), static_cast<int32_t>(k & 0xffffffffu), c.lod);
    }
    static uint64_t cellKey(int32_t x, int32_t z) {
        return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(z);
    }

private:
    struct Cell {
        double lastSeen = 0.0;
        SimulationLod lod = SimulationLod::Far;
    };
    SimulationSettings settings_;
    float viewDistance_;
    float wakeRadius_;
    std::unordered_map<uint64_t, Cell> cells_;    // awake cells
    std::unordered_map<uint64_t, double> sleptAt_;  // when a cell fell asleep
    std::vector<CellWoke> woke_;
};

}  // namespace me
