#pragma once
// The terrain's editor package (package me.terrain). Split over several files:
//
//   TerrainEditor.cpp     creating terrains, saving, undo of brush strokes, baking the Terrain
//                         Volumes (watching them and rebuilding what they changed), menus, tools
//                         for AI assistants (MCP)
//   TerrainGenerators.cpp generators of other packages (TerrainGenerator.h): generating terrains,
//                         live previews, regenerating when a source is saved
//   TerrainInspector.cpp  the Terrain component's inspector: tools, brush, layers (the material),
//                         settings; the volumes' inspector; the material asset's inspector
//   TerrainScene.cpp      the scene view: the palette's tools (brushes, the ramp and the stamp, the
//                         points of roads and rivers), volume outlines, clicks on terrains (picking)
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/ScenePoints.h"
#include "me/editor/SceneTools.h"
#include "me/terrain/TerrainBrushes.h"
#include "me/terrain/TerrainGenerator.h"
#include "me/terrain/TerrainHeightmap.h"
#include "me/terrain/TerrainStore.h"
#include "me/terrain/TerrainTiles.h"
#include "me/terrain/TerrainVolumes.h"
#include "me/world/Builtins.h"

namespace me::editor {

namespace fs = std::filesystem;
inline constexpr const char* kTerrainPackageId = "me.terrain";
// The terrain's tools in the Scene view's palette (me/editor/SceneTools.h).
inline constexpr const char* kSculptToolId = "me.terrain.sculpt";
inline constexpr const char* kPaintToolId = "me.terrain.paint";
inline constexpr const char* kHolesToolId = "me.terrain.holes";
inline constexpr const char* kSplineToolId = "me.terrain.points";

// The brush tool that is active (a palette tool each; None: none of them). Settings is not a tool any more (the
// inspector's Settings section); the value stays for code that names the modes.
enum class TerrainMode : int { None = -1, Sculpt = 0, Paint = 1, Holes = 2, Settings = 3 };
// Sculpt tools beyond the brushes of TerrainBrushes.h.
enum class SculptExtra : int { None = 0, Ramp = 1, Stamp = 2 };

class TerrainEditor final : public EditorPackage, public TerrainGeneratorHost {
public:
    // ---- EditorPackage
    void attach(EditorContext& context) override;
    void detach() override;
    void update(float dt) override;
    void onEvent(EditorEvent event) override;
    void onPlayStarted() override;
    void drawMenu(Menu menu) override;
    bool customizeField(const ComponentDesc& component, const FieldDesc& field, const uint8_t* data, FieldWidget& out) override;
    bool drawComponentExtras(World& world, EntityId entity, const ComponentDesc& component) override;
    bool drawAssetInspector(const AssetInfo& asset) override;
    void drawCreateMenu(const fs::path& folder) override;
    void drawSceneOverlay(const SceneOverlay& view) override;
    void registerPaletteTools(ScenePalette& palette) override;
    bool raycastScene(const World& world, Vec3 origin, Vec3 direction, float& distance, EntityId& entity) override;
    void registerTools(ToolRegistry& tools) override;
    std::vector<std::string> settingsPages() const override { return {"Terrain"}; }
    bool drawSettingsPage(const std::string& page, ProjectSettings& settings) override;
    bool buildContent(BuildContent& build, std::string* error) override;

    // ---- TerrainGeneratorHost (TerrainGenerators.cpp)
    std::vector<GeneratedTerrain> terrains(uint64_t asset) override;
    const std::vector<float>* generatedLayer(uint32_t entity) override;
    uint32_t selectedTerrain() override;
    bool generate(uint32_t entity) override;
    void preview(uint32_t entity, const TerrainGeneratorResult& result, uint32_t resolution) override;
    void endPreview(uint32_t entity) override;
    void sourceSaved(uint64_t asset) override;
    void endPreviews();  // every live preview (before saving, undo, strokes, play)
    bool drawGenerator(EntityId entity, Terrain& terrain, TerrainData* data);  // data null: a TerrainWorld's

