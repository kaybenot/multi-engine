// The project's maps in the editor: Project Settings > Maps, where the game starts, and the maps of
// play mode (me/maps/Maps.h).
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <cstring>

#include "EditorApp.h"
#include "EditorHelpers.h"
#include "me/assets/Mesh.h"
#include "me/assets/Scene.h"
#include "me/core/Hash.h"
#include "me/core/Json.h"
#include "me/core/Math.h"
#include "me/netcode/NetComponents.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/Builtins.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

const char* policyLabel(InstancingPolicy p) {
    switch (p) {
        case InstancingPolicy::Shared: return tr("Shared (one world for everybody)");
        case InstancingPolicy::Channels: return tr("Channels (a new copy when full)");
        case InstancingPolicy::PerParty: return tr("Per party");
        case InstancingPolicy::Personal: return tr("Personal (a copy per player)");
        case InstancingPolicy::Manual: return tr("Manual (opened by game code)");
    }
    return "";
}

// "Map", "Map 2", ...: a file name not used by another map.
std::string newMapName(const std::vector<MapDefinition>& maps, const std::string& base) {
    for (int i = 1;; ++i) {
        std::string name = i == 1 ? base : base + " " + std::to_string(i);
        if (std::none_of(maps.begin(), maps.end(), [&](const MapDefinition& m) { return m.name == name; })) return name;
    }
}

}  // namespace

const MapRegistry& EditorApp::projectMaps() {
    if (!mapsLoaded_) {
        std::vector<std::string> warnings;
        maps_.load(project_.settings, assets_, project_.startupScene, &warnings);
        for (const auto& w : warnings) logWarn("maps: {}", w);
        mapsLoaded_ = true;
    }
    return maps_;
}

std::string EditorApp::startupScenePath() {
    const MapDefinition* def = projectMaps().defaultMap();
    return def && !def->scenes.empty() ? def->scenes.front() : std::string();
}

void EditorApp::setStartupScene(const std::string& scene) {
    std::string error;
    if (!project_.settings.findSection(MapSettings::kSection)) {  // a project from before maps
        project_.startupScene = scene;
        if (!project_.save(&error)) logError("{}", error);
        invalidateMaps();
        mapsPage_.loaded = false;
        return;
    }
    std::vector<MapDefinition> maps = projectMaps().maps();
    const MapDefinition* def = projectMaps().defaultMap();
    if (!def) {  // no map yet: a new default one with this scene
        maps.push_back(MapDefinition::fromScene(newMapName(maps, "Main"), scene));
    } else {
        for (MapDefinition& m : maps)
            if (m.name == def->name) {
                m.scenes.erase(std::remove(m.scenes.begin(), m.scenes.end(), scene), m.scenes.end());
                m.scenes.insert(m.scenes.begin(), scene);
            }
    }
    const std::string defaultName = def ? def->name : maps.back().name;
    if (!saveMaps(maps, defaultName, &error)) logError("{}", error);
}

bool EditorApp::saveMaps(std::vector<MapDefinition>& maps, const std::string& defaultMap, std::string* error) {
    MapSettings settings;
    for (MapDefinition& m : maps) {
        fs::path file;
        if (const AssetInfo* info = m.id ? assets_.find(m.id) : nullptr) {
            file = info->path;
        } else {  // new (or made from the startup scene): Assets/Maps/<name>.map
            file = project_.assetsDir() / "Maps" / pathFromUtf8(m.name + MapDefinition::kExtension);
            std::error_code ec;
            fs::create_directories(file.parent_path(), ec);
        }
        if (!m.save(file, error)) return false;
        if (!m.id) m.id = assets_.ensure(file);
        if (const AssetInfo* info = assets_.find(m.id)) m.cells = cellsFolderOf(info->relative);  // streaming: next to the .map
        settings.maps.push_back(m.id);
        if (m.name == defaultMap) settings.defaultMap = m.id;
    }
    project_.settings.set(settings);
    saveProjectSettings();
    invalidateFolderListings();
    invalidateMaps();
    return true;
}

