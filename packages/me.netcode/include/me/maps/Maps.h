#pragma once
// Maps: what a server runs. A map is one or more scenes plus how the server runs copies of it
// (instances: one shared world, channels, a copy per party or per player, ...), where players
// appear in it and whether it streams (open world). One file per map in the project's Assets
// (Assets/Maps/Dungeon_Crypt.map, an asset with an id like any other); Project Settings > Maps
// (ProjectSettings/Maps.json) lists the project's maps and the default one, where players start.
//
//   { "version": 1,
//     "scenes": ["Assets/Scenes/Crypt.scene"],
//     "instancing": { "policy": "PerParty", "maxPlayers": 5, "emptyLifetime": 300, "persistent": false },
//     "spawnPoints": [ { "name": "Entrance", "position": [0, 0, 0], "yaw": 0 } ],
//     "streaming": { "enabled": false, "cellSize": 256 } }
//
// A map is called by its file name ("Dungeon_Crypt"): in game code, logs and tools.
//
// Projects from before maps have a startup scene instead: they get a default map "Main" made from
// it, in memory only (nothing is written until the maps are saved from the editor).
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/core/Types.h"

namespace me {

class World;

struct ProjectSettings;

// How a server runs copies (instances) of a map.
enum class InstancingPolicy : uint8_t {
    Shared,    // one instance for everybody
    Channels,  // a new instance (channel) whenever the open ones are full (maxPlayers)
    PerParty,  // one instance per party (game code says which party a player is in)
    Personal,  // one instance per player
    Manual,    // only the instances game code or the editor creates
};
const char* instancingPolicyName(InstancingPolicy policy);  // "Shared", "Channels", ...
bool instancingPolicyFromName(std::string_view name, InstancingPolicy& out);

struct SpawnPoint {
    std::string name;
    Vec3 position;
    float yaw = 0.0f;  // radians
};

struct MapStreaming {
    bool enabled = false;    // an open world: clients load the map's cells around the camera
    float cellSize = 256.0f;  // m
};

struct MapDefinition {
    static constexpr int kVersion = 1;
    static constexpr const char* kExtension = ".map";

    std::string name;  // the file's name without .map; set by load()
    AssetId id = 0;    // the .map asset; 0 = made in memory (a startup scene, --scene, the editor's open scene)
    std::vector<std::string> scenes;  // relative to the project / Content ("Assets/Scenes/Crypt.scene"), loaded in order
    InstancingPolicy policy = InstancingPolicy::Shared;
    uint32_t maxPlayers = 0;      // per instance; 0 = no limit (Channels: 100)
    float emptyLifetime = 300.0f;  // s an instance without players stays open
    bool persistent = true;        // never closed when empty
    std::vector<SpawnPoint> spawnPoints;
    MapStreaming streaming;
    // The UI document (.meui) players see while this map loads; 0: Project Settings > Player > Loading screen.
    AssetId loadingScreen = 0;
    // Streaming maps: the folder of the map's cells ("Assets/Maps/Overworld.cells", MapCells.h), next
    // to the .map file. Not saved: set by MapRegistry::load (and by whoever makes a map in memory).
    std::string cells;

    // A map of one scene that everybody shares (what a startup scene was).
    static MapDefinition fromScene(std::string name, std::string scene);
    // The player limit that applies (Channels without a limit: 100).
    uint32_t playerLimit() const;
    const SpawnPoint* spawnPoint(std::string_view name) const;  // empty name: the first one

    nlohmann::json toJson() const;
    // Missing keys keep the defaults; values are clamped. False only for something that is not a map.
    bool fromJson(const nlohmann::json& j, std::string* error = nullptr);
    bool load(const std::filesystem::path& file, std::string* error = nullptr);  // also sets name
    bool save(const std::filesystem::path& file, std::string* error = nullptr) const;
};

// Project Settings > Maps (ProjectSettings/Maps.json).
struct MapSettings {
    static constexpr const char* kSection = "Maps";
    std::vector<AssetId> maps;  // the project's .map assets
    AssetId defaultMap = 0;     // where players start (0: the first map)

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

// The maps of a project or a game build, read from their files.
class MapRegistry {
public:
    // The maps of Project Settings > Maps, read through `assets` (the project, or a build's
    // Content). Without that section (projects from before maps), a default map "Main" is made
    // from `startupScene`, in memory only. Maps that cannot be read are reported in `warnings`.
    void load(const ProjectSettings& settings, const AssetDatabase& assets, const std::string& startupScene,
              std::vector<std::string>* warnings = nullptr);
    // True when the maps came from a startup scene (nothing is saved yet).
    bool migrated() const { return migrated_; }

    // Adds or replaces (same name) a map: --scene of a server, the editor's play mode.
    void add(MapDefinition map);
    bool setDefault(std::string_view name);  // false: no such map

    const std::vector<MapDefinition>& maps() const { return maps_; }
    const MapDefinition* find(std::string_view name) const;
    const MapDefinition* findById(AssetId id) const;
    const MapDefinition* defaultMap() const;  // null without maps
    bool empty() const { return maps_.empty(); }

private:
    std::vector<MapDefinition> maps_;
    std::string default_;
    bool migrated_ = false;
};

// Reads the scenes of a map (JSON, see me/assets/Scene.h) from `root` (a project or a build's
// Content folder): its scenes, then for a streaming map the global part and every cell of its cells
// folder (what a server loads). Scenes that cannot be read are skipped with an error in `warnings`.
// cells: false for clients of a streaming map: only the cells' global part (the rest is streamed).
std::vector<nlohmann::json> loadMapScenes(const MapDefinition& map, const std::filesystem::path& root,
                                          std::vector<std::string>* warnings = nullptr, bool cells = true);

// The assets of the given types that a map's scenes and cells refer to, following the prefabs they
// place (once each; no types: every asset). The shader warm-up asks for materials, shader graphs and visual effects
// (docs/design/pipeline-cache.md). Ids the database does not know are skipped.
std::vector<AssetId> mapAssetReferences(const MapDefinition& map, const std::filesystem::path& root, const AssetDatabase& assets,
                                        std::initializer_list<AssetType> types);
// The same for prefabs (and the prefabs they place): what the game spawns from code (recorded in Play,
// docs/design/pipeline-cache.md). The prefabs themselves are in the result when Prefab is one of `types`.
std::vector<AssetId> prefabAssetReferences(const std::vector<AssetId>& prefabs, const AssetDatabase& assets, std::initializer_list<AssetType> types);

// The name of the map whose instance runs `world` ("" when no map instance of this process owns it).
// Thread-safe: the editor's Play mode asks it from the server's threads (scene::setPrefabSpawnObserver).
std::string mapOfWorld(const World& world);

}  // namespace me
