#pragma once
// The modeler's editor package (package me.modeler): graybox shapes drawn straight in the scene
// view, editing of their points / edges / faces, imported models made editable, all inside the
// editor. Split over several files:
//
//   ModelerEditor.cpp   documents (.polymesh files, compiling, undo), menus, inspector, importer
//   ModelerScene.cpp    the scene view: drawing shapes, picking, the gizmo, overlays, shortcuts
//   ModelerPanels.cpp   the Modeler window, the tools of the Scene view's palette and the panels over the scene view
//   ModelerTools.cpp    tools for AI assistants (MCP)
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "ModelerIcons.h"
#include "PolyMesh.h"
#include "PolyOps.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/SceneTools.h"
#include "me/world/Builtins.h"

namespace me::editor {

namespace fs = std::filesystem;
using modeler::BooleanOp;
using modeler::EdgeKey;
using modeler::ElementMode;
using modeler::ModelerIcon;
using modeler::PolyMesh;
using modeler::Selection;
using modeler::ShapeKind;
using modeler::ShapeParams;

inline constexpr const char* kModelerId = "me.modeler";

// The graybox colors (sRGB, RGBA8): what the palette and the paint tool offer.
struct PaletteColor {
    const char* name;  // English (tr)
    uint32_t color;
};
const std::vector<PaletteColor>& grayboxPalette();

enum class Tool : uint8_t {
    Select,
    // object mode: shapes
    Box, Cylinder, Cone, Sphere, Stairs, Ramp, Arch, Plane, Door, Pipe, Torus, Polygon,
    // object mode: other
    Cut, Measure, Paint,
    // edit mode
    Knife, LoopCut,
};

// An operation whose amount follows the mouse until a click (extrude, inset, bevel).
enum class ModalOp : uint8_t { None, Extrude, Inset, Bevel };

// The last operation, re-run with other values from the panel in the scene view.
struct LastOp {
    enum Kind : uint8_t { None, Extrude, ExtrudeEdges, Inset, Bevel, LoopCut, Subdivide, Mirror, Shape } kind = None;
    AssetId mesh = 0;
    PolyMesh before;
    Selection selectionBefore;
    float amount = 0.0f;
    bool individual = false;
    int count = 1;
    EdgeKey edge = 0;
    int axis = 0;
};

class ModelerEditor final : public EditorPackage {
public:
    // ---- EditorPackage
    void attach(EditorContext& context) override;
    void detach() override;
    void update(float dt) override;
    void onEvent(EditorEvent event) override;
    void onPlayStarted() override;
    void drawMenu(Menu menu) override;
    void windows(std::vector<WindowEntry>& out) const override;
    void drawWindows() override;
    std::string statusText() const override;
    bool drawAssetInspector(const AssetInfo& asset) override;
    void drawCreateMenu(const fs::path& folder) override;
    void drawFileContextMenu(const AssetInfo& asset) override;
    bool drawComponentExtras(World& world, EntityId entity, const ComponentDesc& component) override;
    void drawSceneOverlay(const SceneOverlay& view) override;
    void sceneTool(SceneToolInput& view) override;
    void registerPaletteTools(ScenePalette& palette) override;
    bool importsFile(const fs::path& file) const override;
    std::vector<AssetId> importAssets(AssetDatabase& assets, bool force) override;
    bool importsOnWorker() const override { return true; }
    std::vector<AssetId> importAssetsWork(AssetDatabase& assets, bool force) override;
    void assetsImported(const std::vector<AssetId>& changed) override;
    void registerTools(ToolRegistry& tools) override;