std::vector<PlayMap> EditorApp::playMaps(std::string& startMap) {
    std::vector<PlayMap> out;
    const std::string open = edit_.file().empty() ? std::string() : relativePath(edit_.file());
    const std::string openJson = edit_.save().dump();
    startMap.clear();
    for (const MapDefinition& m : projectMaps().maps()) {
        PlayMap pm;
        pm.map = m;
        pm.map.cells.clear();  // its cells are given as scenes below
        if (m.streaming.enabled && !m.cells.empty()) {  // its cells: the server loads them all, clients stream them
            const fs::path folder = project_.root / pathFromUtf8(m.cells);
            auto cells = std::make_shared<CellSplit>();
            const CellRegion* region = nullptr;
            if (edit_.editingCells() && open == m.cells) {  // being edited: unsaved changes included
                *cells = splitIntoCells(edit_.save(), m.streaming.cellSize, &edit_.registry());
                region = edit_.cellRegion();
                if (startMap.empty()) startMap = m.name;
            } else {
                cells->global = loadGlobalCell(folder);
            }
            CellIndex index;
            index.read(folder);
            for (const auto& cell : index.cells)  // from disk: the cells not being edited
                if (!(edit_.editingCells() && open == m.cells) || (region && !region->contains(cell.cell)))
                    cells->cells[cell.cell] = loadCell(folder, cell.cell);
            pm.cells = std::move(cells);
        }
        for (const std::string& scene : m.scenes) {
            if (scene == open) {  // what is being edited, unsaved changes included
                pm.scenesJson.push_back(openJson);
                if (startMap.empty()) startMap = m.name;
                continue;
            }
            nlohmann::json j;
            std::string error;
            if (scene::readJson(project_.root / pathFromUtf8(scene), j, &error)) pm.scenesJson.push_back(j.dump());
            else logWarn("map {}: {}", m.name, error);
        }
        out.push_back(std::move(pm));
    }
    if (startMap.empty()) {  // the open scene is in no map: it runs as a map of its own
        std::string name = edit_.file().empty() ? std::string("Untitled") : pathToUtf8(edit_.file().stem());
        while (std::any_of(out.begin(), out.end(), [&](const PlayMap& p) { return p.map.name == name; })) name += "*";
        PlayMap pm = PlayMap::fromScene(name, openJson);
        // where its file is (it still runs from the JSON above, unsaved changes included): files kept next to the
        // scene, like its navigation mesh, are found from it
        if (!edit_.file().empty()) pm.map.scenes.push_back(relativePath(edit_.file()));
        out.push_back(std::move(pm));
        startMap = name;
    }
    return out;
}

bool EditorApp::openCells(const MapDefinition& map, const CellRegion* region) {
    if (map.cells.empty()) return false;
    std::string error;
    if (!edit_.loadCells(project_.root / pathFromUtf8(map.cells), map.streaming.cellSize, region, &error)) {
        logError("{}", trf("Cannot open the cells: {}", error));
        return false;
    }
    selected_ = kInvalidEntity;
    mapsPage_.indexOf.clear();
    logInfo("{}", trf("Cells of {} opened: {} cells, {} entities", map.name, edit_.loadedCells().size(), edit_.world().entityCount()));
    forEachPackage("onEvent", [](EditorPackage& m) { m.onEvent(EditorEvent::SceneOpened); });
    return true;
}

bool EditorApp::addSceneToCells(const MapDefinition& map) {
    if (map.cells.empty() || edit_.editingCells()) return false;
    const fs::path folder = project_.root / pathFromUtf8(map.cells);
    CellSplit split = splitIntoCells(edit_.save(), map.streaming.cellSize, &edit_.registry());
    nlohmann::json global = loadGlobalCell(folder);  // added to what is there
    for (auto& e : split.global["entities"]) global["entities"].push_back(std::move(e));
    split.global = std::move(global);
    const CellRegion none{{1, 1}, {0, 0}};  // no cell counts as loaded: every entity is added to its cell
    std::string error;
    if (!saveCells(folder, split, map.streaming.cellSize, &none, &error)) {
        logError("{}", error);
        return false;
    }
    mapsPage_.indexOf.clear();
    logInfo("{}", trf("{} entities added to the cells of {}", edit_.world().entityCount(), map.name));
    return true;
}

