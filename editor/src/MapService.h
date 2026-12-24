#pragma once
// The project's maps in the editor (me/maps/Maps.h; ProjectMaps.cpp): where the game starts, what play mode gets, saving
// changed maps, and the cells of streaming maps (editing them, adding a scene, HLODs). The Maps page and window are
// MapsPanel.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "me/maps/Maps.h"

namespace me {
class AssetDatabase;
struct CellRegion;
struct PlayMap;
struct Project;
}  // namespace me

namespace me::editor {

class SceneService;
class SelectionService;

class MapService {
public:
    MapService(Project& project, AssetDatabase& assets, SceneService& scenes, SelectionService& selection)
        : project_(project), assets_(assets), scenes_(scenes), selection_(selection) {}

    // What the maps need from the editor around them.
    struct Host {
        std::function<void()> saveProjectSettings;  // the Maps section changed
        std::function<void()> sceneOpened;          // cells became the open scene
    };
    void setHost(Host host) { host_ = std::move(host); }

    // The project's maps (Project Settings > Maps), read once and kept until invalidate(). A project from before maps
    // gets "Main" from its startup scene (in memory).
    const MapRegistry& registry();
    void invalidate() {
        loaded_ = false;
        ++revision_;
    }
    uint64_t revision() const { return revision_; }  // grows when the maps may have changed: read them again

    // Where the game starts: the default map's first scene ("" if there is none).
    std::string startupScene();
    // "Set as startup scene": the default map's first scene (a project from before maps: its startup scene).
    void setStartupScene(const std::string& scene);
    // Play mode: the project's maps (the open scene with its unsaved changes); startMap: the map of the open scene.
    std::vector<PlayMap> playMaps(std::string& startMap);
    // Writes the maps being edited (new ones to Assets/Maps/) and the Maps section.
    bool save(std::vector<MapDefinition>& maps, const std::string& defaultMap, std::string* error);

    // ---- streaming maps
    // The map's cells (all, or a region) become the open scene; saving writes them per cell.
    bool openCells(const MapDefinition& map, const CellRegion* region);
    // Adds the entities of the open scene to the map's cells (each into its cell).
    bool addSceneToCells(const MapDefinition& map);
    // Every cell's static models merged into one simplified mesh (Library/Imported), for far away.
    bool buildHlods(const MapDefinition& map);
    void cellsChanged() { ++cellsRevision_; }                  // the files of some map's cells were written
    uint64_t cellsRevision() const { return cellsRevision_; }  // grows then: read their index again

private:
    Project& project_;
    AssetDatabase& assets_;
    SceneService& scenes_;
    SelectionService& selection_;
    Host host_;
    MapRegistry maps_;
    bool loaded_ = false;
    uint64_t revision_ = 1, cellsRevision_ = 1;
};

// "Map", "Map 2", ...: a file name not used by another map.
std::string newMapName(const std::vector<MapDefinition>& maps, const std::string& base);

}  // namespace me::editor
