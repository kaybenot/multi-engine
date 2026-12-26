#include "me/maps/Maps.h"
#include "me/maps/MapFiles.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <unordered_set>

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/maps/MapCells.h"
#include "me/core/Json.h"
#include "me/runtime/ProjectSettings.h"
#include "me/core/VirtualFiles.h"

namespace me {
namespace fs = std::filesystem;

namespace {
constexpr const char* kPolicyNames[] = {"Shared", "Channels", "PerParty", "Personal", "Manual"};

fs::path utf8Path(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }
}  // namespace

const char* instancingPolicyName(InstancingPolicy policy) {
    const auto i = static_cast<size_t>(policy);
    return i < std::size(kPolicyNames) ? kPolicyNames[i] : "Shared";
}

bool instancingPolicyFromName(std::string_view name, InstancingPolicy& out) {
    for (size_t i = 0; i < std::size(kPolicyNames); ++i)
        if (name == kPolicyNames[i]) {
            out = static_cast<InstancingPolicy>(i);
            return true;
        }
    return false;
}

// ---------------------------------------------------------------- MapDefinition

MapDefinition MapDefinition::fromScene(std::string name, std::string scene) {
    MapDefinition m;
    m.name = std::move(name);
    m.scenes.push_back(std::move(scene));
    return m;
}

uint32_t MapDefinition::playerLimit() const {
    if (maxPlayers > 0) return maxPlayers;
    return policy == InstancingPolicy::Channels ? 100u : 0u;
}

const SpawnPoint* MapDefinition::spawnPoint(std::string_view pointName) const {
    if (spawnPoints.empty()) return nullptr;
    if (pointName.empty()) return &spawnPoints.front();
    for (const SpawnPoint& p : spawnPoints)
        if (p.name == pointName) return &p;
    return nullptr;
}

nlohmann::json MapDefinition::toJson() const {
    nlohmann::json points = nlohmann::json::array();
    for (const SpawnPoint& p : spawnPoints) points.push_back({{"name", p.name}, {"position", jsonVec3(p.position)}, {"yaw", p.yaw}});
    nlohmann::json j =
           {{"version", kVersion},
            {"scenes", scenes},
            {"instancing",
             {{"policy", instancingPolicyName(policy)}, {"maxPlayers", maxPlayers}, {"emptyLifetime", emptyLifetime}, {"persistent", persistent}}},
            {"spawnPoints", points},
            {"streaming", {{"enabled", streaming.enabled}, {"cellSize", streaming.cellSize}}}};
    if (loadingScreen) j["loadingScreen"] = AssetDatabase::idToString(loadingScreen);
    return j;
}

bool MapDefinition::fromJson(const nlohmann::json& j, std::string* error) {
    if (!j.is_object()) {
        if (error) *error = "a map file is a JSON object";
        return false;
    }
    scenes.clear();
    if (auto it = j.find("scenes"); it != j.end() && it->is_array())
        for (const auto& s : *it)
            if (s.is_string() && !s.get<std::string>().empty()) scenes.push_back(s.get<std::string>());
    if (auto it = j.find("instancing"); it != j.end() && it->is_object()) {
        std::string policyText = instancingPolicyName(policy);
        jsonRead(*it, "policy", policyText);
        instancingPolicyFromName(policyText, policy);
        jsonRead(*it, "maxPlayers", maxPlayers);
        jsonRead(*it, "emptyLifetime", emptyLifetime);
        jsonRead(*it, "persistent", persistent);
    }
    if (!std::isfinite(emptyLifetime)) emptyLifetime = 300.0f;
    emptyLifetime = std::max(0.0f, emptyLifetime);
    spawnPoints.clear();
    if (auto it = j.find("spawnPoints"); it != j.end() && it->is_array())
        for (const auto& p : *it) {
            if (!p.is_object()) continue;
            SpawnPoint point;
            jsonRead(p, "name", point.name);
            if (auto pos = p.find("position"); pos != p.end()) point.position = jsonVec3(*pos, Vec3{});
            jsonRead(p, "yaw", point.yaw);
            spawnPoints.push_back(std::move(point));
        }
    std::string screen;
    jsonRead(j, "loadingScreen", screen);
    loadingScreen = screen.empty() ? 0 : AssetDatabase::idFromString(screen);
    if (auto it = j.find("streaming"); it != j.end() && it->is_object()) {
        jsonRead(*it, "enabled", streaming.enabled);
        jsonRead(*it, "cellSize", streaming.cellSize);
    }
    if (!std::isfinite(streaming.cellSize)) streaming.cellSize = 256.0f;
    streaming.cellSize = std::max(1.0f, streaming.cellSize);
    return true;
}

bool MapDefinition::load(const fs::path& file, std::string* error) {
    nlohmann::json j;
    if (!scene::readJson(file, j, error)) return false;
    if (!fromJson(j, error)) {
        if (error) *error = file.filename().string() + ": " + *error;
        return false;
    }
    const std::u8string stem = file.stem().u8string();
    name.assign(stem.begin(), stem.end());
    return true;
}

bool MapDefinition::save(const fs::path& file, std::string* error) const { return scene::writeJson(file, toJson(), error); }

// ---------------------------------------------------------------- MapSettings

void MapSettings::read(const nlohmann::json& j) {
    maps.clear();
    if (auto it = j.find("maps"); it != j.end() && it->is_array())
        for (const auto& m : *it)
            if (m.is_string())
                if (const AssetId id = AssetDatabase::idFromString(m.get<std::string>()); id && std::find(maps.begin(), maps.end(), id) == maps.end())
                    maps.push_back(id);
    std::string def;
    jsonRead(j, "defaultMap", def);
    defaultMap = def.empty() ? 0 : AssetDatabase::idFromString(def);
}

nlohmann::json MapSettings::write() const {
    nlohmann::json list = nlohmann::json::array();
    for (AssetId id : maps) list.push_back(AssetDatabase::idToString(id));
    return {{"maps", list}, {"defaultMap", defaultMap ? AssetDatabase::idToString(defaultMap) : std::string()}};
}

// ---------------------------------------------------------------- MapRegistry

void MapRegistry::load(const ProjectSettings& settings, const AssetDatabase& assets, const std::string& startupScene,
                       std::vector<std::string>* warnings) {
    maps_.clear();
    default_.clear();
    migrated_ = false;
    if (!settings.findSection(MapSettings::kSection)) {
        // A project from before maps: its startup scene becomes the default map (nothing is written).
        if (!startupScene.empty()) {
            add(MapDefinition::fromScene("Main", startupScene));
            migrated_ = true;
        }
        return;
    }
    const MapSettings& s = settings.get<MapSettings>();
    for (AssetId id : s.maps) {
        const AssetInfo* info = assets.find(id);
        if (!info) {
            if (warnings) warnings->push_back("map " + AssetDatabase::idToString(id) + " is missing (Project Settings > Maps)");
            continue;
        }
        MapDefinition map;
        std::string error;
        if (!map.load(info->path, &error)) {
            if (warnings) warnings->push_back(error);
            continue;
        }
        map.id = id;
        map.cells = cellsFolderOf(info->relative);
        if (find(map.name)) {
            if (warnings) warnings->push_back("two maps are called " + map.name + ": " + info->relative + " is left out");
            continue;
        }
        maps_.push_back(std::move(map));
    }
    if (const MapDefinition* def = findById(s.defaultMap)) default_ = def->name;
}

void MapRegistry::add(MapDefinition map) {
    for (MapDefinition& m : maps_)
        if (m.name == map.name) {
            m = std::move(map);
            return;
        }
    maps_.push_back(std::move(map));
}

bool MapRegistry::setDefault(std::string_view name) {
    if (!find(name)) return false;
    default_ = std::string(name);
    return true;
}

const MapDefinition* MapRegistry::find(std::string_view name) const {
    for (const MapDefinition& m : maps_)
        if (m.name == name) return &m;
    return nullptr;
}

namespace {
IMapFiles* g_mapFiles = nullptr;
}

IMapFiles* mapFiles() { return g_mapFiles; }
void setMapFiles(IMapFiles* files) { g_mapFiles = files; }

const MapDefinition* MapRegistry::findById(AssetId id) const {
    if (!id) return nullptr;
    for (const MapDefinition& m : maps_)
        if (m.id == id) return &m;
    return nullptr;
}

const MapDefinition* MapRegistry::defaultMap() const {
    if (const MapDefinition* m = find(default_)) return m;
    return maps_.empty() ? nullptr : &maps_.front();
}

std::vector<nlohmann::json> loadMapScenes(const MapDefinition& map, const fs::path& root, std::vector<std::string>* warnings, bool cells) {
    std::vector<nlohmann::json> out;
    for (const std::string& scene : map.scenes) {
        nlohmann::json j;
        std::string error;
        if (scene::readJson(root / utf8Path(scene), j, &error)) out.push_back(std::move(j));
        else if (warnings) warnings->push_back("map " + map.name + ": " + error);
    }
    if (map.streaming.enabled && !map.cells.empty()) {
        if (cells) out.push_back(loadCells(root / utf8Path(map.cells), nullptr, nullptr, warnings));  // the server: every cell
        else out.push_back(loadGlobalCell(root / utf8Path(map.cells)));                                // a client streams the rest
    }
    return out;
}

namespace {

// Every string in the JSON that is an asset id (16 hex digits) the database knows.
void collectIds(const nlohmann::json& j, const AssetDatabase& assets, std::vector<AssetId>& out) {
    if (j.is_string()) {
        const std::string& text = j.get_ref<const std::string&>();
        if (text.size() != 16) return;
        if (const AssetId id = AssetDatabase::idFromString(text); id && assets.find(id)) out.push_back(id);
    } else if (j.is_array() || j.is_object()) {
        for (const nlohmann::json& v : j) collectIds(v, assets, out);
    }
}

}  // namespace

namespace {

// The assets of `types` among `found`, following the prefabs (their files add to `found`).
std::vector<AssetId> followReferences(std::vector<AssetId>& found, const AssetDatabase& assets, std::initializer_list<AssetType> types) {
    std::vector<AssetId> result;
    std::unordered_set<AssetId> seen;
    for (size_t i = 0; i < found.size(); ++i) {  // grows while prefabs are followed
        const AssetId id = found[i];
        if (!seen.insert(id).second) continue;
        const AssetInfo* info = assets.find(id);
        if (!info) continue;
        if (info->type == AssetType::Prefab || info->type == AssetType::Vegetation) {  // (what grows: its models and materials)
            vfs::IStream in(info->path);
            const nlohmann::json prefab = nlohmann::json::parse(in, nullptr, false);
            if (!prefab.is_discarded()) collectIds(prefab, assets, found);
        }
        if (types.size() == 0 || std::find(types.begin(), types.end(), info->type) != types.end()) result.push_back(id);
    }
    return result;
}

}  // namespace

std::vector<AssetId> mapAssetReferences(const MapDefinition& map, const fs::path& root, const AssetDatabase& assets,
                                        std::initializer_list<AssetType> types) {
    std::vector<AssetId> found;
    for (const nlohmann::json& scene : loadMapScenes(map, root, nullptr, true)) collectIds(scene, assets, found);
    return followReferences(found, assets, types);
}

std::vector<AssetId> prefabAssetReferences(const std::vector<AssetId>& prefabs, const AssetDatabase& assets, std::initializer_list<AssetType> types) {
    std::vector<AssetId> found;
    for (const AssetId id : prefabs)
        if (const AssetInfo* info = assets.find(id); info && info->type == AssetType::Prefab) found.push_back(id);
    return followReferences(found, assets, types);
}

}  // namespace me