bool EditorApp::buildHlods(const MapDefinition& map) {
    if (map.cells.empty()) return false;
    const fs::path folder = project_.root / pathFromUtf8(map.cells);
    CellIndex index;
    if (!index.read(folder)) {
        logWarn("{}", tr("The map has no cells yet."));
        return false;
    }
    const float step = std::max(index.cellSize / 64.0f, 0.25f);  // simplification: one vertex per grid step
    std::unordered_map<uint64_t, MeshData> meshes;
    auto meshOf = [&](uint64_t id) -> const MeshData* {
        auto it = meshes.find(id);
        if (it == meshes.end()) {
            MeshData m;
            if (!readMesh(assets_.importedPath(id, ".mesh"), m)) m = MeshData{};
            it = meshes.emplace(id, std::move(m)).first;
        }
        return it->second.vertices.empty() ? nullptr : &it->second;
    };
    size_t built = 0;
    for (CellIndex::Entry& entry : index.cells) {
        const nlohmann::json scene = loadCell(folder, entry.cell);
        const Vec3 center = cellCenter(entry.cell, index.cellSize);
        MeshData merged;
        for (const auto& e : scene["entities"]) {
            const nlohmann::json& comps = e["components"];
            if (!comps.contains(kStaticName) || !comps.contains(kModelName)) continue;  // only what never moves
            const nlohmann::json& model = comps[kModelName];
            const uint64_t meshId = model.contains("mesh") && model["mesh"].is_string() ? AssetDatabase::idFromString(model["mesh"].get<std::string>()) : 0;
            const MeshData* mesh = meshId ? meshOf(meshId) : nullptr;
            if (!mesh || mesh->skinned()) continue;
            const nlohmann::json t = comps.contains(kTransformName) ? comps[kTransformName] : nlohmann::json::object();
            const Vec3 pos = t.contains("position") ? jsonVec3(t["position"], Vec3{}) : Vec3{};
            const Vec3 scale = t.contains("scale") ? jsonVec3(t["scale"], Vec3{1, 1, 1}) : Vec3{1, 1, 1};
            float r[3][3];
            Quat q;
            if (t.contains("rotation") && t["rotation"].is_array() && t["rotation"].size() == 4)
                q = normalize(Quat{t["rotation"][0].get<float>(), t["rotation"][1].get<float>(), t["rotation"][2].get<float>(), t["rotation"][3].get<float>()});
            rotationMatrix(q, r);
            const uint32_t tint = model.contains("tint") && model["tint"].is_number() ? model["tint"].get<uint32_t>() : 0xFFFFFFFFu;
            const uint32_t base = static_cast<uint32_t>(merged.vertices.size());
            for (MeshVertex v : mesh->vertices) {
                const float p[3] = {v.position[0] * scale.x, v.position[1] * scale.y, v.position[2] * scale.z};
                for (int i = 0; i < 3; ++i) {
                    v.position[i] = r[i][0] * p[0] + r[i][1] * p[1] + r[i][2] * p[2];
                    const float n = r[i][0] * v.normal[0] + r[i][1] * v.normal[1] + r[i][2] * v.normal[2];
                    v.normal[i] = n;  // (normalized below; non-uniform scale ignored: far away)
                }
                v.position[0] += pos.x - center.x;
                v.position[1] += pos.y - center.y;
                v.position[2] += pos.z - center.z;
                uint32_t color = 0;
                for (int c = 0; c < 4; ++c)
                    color |= ((((v.color >> (c * 8)) & 255u) * ((tint >> (c * 8)) & 255u) / 255u) & 255u) << (c * 8);
                v.color = color;
                merged.vertices.push_back(v);
            }
            for (uint32_t i : mesh->indices) merged.indices.push_back(base + i);
        }
        if (merged.indices.empty()) {
            entry.hlod = 0;
            continue;
        }
        // Vertex clustering: every vertex moves to the average of its grid cell; collapsed triangles go.
        struct Cluster {
            double p[3] = {0, 0, 0};
            float n[3] = {0, 0, 0};
            uint32_t color = 0;
            float uv[2] = {0, 0};
            uint32_t count = 0;
            uint32_t index = 0;
        };
        std::unordered_map<uint64_t, Cluster> clusters;
        std::vector<uint64_t> keyOf(merged.vertices.size());
        for (size_t i = 0; i < merged.vertices.size(); ++i) {
            const MeshVertex& v = merged.vertices[i];
            auto q = [&](float x) { return static_cast<uint64_t>(static_cast<int64_t>(std::floor(x / step)) & 0x1FFFFF); };
            const uint64_t k = q(v.position[0]) | (q(v.position[1]) << 21) | (q(v.position[2]) << 42);
            keyOf[i] = k;
            Cluster& c = clusters[k];
            for (int a = 0; a < 3; ++a) {
                c.p[a] += v.position[a];
                c.n[a] += v.normal[a];
            }
            if (c.count++ == 0) {
                c.color = v.color;
                c.uv[0] = v.uv[0];
                c.uv[1] = v.uv[1];
            }
        }
        MeshData hlod;
        for (auto& [k, c] : clusters) {
            MeshVertex v{};
            for (int a = 0; a < 3; ++a) v.position[a] = static_cast<float>(c.p[a] / c.count);
            const float len = std::sqrt(c.n[0] * c.n[0] + c.n[1] * c.n[1] + c.n[2] * c.n[2]);
            for (int a = 0; a < 3; ++a) v.normal[a] = len > 1e-6f ? c.n[a] / len : (a == 1 ? 1.0f : 0.0f);
            v.color = c.color;
            v.uv[0] = c.uv[0];
            v.uv[1] = c.uv[1];
            c.index = static_cast<uint32_t>(hlod.vertices.size());
            hlod.vertices.push_back(v);
        }
        for (size_t t = 0; t + 2 < merged.indices.size(); t += 3) {
            const uint32_t a = clusters[keyOf[merged.indices[t]]].index, b = clusters[keyOf[merged.indices[t + 1]]].index,
                           c = clusters[keyOf[merged.indices[t + 2]]].index;
            if (a == b || b == c || a == c) continue;
            hlod.indices.insert(hlod.indices.end(), {a, b, c});
        }
        computeBounds(hlod);
        // A stable id per cell: rebuilding replaces the same file.
        const uint64_t id = fnv1a64(map.cells + "/" + cellFileName(entry.cell)) | 1;
        std::string error;
        if (!writeMesh(assets_.importedPath(id, ".mesh"), hlod, &error)) {
            logError("{}", error);
            return false;
        }
        entry.hlod = id;
        ++built;
        logInfo("{}", trf("HLOD {}: {} -> {} triangles", cellFileName(entry.cell), merged.indices.size() / 3, hlod.indices.size() / 3));
    }
    std::string error;
    if (!index.write(folder, &error)) {
        logError("{}", error);
        return false;
    }
    mapsPage_.indexOf.clear();
    logInfo("{}", trf("HLODs of {}: {} cells", map.name, built));
    return true;
}

