#pragma once
// The editor package of me.vegetation:
//
//   VegetationEditor.cpp     files, saving, undo, the brush, menus, settings, tools for AI assistants (MCP)
//   VegetationInspector.cpp  the list of plants of a set: on the component and on the .vegetation file
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/SceneTools.h"
#include "me/vegetation/VegetationStore.h"

namespace me::editor {

namespace fs = std::filesystem;
inline constexpr const char* kVegetationPackageId = "me.vegetation";
inline constexpr const char* kPlantToolId = "me.vegetation.paint";

enum class PlantBrush : int { Add = 0, Remove = 1, Rules = 2 };

class VegetationEditor final : public EditorPackage {
public:
    void attach(EditorContext& context) override;
    void detach() override;
    void onEvent(EditorEvent event) override;
    void onPlayStarted() override;
    void update(float dt) override;
    void drawMenu(Menu menu) override;
    bool customizeField(const ComponentDesc& component, const FieldDesc& field, const uint8_t* data, FieldWidget& out) override;
    bool drawComponentExtras(World& world, EntityId entity, const ComponentDesc& component) override;
    bool drawAssetInspector(const AssetInfo& asset) override;
    void drawCreateMenu(const fs::path& folder) override;
    void registerPaletteTools(ScenePalette& palette) override;
    std::vector<std::string> settingsPages() const override { return {"Vegetation"}; }
    bool drawSettingsPage(const std::string& page, ProjectSettings& settings) override;
    void registerTools(ToolRegistry& tools) override;

private:
    // ---- files
    uint64_t createSet(const fs::path& folder, const char* name);
    uint64_t createMap(const VegetationTile& tile);  // and gives it to the terrain
    bool saveAll(std::string* error = nullptr);
    // The set as the editor changes it; before a change of it touchSet(), after it setEdited().
    std::shared_ptr<VegetationSet> editableSet(uint64_t asset);
    void touchSet(uint64_t asset);
    void setEdited(uint64_t asset);

    // ---- the brush
    void sceneBrush(SceneToolInput& view);
    void drawBrushOptions();
    void beginStroke();
    void endStroke();
    // On every terrain with vegetation under it; dt in seconds (one full dab: 1 at strength 1). True: something changed.
    bool dab(World& world, Vec3 point, float dt, PlantBrush brush);
    std::vector<uint32_t> brushPlants(const VegetationSet& set) const;  // Plant::id of what the brush works on

    // ---- inspector
    bool drawSet(uint64_t asset, const TerrainMaterial* ground);
    bool drawPlant(Plant& plant, const TerrainMaterial* ground);
    bool assetPicker(const char* id, uint64_t& asset, AssetType type);

    // ---- undo
    using Plane = std::vector<uint8_t>;
    struct Delta {  // one stroke on one map
        uint64_t map = 0, before = 0, after = 0;  // revisions
        TerrainRect rect;
        std::vector<std::pair<uint32_t, std::pair<Plane, Plane>>> planes;  // plant, its values before and after in the rectangle
    };
    void registerUndo();
    void restoreUndo(const nlohmann::json& state);
    void apply(const Delta& delta, bool forward);

    PlantBrush brush_ = PlantBrush::Add;
    float size_ = 20.0f, strength_ = 0.5f, hardness_ = 0.5f;
    std::unordered_set<uint32_t> unpainted_;  // plants the brush leaves alone (Plant::id)
    bool available_ = false, stroking_ = false, onGround_ = false;
    Vec3 point_, last_;
    std::chrono::steady_clock::time_point frame_ = std::chrono::steady_clock::now();
    struct Stroke {
        TerrainRect rect;
        std::unordered_map<uint32_t, Plane> before;  // whole planes
    };
    std::unordered_map<uint64_t, Stroke> stroke_;  // by map

    std::unordered_map<uint64_t, uint64_t> revision_;  // by map
    uint64_t revisions_ = 0;
    std::vector<Delta> history_;
    size_t historyBytes_ = 0;
    std::unordered_set<uint64_t> touchedSets_;
    std::unordered_map<uint64_t, uint32_t> selected_;  // by set: the plant whose fields are shown
    std::string status_;
};

}  // namespace me::editor
