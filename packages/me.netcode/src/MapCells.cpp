#include "me/maps/MapCells.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>

#include "me/assets/Scene.h"
#include "me/core/Json.h"
#include "me/world/ComponentRegistry.h"
#include "me/core/VirtualFiles.h"

namespace me {
namespace fs = std::filesystem;

namespace {

constexpr const char* kTransform = "MultiEngine.Transform";
// Client-side things of the whole map even though they have a position: the camera, UI, the listener.
constexpr const char* kAlwaysGlobal[] = {"MultiEngine.AlwaysRelevant", "MultiEngine.Camera", "MultiEngine.UiDocument", "MultiEngine.AudioListener"};

nlohmann::json emptyScene() { return {{"version", scene::kVersion}, {"entities", nlohmann::json::array()}}; }

bool parseCellFile(const fs::path& file, CellCoord& out) {
    if (file.extension() != ".cell" || file.filename() == kGlobalCellFile) return false;
    int x = 0, z = 0;
    char tail = 0;
    const std::string stem = file.stem().string();
    if (std::sscanf(stem.c_str(), "%d_%d%c", &x, &z, &tail) != 2) return false;
    out = {x, z};
    return true;
}

std::vector<CellCoord> cellFiles(const fs::path& folder) {
    std::vector<CellCoord> out;
    for (const vfs::Entry& entry : vfs::list(folder)) {  // loose, or in a game build's content package
        CellCoord c;
        if (!entry.directory && parseCellFile(folder / fs::path(entry.name), c)) out.push_back(c);
    }
    std::sort(out.begin(), out.end());
    return out;
}

CellIndex::Entry describe(CellCoord c, const nlohmann::json& scene) {
    CellIndex::Entry e;
    e.cell = c;
    bool first = true;
    if (auto it = scene.find("entities"); it != scene.end() && it->is_array())
        for (const auto& entity : *it) {
            ++e.entities;
            Vec3 p;
            if (!entityPosition(entity, p)) continue;
            if (first) e.boundsMin = e.boundsMax = p;
            e.boundsMin = {std::min(e.boundsMin.x, p.x), std::min(e.boundsMin.y, p.y), std::min(e.boundsMin.z, p.z)};
            e.boundsMax = {std::max(e.boundsMax.x, p.x), std::max(e.boundsMax.y, p.y), std::max(e.boundsMax.z, p.z)};
            first = false;
        }
    return e;
}

}  // namespace

const CellIndex::Entry* CellIndex::find(CellCoord c) const {
    for (const Entry& e : cells)
        if (e.cell == c) return &e;
    return nullptr;
}

bool CellIndex::read(const fs::path& folder, std::string* error) {
    nlohmann::json j;
    if (!scene::readJson(folder / kCellIndexFile, j, error)) return false;
    cells.clear();
    jsonRead(j, "cellSize", cellSize);
    if (!(cellSize > 0.0f)) cellSize = 256.0f;
    if (auto it = j.find("cells"); it != j.end() && it->is_array())
        for (const auto& c : *it) {
            Entry e;
            jsonRead(c, "x", e.cell.x);
            jsonRead(c, "z", e.cell.z);
            jsonRead(c, "entities", e.entities);
            if (auto m = c.find("min"); m != c.end()) e.boundsMin = jsonVec3(*m, Vec3{});
            if (auto m = c.find("max"); m != c.end()) e.boundsMax = jsonVec3(*m, Vec3{});
            std::string hlod;
            jsonRead(c, "hlod", hlod);
            e.hlod = hlod.empty() ? 0 : std::strtoull(hlod.c_str(), nullptr, 16);
            cells.push_back(e);
        }
    return true;
}

bool CellIndex::write(const fs::path& folder, std::string* error) const {
    nlohmann::json list = nlohmann::json::array();
    for (const Entry& e : cells) {
        nlohmann::json j{{"x", e.cell.x}, {"z", e.cell.z}, {"entities", e.entities}, {"min", jsonVec3(e.boundsMin)}, {"max", jsonVec3(e.boundsMax)}};
        if (e.hlod) {
            char hex[17];
            std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(e.hlod));
            j["hlod"] = hex;
        }
        list.push_back(std::move(j));
    }
    return scene::writeJson(folder / kCellIndexFile, {{"version", kVersion}, {"cellSize", cellSize}, {"cells", list}}, error);
}

std::string cellsFolderOf(const std::string& mapPath) {
    const size_t dot = mapPath.rfind('.');
    const size_t slash = mapPath.find_last_of("/\\");
    const bool hasExtension = dot != std::string::npos && (slash == std::string::npos || dot > slash);
    return (hasExtension ? mapPath.substr(0, dot) : mapPath) + ".cells";
}

std::string cellFileName(CellCoord c) { return std::to_string(c.x) + "_" + std::to_string(c.z) + ".cell"; }

CellCoord cellOf(Vec3 p, float cellSize) {
    const float size = cellSize > 0.0f ? cellSize : 256.0f;
    return {static_cast<int32_t>(std::floor(p.x / size)), static_cast<int32_t>(std::floor(p.z / size))};
}

Vec3 cellCenter(CellCoord c, float cellSize) {
    return {(static_cast<float>(c.x) + 0.5f) * cellSize, 0.0f, (static_cast<float>(c.z) + 0.5f) * cellSize};
}

bool entityPosition(const nlohmann::json& entity, Vec3& out) {
    if (!entity.is_object()) return false;
    auto comps = entity.find("components");
    if (comps == entity.end() || !comps->is_object()) return false;
    auto t = comps->find(kTransform);
    if (t == comps->end() || !t->is_object()) return false;
    auto p = t->find("position");
    out = p != t->end() ? jsonVec3(*p, Vec3{}) : Vec3{};
    return true;
}

