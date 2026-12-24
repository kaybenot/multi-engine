#pragma once
// The cells of a streaming map (an open world, World Partition): the map's entities split into a
// square grid on the XZ plane, one file per cell, so a client loads only the cells around its
// camera and the editor only the region being worked on.
//
//   Assets/Maps/Overworld.map
//   Assets/Maps/Overworld.cells/
//     index.json        {"version": 1, "cellSize": 256, "cells": [{"x": 0, "z": -1, "entities": 120, "min": [...], "max": [...]}]}
//     global.cell       entities that belong to the whole map: no position, terrain, sun, water, AlwaysRelevant
//     0_-1.cell         the entities whose position is in cell (0, -1): x in [0, 256), z in [-256, 0)
//
// Every .cell file is a scene (me/assets/Scene.h): static and dynamic entities together, told apart
// by the Static marker. The cells folder holds data of the map, not assets (no .meta files).
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/core/Types.h"

namespace me {

class ComponentRegistry;

struct CellCoord {
    int32_t x = 0;
    int32_t z = 0;
    bool operator==(const CellCoord&) const = default;
    bool operator<(const CellCoord& o) const { return x != o.x ? x < o.x : z < o.z; }
};

// A rectangle of cells, both corners included.
struct CellRegion {
    CellCoord min, max;
    bool contains(CellCoord c) const { return c.x >= min.x && c.x <= max.x && c.z >= min.z && c.z <= max.z; }
};

struct CellIndex {
    static constexpr int kVersion = 1;
    struct Entry {
        CellCoord cell;
        uint32_t entities = 0;
        Vec3 boundsMin, boundsMax;  // of the entities' positions
        uint64_t hlod = 0;          // the cell's HLOD mesh (Library/Imported/<id>.mesh, centered on the cell), 0 = none
    };
    float cellSize = 256.0f;
    std::vector<Entry> cells;

    const Entry* find(CellCoord c) const;
    bool read(const std::filesystem::path& folder, std::string* error = nullptr);
    bool write(const std::filesystem::path& folder, std::string* error = nullptr) const;
};

inline constexpr const char* kGlobalCellFile = "global.cell";
inline constexpr const char* kCellIndexFile = "index.json";

// Assets/Maps/Overworld.map -> Assets/Maps/Overworld.cells
std::string cellsFolderOf(const std::string& mapPath);
std::string cellFileName(CellCoord c);  // "-2_5.cell"
CellCoord cellOf(Vec3 position, float cellSize);
Vec3 cellCenter(CellCoord c, float cellSize);  // y = 0

// Whether a scene entity belongs to the whole map instead of one cell: no Transform, the
// AlwaysRelevant marker, or a component the registry marks always relevant (terrain, the sun,
// water). Without a registry only the first two count.
bool isGlobalEntity(const nlohmann::json& entity, const ComponentRegistry* registry);
// The position of a scene entity (its Transform), false if it has none.
bool entityPosition(const nlohmann::json& entity, Vec3& out);

// A scene split by cell.
struct CellSplit {
    nlohmann::json global;                      // a scene: the entities of the whole map (+ editor folders)
    std::map<CellCoord, nlohmann::json> cells;  // scenes: one per cell with entities
};
CellSplit splitIntoCells(const nlohmann::json& scene, float cellSize, const ComponentRegistry* registry);

// Reads the global part and the cells of a cells folder into one scene: every cell, or only those
// in `region`. loaded: the cells that were read. Unreadable cells are reported in warnings.
nlohmann::json loadCells(const std::filesystem::path& folder, const CellRegion* region = nullptr, std::vector<CellCoord>* loaded = nullptr,
                         std::vector<std::string>* warnings = nullptr);
// The scenes of one cell / of the global part (empty when the file is missing).
nlohmann::json loadCell(const std::filesystem::path& folder, CellCoord c, std::string* error = nullptr);
nlohmann::json loadGlobalCell(const std::filesystem::path& folder, std::string* error = nullptr);

// Writes a split scene: the global part, every cell in `loaded` (rewritten, or deleted when it has no
// entities left; region == null: every cell of the folder counts as loaded), entities that moved into
// cells that were not loaded are added to those files. Then index.json. A cell that is there and cannot be read is never
// overwritten: the save fails.
// moved: what the last save of the same open scene added to cells that were not loaded; its entities are taken out of
// their files again before today's are added (they are still in the scene, so every save would add them once more).
using MovedEntities = std::map<CellCoord, std::vector<nlohmann::json>>;
bool saveCells(const std::filesystem::path& folder, const CellSplit& split, float cellSize, const CellRegion* region,
               std::string* error = nullptr, MovedEntities* moved = nullptr);

}  // namespace me