    // ---- documents: the .polymesh files being worked on
    struct Doc {
        AssetId id = 0;
        fs::path file;
        PolyMesh mesh;
        std::string json;  // the mesh as saved (undo compares and restores it)
        fs::file_time_type stamp{};
    };
    Doc* doc(AssetId id);                 // loaded on first use and when the file changed on disk
    bool isPolyMesh(AssetId id) const;
    AssetId meshOf(EntityId e) const;     // the entity's .polymesh (0: none)
    AssetId modelOf(EntityId e) const;    // the entity's model, whatever kind
    // Before changing a document: undo then knows how it was.
    void touch(AssetId id);
    void registerUndo();
    void restoreUndo(const nlohmann::json& state);
    // After changing a document: saved, compiled and shown. `final` false: only the shown mesh
    // (during a drag, at most a few times a second), true: the file, the collision mesh, an undo step.
    void store(AssetId id, bool final = true);
    AssetId createMeshAsset(const PolyMesh& mesh, const std::string& name, const fs::path& folder = {});
    bool compile(AssetId id, const PolyMesh& mesh, bool collision);
    // The files of compile() only (.mesh, .col): no renderer, safe on the import worker.
    bool compileFiles(AssetDatabase& assets, AssetId id, const PolyMesh& mesh, bool collision);
    fs::path grayboxFolder() const;

    // ---- entities
    Mat4 entityMatrix(EntityId e) const;  // local -> world
    EntityId createGraybox(const PolyMesh& mesh, const std::string& name, Vec3 position, float yaw);
    void addMeshCollider(EntityId e);
    std::vector<EntityId> grayboxEntities() const;  // in the edited scene
    // Edit mode starts on the entity (its mesh made unique when other entities share it).
    bool beginEdit(EntityId e, ElementMode mode);
    void endEdit();
    bool editing() const { return mode_ != ElementMode::Object && editEntity_ != kInvalidEntity; }
    PolyMesh* editMesh();
    // Runs an operation on the edited mesh: one undo step, the selection it returns.
    void apply(const char* name, const std::function<Selection(PolyMesh&)>& op);
    void rememberOp(LastOp op) { last_ = std::move(op); }
    void rerunLastOp();
    void setMode(ElementMode mode);

    // operations from buttons / shortcuts / tools (edit mode)
    void startModal(ModalOp op);
    void opExtrude(float distance);
    void opInset(float amount);
    void opBevel(float width);
    void opSubdivide();
    void opTriangulate();
    void opFlip();
    void opMerge();
    void opDetach(bool toNewObject);
    void opDelete();
    void opDissolve();
    void opWeld();
    void opCollapse();
    void opBridge();
    void opFill();
    void opConnect();
    void opSelectAll();
    void opSelectLoop(bool ring);
    void opGrow(bool grow);
    void opSelectSimilar();
    void opPaint(uint32_t color, uint64_t material);
    void opUv(modeler::UvMode mode, float scale, float rotation);
    void opPivot(int where);  // 0: center of the selection, 1: bottom center, 2: the world origin
    // object mode
    void opMirror(int axis);
    void opBoolean(BooleanOp op);
    void opCombine();
    void opMakeUnique(EntityId e);
    void opExportObj(AssetId mesh);
    void opReset(EntityId e);  // freeze: the Transform's rotation / scale into the points

    // ---- imported models
    struct ConvertDialog {
        bool open = false;
        AssetId source = 0;
        EntityId entity = kInvalidEntity;
        modeler::ConvertOptions options;
        modeler::ConvertReport report;
        bool skinned = false;
        bool analyzed = false;
    };
    void openConvert(AssetId model, EntityId entity);
    AssetId convertModel(AssetId model, const modeler::ConvertOptions& options, modeler::ConvertReport* report, std::string* error);

    // ---- settings (per user, saved with the editor's)
    struct Settings {
        float grid = 0.5f;
        float height = 0.25f;
        float angle = 15.0f;
        bool snap = true;
        bool snapToPoints = true;
        bool collider = true;
        bool wireframe = true;
        bool xray = false;
        int palette = 1;
        uint64_t material = 0;
    };
    Settings& settings() { return settings_; }
    void saveSettings();
    ShapeParams& shapeDefaults(ShapeKind kind) { return defaults_[static_cast<size_t>(kind)]; }

    // ---- panels (ModelerPanels.cpp)
    void drawModelerWindow();
    void drawShapeParams(ShapeParams& s, bool live);
    void drawEditPanel();
    void drawObjectPanel();
    void drawImportedPanel(AssetId model, EntityId e);
    void drawConvertDialog();
    void drawPalette();
    void drawViewportPanels(const SceneToolInput& view);
    // the palette (ModelerPanels.cpp): the modeler's tools there follow tool_ / editing() (syncPalette after a change
    // made outside the palette: keys, the Modeler window, tools for AI assistants)
    void syncPalette();
    void drawShapeOptions();
    void drawEditOptions();
    std::string hintText() const;