void EditorApp::drawCellsSection(const MapDefinition& map) {
    if (map.cells.empty()) {
        ImGui::TextDisabled("%s", tr("Save the map first: its cells are kept next to its .map file."));
        return;
    }
    const fs::path folder = project_.root / pathFromUtf8(map.cells);
    if (mapsPage_.indexOf != map.name) {
        mapsPage_.index = CellIndex{};
        mapsPage_.index.read(folder);  // none yet: an empty map
        mapsPage_.indexOf = map.name;
    }
    const CellIndex& index = mapsPage_.index;
    const bool editingThis = edit_.editingCells() && relativePath(edit_.file()) == map.cells;
    ImGui::TextDisabled("%s", trf("{}  |  {} cells", map.cells, index.cells.size()).c_str());

    // The cell map: every cell with entities, the loaded ones highlighted; drag to choose a region.
    CellRegion bounds{{0, 0}, {0, 0}};
    for (size_t i = 0; i < index.cells.size(); ++i) {
        const CellCoord c = index.cells[i].cell;
        if (i == 0) bounds = {c, c};
        bounds.min = {std::min(bounds.min.x, c.x), std::min(bounds.min.z, c.z)};
        bounds.max = {std::max(bounds.max.x, c.x), std::max(bounds.max.z, c.z)};
    }
    bounds.min = {bounds.min.x - 1, bounds.min.z - 1};
    bounds.max = {bounds.max.x + 1, bounds.max.z + 1};
    const int columns = bounds.max.x - bounds.min.x + 1, rows = bounds.max.z - bounds.min.z + 1;
    const float side = std::clamp(ImGui::GetContentRegionAvail().x / static_cast<float>(std::max(columns, 1)), 6.0f, 28.0f);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("cellmap", ImVec2(side * static_cast<float>(columns), side * static_cast<float>(rows)));
    ImDrawList* d = ImGui::GetWindowDrawList();
    auto cellAt = [&](ImVec2 p) {  // +z goes up on the map, like the top view
        return CellCoord{bounds.min.x + static_cast<int32_t>((p.x - origin.x) / side), bounds.max.z - static_cast<int32_t>((p.y - origin.y) / side)};
    };
    auto rectOf = [&](CellCoord c) {
        const ImVec2 a(origin.x + static_cast<float>(c.x - bounds.min.x) * side, origin.y + static_cast<float>(bounds.max.z - c.z) * side);
        return std::pair<ImVec2, ImVec2>(a, ImVec2(a.x + side - 1, a.y + side - 1));
    };
    for (int x = bounds.min.x; x <= bounds.max.x; ++x)
        for (int z = bounds.min.z; z <= bounds.max.z; ++z) {
            const CellCoord c{x, z};
            const auto [a, b] = rectOf(c);
            const CellIndex::Entry* entry = index.find(c);
            const bool loaded = editingThis && std::find(edit_.loadedCells().begin(), edit_.loadedCells().end(), c) != edit_.loadedCells().end();
            // a cell with entities, one that is loaded for editing, an empty one; the region being worked on
            ImU32 color = entry ? ui::color(ui::Role::Good, 0.55f) : ui::color(ui::Role::LaneAlt);
            if (loaded) color = ui::color(ui::Role::Good);
            d->AddRectFilled(a, b, color);
            if (mapsPage_.region.contains(c)) d->AddRect(a, b, ui::color(ui::Role::Warn), 0.0f, 2.0f);
        }
    if (ImGui::IsItemHovered()) {
        const CellCoord c = cellAt(ImGui::GetIO().MousePos);
        const CellIndex::Entry* entry = index.find(c);
        ImGui::SetTooltip("%s", trf("Cell {}, {}: {} entities", c.x, c.z, entry ? entry->entities : 0u).c_str());
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            mapsPage_.dragging = true;
            mapsPage_.dragStart = c;
        }
    }
    if (mapsPage_.dragging) {
        const CellCoord c = cellAt(ImGui::GetIO().MousePos);
        mapsPage_.region = {{std::min(c.x, mapsPage_.dragStart.x), std::min(c.z, mapsPage_.dragStart.z)},
                            {std::max(c.x, mapsPage_.dragStart.x), std::max(c.z, mapsPage_.dragStart.z)}};
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) mapsPage_.dragging = false;
    }
    ImGui::TextDisabled("%s", tr("Drag over the map to choose a region. Light green: loaded in the Scene view."));
    int r[4] = {mapsPage_.region.min.x, mapsPage_.region.min.z, mapsPage_.region.max.x, mapsPage_.region.max.z};
    if (ImGui::InputInt4(tr("Region (x, z to x, z)"), r))
        mapsPage_.region = {{std::min(r[0], r[2]), std::min(r[1], r[3])}, {std::max(r[0], r[2]), std::max(r[1], r[3])}};

    ImGui::BeginDisabled(session_ != nullptr);
    if (ui::button(tr("Edit all cells"), ui::Icon::World)) runOrAskToSaveAll([this, map] { openCells(map, nullptr); });
    ImGui::SameLine();
    if (ui::button(tr("Edit the region"), ui::Icon::Grid)) {
        const CellRegion region = mapsPage_.region;
        runOrAskToSaveAll([this, map, region] { openCells(map, &region); });
    }
    if (ui::button(tr("Build HLODs"), ui::Icon::Model,
                   tr("For far away: every cell's static models merged into one simplified mesh (rebuild after changing the cells).")))
        buildHlods(map);
    ImGui::SameLine();
    ImGui::BeginDisabled(edit_.editingCells() || edit_.world().entityCount() == 0);
    if (ui::button(tr("Add the open scene to the cells"), ui::Icon::Plus,
                   tr("Every entity of the open scene goes into its cell (by position); the scene file stays as it is.")))
        addSceneToCells(map);
    ImGui::EndDisabled();
    ImGui::EndDisabled();
}