bool isGlobalEntity(const nlohmann::json& entity, const ComponentRegistry* registry) {
    Vec3 p;
    if (!entityPosition(entity, p)) return true;
    const nlohmann::json& comps = entity["components"];
    for (const char* name : kAlwaysGlobal)
        if (comps.contains(name)) return true;
    if (registry)
        for (const auto& [name, value] : comps.items())
            if (const ComponentDesc* desc = registry->find(name); desc && desc->alwaysRelevant) return true;
    return false;
}

CellSplit splitIntoCells(const nlohmann::json& scene, float cellSize, const ComponentRegistry* registry) {
    CellSplit out;
    out.global = emptyScene();
    if (auto it = scene.find("folders"); it != scene.end()) out.global["folders"] = *it;  // the editor's Hierarchy folders
    auto entities = scene.find("entities");
    if (entities == scene.end() || !entities->is_array()) return out;
    for (const auto& entity : *entities) {
        Vec3 p;
        if (isGlobalEntity(entity, registry) || !entityPosition(entity, p)) {
            out.global["entities"].push_back(entity);
            continue;
        }
        nlohmann::json& cell = out.cells[cellOf(p, cellSize)];
        if (cell.is_null()) cell = emptyScene();
        cell["entities"].push_back(entity);
    }
    return out;
}

nlohmann::json loadCell(const fs::path& folder, CellCoord c, std::string* error) {
    nlohmann::json j;
    if (!vfs::isFile(folder / cellFileName(c))) return emptyScene();
    if (!scene::readJson(folder / cellFileName(c), j, error) || !j.is_object()) return emptyScene();
    return j;
}

nlohmann::json loadGlobalCell(const fs::path& folder, std::string* error) {
    nlohmann::json j;
    if (!vfs::isFile(folder / kGlobalCellFile)) return emptyScene();
    if (!scene::readJson(folder / kGlobalCellFile, j, error) || !j.is_object()) return emptyScene();
    return j;
}

nlohmann::json loadCells(const fs::path& folder, const CellRegion* region, std::vector<CellCoord>* loaded, std::vector<std::string>* warnings) {
    std::string error;
    nlohmann::json out = loadGlobalCell(folder, &error);
    if (!error.empty() && warnings) warnings->push_back(error);
    if (!out.contains("entities") || !out["entities"].is_array()) out["entities"] = nlohmann::json::array();
    for (CellCoord c : cellFiles(folder)) {
        if (region && !region->contains(c)) continue;
        error.clear();
        nlohmann::json cell = loadCell(folder, c, &error);
        if (!error.empty() && warnings) warnings->push_back(error);
        if (auto it = cell.find("entities"); it != cell.end() && it->is_array())
            for (auto& e : *it) out["entities"].push_back(std::move(e));
        if (loaded) loaded->push_back(c);
    }
    return out;
}

bool saveCells(const fs::path& folder, const CellSplit& split, float cellSize, const CellRegion* region, std::string* error, MovedEntities* moved) {
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (!scene::writeJson(folder / kGlobalCellFile, split.global, error)) return false;
    CellIndex index;
    index.read(folder);  // missing: a new one
    index.cellSize = cellSize;
    std::map<CellCoord, CellIndex::Entry> entries;
    for (const auto& e : index.cells) entries[e.cell] = e;
    auto isLoaded = [&](CellCoord c) { return !region || region->contains(c); };

    // Moved into cells that were not loaded: added to what is there, in place of what the last save added.
    std::map<CellCoord, nlohmann::json> contents;
    MovedEntities now;
    auto unloaded = [&](CellCoord c) -> nlohmann::json* {
        auto [it, first] = contents.try_emplace(c);
        if (!first) return &it->second;
        std::string problem;
        it->second = loadCell(folder, c, &problem);
        if (!problem.empty()) {
            if (error) *error = problem;
            return nullptr;
        }
        if (auto list = it->second.find("entities"); list == it->second.end() || !list->is_array()) it->second["entities"] = nlohmann::json::array();
        return &it->second;
    };
    if (moved)
        for (const auto& [c, entities] : *moved) {
            nlohmann::json* cell = unloaded(c);
            if (!cell) return false;
            nlohmann::json& list = (*cell)["entities"];
            for (const nlohmann::json& e : entities)
                if (auto it = std::find(list.begin(), list.end(), e); it != list.end()) list.erase(it);
        }
    for (const auto& [c, cellScene] : split.cells) {
        if (isLoaded(c)) {
            contents[c] = cellScene;
            continue;
        }
        nlohmann::json* cell = unloaded(c);
        if (!cell) return false;
        for (const auto& e : cellScene["entities"]) {
            (*cell)["entities"].push_back(e);
            now[c].push_back(e);
        }
    }
    for (const auto& [c, content] : contents) {
        if (!isLoaded(c) && content["entities"].empty()) {  // what was moved there is gone again, and there was nothing else
            fs::remove(folder / cellFileName(c), ec);
            entries.erase(c);
            continue;
        }
        if (!scene::writeJson(folder / cellFileName(c), content, error)) return false;
        const uint64_t hlod = entries.count(c) ? entries[c].hlod : 0;  // kept (rebuilt with Build HLODs)
        entries[c] = describe(c, content);
        entries[c].hlod = hlod;
    }
    // Loaded cells without entities now: their files go (last: what was in them is written elsewhere by now).
    for (CellCoord c : cellFiles(folder))
        if (isLoaded(c) && !split.cells.count(c)) {
            fs::remove(folder / cellFileName(c), ec);
            entries.erase(c);
        }
    if (moved) *moved = std::move(now);
    index.cells.clear();
    for (const auto& [c, e] : entries) index.cells.push_back(e);
    return index.write(folder, error);
}

}  // namespace me