    // ---- scene view (ModelerScene.cpp)
    void sceneObject(SceneToolInput& view);
    void sceneEdit(SceneToolInput& view);
    void sceneDraw(SceneToolInput& view);
    void sceneCut(SceneToolInput& view);
    void sceneMeasure(SceneToolInput& view);
    void scenePaint(SceneToolInput& view);
    void sceneKnife(SceneToolInput& view);
    void sceneLoopCut(SceneToolInput& view);
    void drawEditOverlay(const SceneToolInput& view);
    void drawPreview(const SceneToolInput& view, const PolyMesh& mesh, const Mat4& matrix, ImU32 color);
    bool shapeFromDraw(PolyMesh& mesh, Vec3& position, float& yaw) const;
    void finishDraw();
    void objectTool(SceneToolInput& view);  // the palette's object-mode tools (shapes, cut, measure, paint)
    void editTool(SceneToolInput& view);    // the palette's Edit mesh tool
    void objectKeys(SceneToolInput& view);
    void editKeys(SceneToolInput& view);

    // tool + mode state
    Tool tool_ = Tool::Select;
    Tool lastShape_ = Tool::Box;  // the Draw shape tool's shape
    ElementMode mode_ = ElementMode::Object;
    EntityId editEntity_ = kInvalidEntity;
    AssetId editAsset_ = 0;
    Selection sel_;
    int gizmoOp_ = 0;  // edit mode: 0 move, 1 rotate, 2 scale
    LastOp last_;
    std::vector<std::string> history_;  // names of the operations (newest last)
    ConvertDialog convert_;
    Settings settings_;
    ShapeParams defaults_[static_cast<size_t>(ShapeKind::Count)];

    // drawing shapes / cutting / measuring
    struct DrawState {
        int stage = 0;          // 0 idle, 1 base, 2 height, 3 outline (polygon)
        Vec3 a, b;              // the base's corners (world)
        float baseY = 0;
        float height = 0;
        bool pressed = false;   // the button went down on stage 0 and is held
        ImVec2 pressMouse;
        std::vector<Vec3> outline;
        Vec3 hover;
        bool hoverValid = false;
        bool hoverSnapped = false;
        // cut: the face's plane
        EntityId target = kInvalidEntity;
        Vec3 origin, normal, u, v;
        // measure
        std::vector<Vec3> measure;
        // typed sizes (Modeler window): used when set
        std::optional<Vec3> typed;
    } draw_;

    // edit mode interaction
    struct Hover {
        uint32_t point = UINT32_MAX;
        EdgeKey edge = 0;
        float edgeT = 0;
        uint32_t face = UINT32_MAX;
        Vec3 hitLocal;
    } hover_;
    struct Modal {
        ModalOp op = ModalOp::None;
        PolyMesh before;
        Selection selBefore;
        ImVec2 start;
        Vec3 pivot, axis;   // world
        float value = 0;
        bool individual = false;
    } modal_;
    bool marquee_ = false;
    ImVec2 marqueeStart_;
    bool gizmoActive_ = false;
    Mat4 gizmoMatrix_;
    bool gizmoExtruded_ = false;
    std::chrono::steady_clock::time_point lastLive_{};
    bool liveDirty_ = false;
    struct KnifeState {
        bool started = false;
        uint32_t face = UINT32_MAX;
        EdgeKey edge = 0;
        float t = 0;
    } knife_;

    // documents
    std::unordered_map<AssetId, Doc> docs_;
    std::set<AssetId> touched_;
    bool restoring_ = false;
    bool focusWindow_ = false;
    std::string status_;
};

// Transform -> matrix (T * R * S), as the renderer places models.
Mat4 transformMatrix(const Transform& t);
Vec3 transformPoint(const Mat4& m, Vec3 p);
Vec3 transformVector(const Mat4& m, Vec3 v);

std::unique_ptr<EditorPackage> createModelerEditor();

}  // namespace me::editor