void EditorApp::drawMapsSettings() {
    if (!mapsPage_.loaded) {
        const MapRegistry& reg = projectMaps();
        mapsPage_.maps = reg.maps();
        mapsPage_.defaultMap = reg.defaultMap() ? reg.defaultMap()->name : std::string();
        if (mapsPage_.selected.empty() || !reg.find(mapsPage_.selected)) mapsPage_.selected = mapsPage_.defaultMap;
        mapsPage_.loaded = true;
        mapsPage_.dirty = false;
    }
    std::vector<MapDefinition>& maps = mapsPage_.maps;
    bool changed = false;
    ImGui::TextWrapped("%s", tr("A map is one or more scenes and how the server runs copies of it (instances). Players start in the default map; game code moves them to others."));
    if (projectMaps().migrated())
        ui::helpBox(tr("This project has a startup scene but no maps yet: it runs as the map \"Main\" made from that scene. Changing anything here saves it as Assets/Maps/Main.map."));
    ImGui::Spacing();

    // --- the list
    if (ImGui::BeginChild("maps", ImVec2(200, 0), ImGuiChildFlags_Borders)) {
        for (const MapDefinition& m : maps) {
            const std::string label = m.name == mapsPage_.defaultMap ? m.name + "  " + tr("(default)") : m.name;
            if (ImGui::Selectable(label.c_str(), m.name == mapsPage_.selected)) mapsPage_.selected = m.name;
        }
        if (maps.empty()) ImGui::TextDisabled("%s", tr("No maps."));
        ImGui::Spacing();
        if (ui::button(tr("New map"), ui::Icon::Plus, tr("A new map with the open scene"), false, -1)) {
            MapDefinition m;
            m.name = newMapName(maps, edit_.file().empty() ? std::string("Map") : pathToUtf8(edit_.file().stem()));
            if (!edit_.file().empty()) m.scenes.push_back(relativePath(edit_.file()));
            if (maps.empty()) mapsPage_.defaultMap = m.name;
            mapsPage_.selected = m.name;
            maps.push_back(std::move(m));
            changed = true;
        }
        // .map files in Assets that are not maps of the project yet
        for (const AssetInfo* info : assets_.all()) {
            if (info->type != AssetType::Map || std::any_of(maps.begin(), maps.end(), [&](const MapDefinition& m) { return m.id == info->id; })) continue;
            const std::string label = trf("+ {}", pathToUtf8(info->path.stem()));
            if (ui::smallButton(label.c_str())) {
                MapDefinition m;
                std::string error;
                if (m.load(info->path, &error)) {
                    m.id = info->id;
                    mapsPage_.selected = m.name;
                    maps.push_back(std::move(m));
                    changed = true;
                } else {
                    logError("{}", error);
                }
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Add this .map file to the project's maps"));
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();

    // --- the selected map
    ImGui::BeginChild("map");
    auto selected = std::find_if(maps.begin(), maps.end(), [&](const MapDefinition& m) { return m.name == mapsPage_.selected; });
    if (selected == maps.end()) {
        ui::emptyState(tr("No map selected"), tr("Create a map or pick one on the left."), ui::Icon::World);
    } else {
        MapDefinition& m = *selected;
        ImGui::TextUnformatted(m.name.c_str());
        if (const AssetInfo* info = m.id ? assets_.find(m.id) : nullptr) ImGui::TextDisabled("%s", info->relative.c_str());
        else ImGui::TextDisabled("%s", trf("Assets/Maps/{}.map (not saved yet)", m.name).c_str());
        bool isDefault = m.name == mapsPage_.defaultMap;
        if (ImGui::Checkbox(tr("Players start here (default map)"), &isDefault) && isDefault) {
            mapsPage_.defaultMap = m.name;
            changed = true;
        }

        ImGui::SeparatorText(tr("Scenes"));
        for (size_t i = 0; i < m.scenes.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (ui::iconButton("remove", ui::Icon::Minus, tr("Remove from the map"))) {
                m.scenes.erase(m.scenes.begin() + static_cast<std::ptrdiff_t>(i));
                changed = true;
                ImGui::PopID();
                break;
            }
            ImGui::SameLine();
            ImGui::TextUnformatted(m.scenes[i].c_str());
            ImGui::PopID();
        }
        const std::string open = edit_.file().empty() || edit_.editingCells() ? std::string() : relativePath(edit_.file());
        ImGui::BeginDisabled(open.empty() || std::find(m.scenes.begin(), m.scenes.end(), open) != m.scenes.end());
        if (ui::button(tr("Add the open scene"), ui::Icon::Scene)) {
            m.scenes.push_back(open);
            changed = true;
        }
        ImGui::EndDisabled();

        ImGui::SeparatorText(tr("Instances"));
        if (ImGui::BeginCombo(tr("Policy"), policyLabel(m.policy))) {
            for (InstancingPolicy p : {InstancingPolicy::Shared, InstancingPolicy::Channels, InstancingPolicy::PerParty,
                                       InstancingPolicy::Personal, InstancingPolicy::Manual})
                if (ImGui::Selectable(policyLabel(p), p == m.policy)) {
                    m.policy = p;
                    changed = true;
                }
            ImGui::EndCombo();
        }
        int maxPlayers = static_cast<int>(m.maxPlayers);
        if (ImGui::DragInt(tr("Max players per instance"), &maxPlayers, 1.0f, 0, 100000)) {
            m.maxPlayers = static_cast<uint32_t>(std::max(0, maxPlayers));
            changed = true;
        }
        ImGui::TextDisabled("%s", m.maxPlayers == 0 ? (m.policy == InstancingPolicy::Channels ? tr("0: 100 per channel") : tr("0: no limit")) : "");
        changed |= ImGui::Checkbox(tr("Persistent (never closed when empty)"), &m.persistent);
        ImGui::BeginDisabled(m.persistent);
        changed |= ui::sliderFloat(tr("Close when empty for"), &m.emptyLifetime, 0.0f, 3600.0f, "%.0f s", 0.0f, 7.0f * 24 * 3600, 1.0f);
        ImGui::EndDisabled();

        ImGui::SeparatorText(tr("Spawn points"));
        for (size_t i = 0; i < m.spawnPoints.size(); ++i) {
            SpawnPoint& p = m.spawnPoints[i];
            ImGui::PushID(static_cast<int>(1000 + i));
            if (ui::iconButton("remove", ui::Icon::Minus, tr("Remove the spawn point"))) {
                m.spawnPoints.erase(m.spawnPoints.begin() + static_cast<std::ptrdiff_t>(i));
                changed = true;
                ImGui::PopID();
                break;
            }
            ImGui::SameLine();
            char name[64] = {};
            std::strncpy(name, p.name.c_str(), sizeof(name) - 1);
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
            if (ImGui::InputText("##name", name, sizeof(name))) {
                p.name = name;
                changed = true;
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
            changed |= ImGui::DragFloat3("##position", &p.position.x, 0.1f);
            ImGui::PopID();
        }
        if (ui::button(tr("Add a spawn point at the view's center"), ui::Icon::Plus)) {
            m.spawnPoints.push_back({m.spawnPoints.empty() ? std::string("Start") : trf("Spawn {}", m.spawnPoints.size() + 1), placementPoint(), 0.0f});
            changed = true;
        }

        ImGui::SeparatorText(tr("Open world"));
        changed |= ImGui::Checkbox(tr("Streaming (the map is split into cells)"), &m.streaming.enabled);
        ImGui::BeginDisabled(!m.streaming.enabled);
        changed |= ui::sliderFloat(tr("Cell size"), &m.streaming.cellSize, 64.0f, 1024.0f, "%.0f m", 16.0f, 4096.0f, 1.0f);
        ImGui::EndDisabled();
        if (m.streaming.enabled) drawCellsSection(m);

        ImGui::Spacing();
        if (ui::button(tr("Remove from the project's maps"), ui::Icon::Close, tr("The .map file stays in Assets"))) {
            if (mapsPage_.defaultMap == m.name) mapsPage_.defaultMap.clear();
            maps.erase(selected);
            if (mapsPage_.defaultMap.empty() && !maps.empty()) mapsPage_.defaultMap = maps.front().name;
            mapsPage_.selected = mapsPage_.defaultMap;
            changed = true;
        }
    }
    ImGui::EndChild();

    // written when the edit is finished (not every frame of a drag)
    if (changed) mapsPage_.dirty = true;
    if (mapsPage_.dirty && !ImGui::IsAnyItemActive()) {
        mapsPage_.dirty = false;
        std::string error;
        if (!saveMaps(maps, mapsPage_.defaultMap, &error)) logError("{}", error);  // the settings too
    }
}

}  // namespace me::editor
