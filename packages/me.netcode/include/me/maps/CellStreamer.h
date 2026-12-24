#pragma once
// Clients of streaming maps (open worlds): the map's cells around the camera, loaded in the
// background while the player moves.
//
// Rings around the camera (distance to a cell's nearest point; a cell drops to a lower level only
// beyond that level's distance * hysteresis, so it does not flicker at the border):
//   Full     the cell's client part (its ClientOnly and Static entities), colliders included
//            (prediction of the own character collides with them)
//   Reduced  the same without colliders: nothing collides with the player that far away
//   Hlod     the cell's HLOD: one merged, simplified mesh baked in the editor (if the cell has one)
//   beyond   nothing: the map's global part (terrain, sky, water) covers the horizon
// Cell files are read and parsed on a worker thread; entities are created on the client's thread,
// at most entitiesPerFrame each frame, so a cell coming in never stalls a frame. A cell's old level
// stays until its new one is complete. Above the memory budget the farthest cells go first.
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/core/SerialJobs.h"
#include "me/maps/MapCells.h"
#include "me/world/World.h"

namespace me {

struct StreamingSettings {
    float fullDistance = 0.0f;     // m; 0 = one cell
    float reducedDistance = 0.0f;  // m; 0 = two cells
    float hlodDistance = 0.0f;     // m; 0 = six cells
    float hysteresis = 1.2f;
    uint32_t entitiesPerFrame = 400;
    size_t memoryBudget = size_t{512} << 20;  // bytes of loaded cells (estimated)
};

// Where the cells come from: a cells folder (a game build, the project) or memory (the editor's
// play mode, with unsaved changes). load() runs on the worker thread.
class ICellSource {
public:
    virtual ~ICellSource() = default;
    virtual CellIndex index() const = 0;
    virtual nlohmann::json load(CellCoord c) const = 0;  // a scene; must be safe to call from another thread
};
std::shared_ptr<ICellSource> cellsFromFolder(const std::filesystem::path& folder);
std::shared_ptr<ICellSource> cellsFromMemory(std::shared_ptr<const CellSplit> cells, float cellSize);

enum class CellLevel : uint8_t { None = 0, Hlod = 1, Reduced = 2, Full = 3 };

class CellStreamer {
public:
    explicit CellStreamer(std::shared_ptr<ICellSource> source, StreamingSettings settings = {});
    ~CellStreamer();  // stops the worker; call unloadAll() first to remove the entities
    CellStreamer(const CellStreamer&) = delete;
    CellStreamer& operator=(const CellStreamer&) = delete;

    // Once per frame: what should be loaded around `center`, what arrived from the worker.
    void update(World& world, Vec3 center);
    void unloadAll(World& world);

    float cellSize() const { return index_.cellSize; }
    CellLevel levelOf(CellCoord c) const;
    // Every cell of the map and its level now (the debug overlay's map).
    template <class F>
    void forEachCell(F&& f) const {
        for (const auto& [c, cell] : cells_) f(c, cell.level, cell.pending);
    }

    struct Stats {
        uint32_t full = 0, reduced = 0, hlod = 0;  // loaded cells per level
        uint32_t pending = 0;                      // asked from the worker, not complete yet
        size_t entities = 0;                       // created by the streamer
        size_t bytes = 0;                          // estimated memory of the loaded cells
        float lastLoadMs = 0.0f;                   // reading + parsing of the last cell (worker)
        float averageLoadMs = 0.0f;
        uint64_t loads = 0, unloads = 0;
    };
    const Stats& stats() const { return stats_; }

private:
    struct Cell {
        CellLevel level = CellLevel::None;
        bool pending = false;
        std::vector<EntityId> entities;
        size_t bytes = 0;
        size_t knownBytes = 0;  // what it took when it was loaded last (0: never was)
        uint64_t hlod = 0;      // baked mesh (0: none)
    };
    struct Request {
        CellCoord cell;
        CellLevel level;
        uint64_t hlod;
        uint64_t generation;
    };
    struct Result {
        CellCoord cell;
        CellLevel level;
        uint64_t generation;
        std::vector<nlohmann::json> entities;  // to create
        size_t created = 0;                     // of them, so far (spread over frames)
        std::vector<EntityId> made;
        size_t bytes = 0;
        float ms = 0.0f;
    };

    CellLevel wanted(CellCoord c, const Cell& cell, Vec3 center) const;
    void request(CellCoord c, CellLevel level, uint64_t hlod, float distance);
    void unload(World& world, CellCoord c, Cell& cell);
    void readNearest();  // one piece of reads_: the nearest cell asked for

    std::shared_ptr<ICellSource> source_;
    StreamingSettings settings_;
    CellIndex index_;
    std::map<CellCoord, Cell> cells_;
    std::deque<Result> arrived_;  // main thread: results being created
    Stats stats_;

    // reading: one cell after another on the job system (Background)
    std::mutex mutex_;
    std::vector<std::pair<float, Request>> requests_;  // nearest first
    std::deque<Result> results_;
    std::map<CellCoord, uint64_t> generations_;  // the newest request per cell (older results are dropped)
    uint64_t nextGeneration_ = 1;
    SerialJobs reads_;  // (the last member: destroyed first, after the cell it is reading)
};

}  // namespace me