    // ---- shared by the files
    // A new terrain entity with its data and material files (Assets/Terrains/). Returns the entity.
    EntityId createTerrain(const char* name, uint32_t resolution, float size, Vec3 position, uint64_t material = 0, const TerrainData* edgeFrom = nullptr,
                           int edgeSide = -1);
    EntityId createVolume(TerrainShape shape, Vec3 position);
    // A world generated around the players (TerrainWorld), from the first source of a generator that the project has.
    EntityId createTerrainWorld(const char* name, uint64_t source, uint32_t seed);
    uint64_t createMaterialFile(const fs::path& folder, const char* name);
    bool saveAll(std::string* error = nullptr);

    // Brush strokes: begin, any number of dabs, end (one undo step).
    void beginStroke();
    void endStroke();
    // Applies the current brush at a world point to every terrain under it; dt in seconds.
    void dab(World& world, Vec3 point, float dt, bool invert);
    // After the base data of a terrain changed in `samples`: final = base + volumes there.
    void recompose(World& world, EntityId terrain, const TerrainRect& samples);
    void recomposeAll(World& world, EntityId terrain);
    // composeTerrain with the terrain's material (its mask rules baked in)
    void compose(const TerrainInstance& terrain, const std::vector<PlacedVolume>& volumes, const TerrainRect& samples);
    // A material changed: terrains using it compose again when its rules read masks (throttled).
    void materialRulesChanged(uint64_t asset);
    std::vector<PlacedVolume> volumesOf(const World& world) const;

    // Undo of terrain data (outside the scene): every changed base region (with the generated layer
    // under it) is a step between revisions.
    // masks: the terrain's masks changed too (they are part of the step).
    void recordChange(uint64_t asset, TerrainData& data, const TerrainRect& samples, const TerrainRect& texels, bool masks = false);
    // A change of all of a terrain's heights (generate, import, bake / clear the delta): one undo
    // step, the volumes composed again, the scene marked changed.
    void changeHeights(World& world, EntityId entity, uint64_t asset, TerrainData& data, const std::function<bool(TerrainData&)>& change,
                       bool masks = false);
    void touchMaterial(uint64_t asset);
    void materialEdited(uint64_t asset);

    // Inspector parts
    bool drawTerrainInspector(World& world, EntityId entity);
    bool drawVolumeInspector(World& world, EntityId entity);
    bool drawLayers(uint64_t materialAsset, TerrainMaterial& material, bool editable);
    bool drawBrushSettings();
    void drawToolOptions(TerrainMode mode);  // the options panel of a brush tool

    // ---- the palette's tools (TerrainScene.cpp)
    void sceneBrush(SceneToolInput& view);   // sculpt, paint, holes (mode_)
    void sceneSpline(SceneToolInput& view);  // the points of the selected road / river
    void endBrush();                         // a brush tool stops: the stroke ends, the ramp is dropped
    void endSpline();
    // The terrain the brush tools' options show (paint layers): the selected one, else the one under the brush, else the first.
    EntityId toolTerrain(const World& world) const;
    // mode_ changed without the palette (a new terrain starts sculpting, a scene opened): the palette follows.
    void syncPalette();
    bool texturePicker(const char* id, uint64_t& texture);

    // ---- state
    TerrainMode mode_ = TerrainMode::None;
    Brush brush_;
    BrushTool sculptTool_ = BrushTool::Raise;
    SculptExtra extra_ = SculptExtra::None;
    float holeStrength_ = 1.0f;
    bool randomRotation_ = false;
    TerrainVolume stamp_ = defaultVolume(TerrainShape::Hill);
    float rampWidth_ = 8.0f;
    std::vector<uint8_t> customMask_;
    uint64_t customMaskAsset_ = 0;
    int selectedLayer_ = 0;
    std::string heightmapPath_;
    HeightmapSettings heightmap_;
    bool exportFinal_ = false;
    bool exportAutoRange_ = true;
    std::string status_;  // last message of the inspector (import, save, ...)

    // scene tools
    bool terrainExists_ = false;   // an editable terrain in the edit scene (the brush tools are available)
    bool splineSelected_ = false;  // a road or a river is selected (the Points tool is available)
    bool splineActive_ = false;    // the Points tool is active
    bool stroking_ = false;
    bool rampDragging_ = false;
    Vec3 rampStart_;
    Vec3 lastDab_;
    bool hasLastDab_ = false;
    ScenePoints points_;            // the handles of a road's or river's points
    EntityId dragVolume_ = kInvalidEntity;  // whose they are
    Vec3 brushPoint_;
    bool brushOnTerrain_ = false;
    std::chrono::steady_clock::time_point lastFrame_ = std::chrono::steady_clock::now();

    // undo
    struct Region {
        TerrainRect samples, texels;
        std::vector<float> heights, generated;
        std::vector<uint8_t> holes;
        std::array<std::vector<uint8_t>, TerrainData::kPlanes> paint;
        bool hasMasks = false;
        std::vector<TerrainMask> masks;
    };
    struct Delta {
        uint64_t asset = 0;
        uint64_t before = 0, after = 0;  // revisions
        Region from, to;
        size_t bytes = 0;
    };
    struct Shadow {  // the base data as of the last recorded revision
        std::vector<float> heights, generated;
        std::vector<uint8_t> holes;
        std::array<std::vector<uint8_t>, TerrainData::kPlanes> paint;
        std::vector<TerrainMask> masks;
        uint32_t resolution = 0, paintResolution = 0;
    };
    std::unordered_map<uint64_t, uint64_t> revision_;  // per terrain asset (0 = as loaded)
    std::unordered_map<uint64_t, Shadow> shadows_;
    std::vector<Delta> history_;
    uint64_t revisionCounter_ = 0;
    size_t historyBytes_ = 0;
    std::unordered_map<uint64_t, TerrainRect> strokeSamples_, strokeTexels_;  // per terrain asset during a stroke
    std::unordered_set<uint64_t> touchedMaterials_;
    bool restoring_ = false;
    void registerUndo();
    void restoreUndo(const nlohmann::json& state);
    Region capture(const TerrainData& d, const TerrainRect& samples, const TerrainRect& texels) const;
    Region captureShadow(const Shadow& s, const TerrainRect& samples, const TerrainRect& texels) const;
    void applyRegion(uint64_t asset, const Region& r);
    Shadow& shadowOf(uint64_t asset, const TerrainData& d);

    // volume baking: what each volume looked like last time
    struct Watched {
        uint64_t hash = 0;
        VolumeBounds bounds;
    };
    std::unordered_map<EntityId, Watched> watched_;
    std::unordered_map<EntityId, Vec3> terrainOrigins_;
    std::unordered_map<EntityId, uint64_t> terrainMaterials_;  // another material with mask rules: compose again
    bool watchPrimed_ = false;
    std::chrono::steady_clock::time_point lastCompose_{};
    std::vector<VolumeBounds> pendingBounds_;
    void watchVolumes(const std::vector<TerrainTile>& terrains);

    // Library/Imported files that are missing or old (a project fresh from version control), made in the background.
    struct DerivedFiles {
        std::atomic<bool> cancel{false};
        std::future<int> done;
    };
    std::unique_ptr<DerivedFiles> derived_;
    void updateDerivedFiles();
    void stopDerivedFiles();
    std::chrono::steady_clock::time_point lastRelease_{};

    // live previews of generators: what each terrain had before
    struct Preview {
        std::vector<float> base, generated;
        std::vector<TerrainMask> masks;
        bool dirty = false;
    };
    std::unordered_map<EntityId, Preview> previews_;
    // materials whose rules read masks (or did): their terrains compose again after a change
    std::unordered_set<uint64_t> maskMaterials_, pendingMaterials_;
    std::chrono::steady_clock::time_point lastMaterialCompose_{};
    void composePendingMaterials();
};

// Small helpers shared by the files.
EntityId terrainOf(const World& world, EntityId entity);  // the entity itself when it has a Terrain
Terrain* terrainComponent(World& world, EntityId entity);
TerrainVolume* volumeComponent(World& world, EntityId entity);
// A terrain with its data (loaded if it is not in memory); nothing when the entity is none or cannot be edited.
std::optional<TerrainInstance> editableTerrain(const World& world, EntityId entity);
// The editable terrains that reach into the bounds, with their data. Only what an edit touches is loaded.
std::vector<TerrainInstance> editableTerrains(const World& world, const VolumeBounds& bounds);
const Transform* transformOf(const World& world, EntityId entity);

}  // namespace me::editor
