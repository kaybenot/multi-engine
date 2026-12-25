#pragma once
// Editor part of a package (see me/packages/Package.h): the object a package's editor library
// (<id>.editor.dll) creates. It lives as long as its package is enabled in the open project and
// plugs into the editor through these hooks: menu items, windows, inspector widgets, scene-view
// drawing, project settings pages, asset importers, and tools that AI assistants (and other
// programs) can call through the editor's MCP server (registerTools, see EditorTools.h).
//
// Everything a package may need from the editor is in EditorContext (EditorContext.h).
// Hooks are called on the main thread, inside the ImGui frame where it makes sense. An
// exception thrown by a hook is caught by the editor: the package is switched off for the rest
// of the session and the error is shown in the console (the editor keeps running).
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>
#include "me/rhi/CommandList.h"

#include "me/assets/AssetDatabase.h"
#include "me/core/Export.h"
#include "me/core/Version.h"
#include "me/core/Types.h"
#include "me/core/Math.h"
#include "me/editor/EditorTools.h"
#include "me/world/ComponentRegistry.h"

namespace me {
class World;
struct ProjectSettings;
}  // namespace me

namespace me::editor {

class EditorContext;
class ScenePalette;

// Menus packages can add items to (the main menu bar), plus the scene view's Gizmos menu.
// Windows are not added to Menu::Window by hand: a package lists them in EditorPackage::windows().
enum class Menu { File, Edit, Assets, Entity, Component, Window, Tools, Help, Gizmos };

// A window of a package in the editor's Window menu: Window > category > title. The editor sorts
// them into categories shared with its own windows and with C# [EditorWindow("Window/...")] ones
// ("General", "Analysis", "Animation", "Audio", "Data", "Tools", "UI", ...). Labels are translated by
// the package (its tr()), the shortcut is only shown (the package handles the key).
struct WindowEntry {
    std::string id;              // the windowOpen() id
    std::string category;        // tr("Animation"); empty = directly in the Window menu
    std::string title;           // tr("Animator")
    const char* shortcut = nullptr;  // "Ctrl+7"
    bool openByDefault = false;
};

// What happened, for packages that keep their own state in sync.
enum class EditorEvent {
    FilesChanged,    // files changed on disk (focus regained, build finished, git pull, ...)
    ScriptsBuilt,
    GameBuilt,
    SceneOpened,
    SceneSaved,
};

// The scene view, for drawing in world space (wireframes, labels, icons).
struct SceneOverlay {
    ImDrawList* draw = nullptr;
    render::Mat4 viewProj;
    ImVec2 origin;  // screen position of the view's top-left corner
    ImVec2 size;
    World* world = nullptr;            // what the view shows (edit world or a play world)
    EntityId selected = kInvalidEntity;
    bool playing = false;
    // World position -> screen position. False when behind the camera.
    bool project(Vec3 p, ImVec2& out) const {
        float sx, sy, depth;
        if (!render::projectToScreen(viewProj, p, sx, sy, depth)) return false;
        out = ImVec2(origin.x + sx * size.x, origin.y + sy * size.y);
        return true;
    }
    // A world-space line, clipped to the view: the part in front of the camera is drawn even
    // when an end is behind it or far off screen (use this for outlines, not project() twice).
    void line(Vec3 a, Vec3 b, ImU32 color, float thickness = 1.5f) const {
        float ax, ay, bx, by;
        if (!render::clipSegmentToScreen(viewProj, a, b, ax, ay, bx, by)) return;
        draw->AddLine(ImVec2(origin.x + ax * size.x, origin.y + ay * size.y), ImVec2(origin.x + bx * size.x, origin.y + by * size.y), color,
                      thickness);
    }
};

// The scene view handed to the active palette tool (PaletteTool::scene, me/editor/SceneTools.h) and to
// every package's EditorPackage::sceneTool() every frame, after the overlays and before the editor's own
// gizmo and click-to-select. A tool that takes over the mouse (drawing a shape, picking faces) sets the
// `capture...` flags: the editor then leaves the clicks, its gizmo and its keys alone for this frame.
// Rays and points are in world space.
struct SceneToolInput {
    ImDrawList* draw = nullptr;
    render::Mat4 view, projection, viewProj;
    render::Mat4 projectionGL;  // OpenGL-style projection for ImGuizmo
    ImVec2 origin;              // screen position of the view's top-left corner
    ImVec2 size;
    Vec3 cameraPosition, cameraForward;
    World* world = nullptr;     // edit world, or the play world in the view
    EntityId selected = kInvalidEntity;
    bool playing = false;
    // The mouse is over the scene image (not over a window or a widget drawn on top of it) and
    // the camera is not flying (right button held).
    bool hovered = false;
    bool flying = false;
    bool focused = false;       // the Scene window has the keyboard
    ImVec2 mouse;
    Vec3 rayOrigin, rayDirection;  // through the mouse
    // The nearest hit of a ray with what packages draw themselves (EditorPackage::raycastScene: terrains).
    std::function<bool(Vec3 origin, Vec3 direction, float& distance)> raycastPackages;
    // The editor's transform tool and snapping (toolbar): 0 move, 1 rotate, 2 scale.
    int gizmoOperation = 0;
    bool gizmoLocal = false;
    bool snap = false;
    float snapMove = 1.0f, snapAngle = 15.0f, snapScale = 0.1f;

    // ---- set by the tool
    bool captureMouse = false;     // no click-to-select, no gizmo of the selected entity
    bool captureKeyboard = false;  // the scene view's keys (W/E/R, F, Delete, Ctrl+D) are the tool's
    bool hideGizmo = false;        // no gizmo of the selected entity (the tool draws its own)

    bool project(Vec3 p, ImVec2& out) const {
        float sx, sy, depth;
        if (!render::projectToScreen(viewProj, p, sx, sy, depth)) return false;
        out = ImVec2(origin.x + sx * size.x, origin.y + sy * size.y);
        return true;
    }
    void line(Vec3 a, Vec3 b, ImU32 color, float thickness = 1.5f) const {
        float ax, ay, bx, by;
        if (!render::clipSegmentToScreen(viewProj, a, b, ax, ay, bx, by)) return;
        draw->AddLine(ImVec2(origin.x + ax * size.x, origin.y + ay * size.y), ImVec2(origin.x + bx * size.x, origin.y + by * size.y), color,
                      thickness);
    }

    // ---- the tool palette (me/editor/SceneTools.h)
    std::string activeTool;      // id of the palette's active tool ("editor.move", "me.terrain.sculpt", ...)
    // Move, Rotate or Scale is active: a click on a package's handle may pick the package's tool.
    bool transformToolActive() const { return activeTool.rfind("editor.", 0) == 0; }
    float paletteWidth = 0.0f;   // the palette's strip on the left of the view: panels a tool draws start right of it
    bool escapeHandled = false;  // set by the tool: Esc cancelled something of its own (a shape being drawn); the tool stays active
    float optionsWidth = 0.0f;   // the strip on the right with the active tool's options (0: it has none): panels a tool draws end left of it
};

// How the inspector shows one field of a component (customizeField()).
struct FieldWidget {
    enum class Kind { Default, Hidden, Enum, Checkbox, Degrees, Color, Slider } kind = Kind::Default;
    std::vector<const char*> options;  // Enum: names (English, translated by the editor) for 0, 1, 2, ...
    const char* tooltip = nullptr;     // English
    float min = 0.0f, max = 0.0f;      // Slider (Float / Int fields); also clamps Default numbers when min < max
    std::string label;                 // shown instead of the field's name (empty: "fieldOfView" -> "Field Of View")
    std::string header;                // a group title drawn above this field
    std::string tooltipText;           // like tooltip, for texts that are not string literals (C# [Tooltip])
    bool readOnly = false;
    uint32_t assetTypes = 0;           // FieldKind::Asset: kinds of files it takes (bits 1 << AssetType); 0 = the field's own
};

class EditorPackage {
public:
    virtual ~EditorPackage() = default;

    // Called right after creation (a project is open) and right before destruction.
    virtual void attach(EditorContext& context) { context_ = &context; }
    virtual void detach() {}

    virtual void update(float /*dt*/) {}  // every frame, before the UI
    virtual void onEvent(EditorEvent /*event*/) {}
    virtual void onPlayStarted() {}
    virtual void onPlayStopped() {}
    virtual void onProjectSettingsChanged() {}

    // ---- UI
    virtual void drawMenu(Menu /*menu*/) {}  // inside that menu: add MenuItems
    virtual void windows(std::vector<WindowEntry>& /*out*/) const {}  // the package's windows, for the Window menu
    virtual void drawWindows() {}            // the package's own windows
    // Status bar text (right side of the menu bar), e.g. the git branch. Empty = nothing.
    virtual std::string statusText() const { return {}; }
    // True while a window of the package is focused and handles Ctrl+S / F2 / ... itself (the editor then leaves the
    // scene's shortcuts alone). Not Ctrl+Z / Ctrl+Y: those go to the undo stack the window binds
    // (EditorContext::undo(), me/editor/Undo.h); a package that still checks them itself undoes twice.
    virtual bool wantsShortcuts() const { return false; }

    // ---- inspector
    // Custom widget for a field of a component (return true if `out` was filled).
    virtual bool customizeField(const ComponentDesc& /*component*/, const FieldDesc& /*field*/, const uint8_t* /*data*/,
                                FieldWidget& /*out*/) {
        return false;
    }
    // Extra UI below a component's fields (buttons, warnings). Returns true if it changed the entity.
    virtual bool drawComponentExtras(World& /*world*/, EntityId /*entity*/, const ComponentDesc& /*component*/) { return false; }
    // Inspector for a selected file the package owns (e.g. a model's import settings). Return true if handled.
    virtual bool drawAssetInspector(const AssetInfo& /*asset*/) { return false; }
    // Extra UI below the Inspector of a model, under the importer's settings (e.g. an animation preview of its
    // clips). Every package is asked.
    virtual void drawAssetInspectorExtras(const AssetInfo& /*asset*/) {}
    // A badge next to a file in the content browser (e.g. git status). 0 = none.
    virtual char fileBadge(const std::filesystem::path& /*file*/, ImU32& /*color*/, const char*& /*tooltip*/) const { return 0; }

    // ---- files the package owns
    // Double-click / Open on a file (e.g. opens an editor window). Return true if handled.
    virtual bool openAsset(const AssetInfo& /*asset*/) { return false; }
    // Items of the "Create" menus (Project panel, Assets > Create): new files in `folder`.
    virtual void drawCreateMenu(const std::filesystem::path& /*folder*/) {}
    // Extra items of a file's right-click menu.
    virtual void drawFileContextMenu(const AssetInfo& /*asset*/) {}

    // ---- scene view
    virtual void drawSceneOverlay(const SceneOverlay& /*view*/) {}
    // Items in the scene view's toolbar (after the editor's own; ui::toolbar* functions).
    virtual void drawSceneToolbar() {}
    // Every frame while the Scene view is shown, for every package (see SceneToolInput): handles that are
    // not a tool of the palette (a NavLink's ends, bones). Tools the user picks (painting, drawing, placing) are
    // palette tools (registerPaletteTools), which get the view only while active.
    virtual void sceneTool(SceneToolInput& /*view*/) {}
    // Rendering into the package's own offscreen targets (previews), once per frame before the
    // scene view is rendered. Inside the frame's command buffer.
    virtual void renderOffscreen(rhi::CommandList& /*cmd*/, uint32_t /*frameIndex*/) {}
    // Geometry the package draws itself (terrains, ...) for clicks and placing: the nearest hit of
    // a world ray in `world` (distance along the normalized direction) and the entity it belongs
    // to. Click-to-select and dropping models onto the scene use the nearest of every package's
    // hit and the models' own.
    virtual bool raycastScene(const World& /*world*/, Vec3 /*origin*/, Vec3 /*direction*/, float& /*distance*/, EntityId& /*entity*/) {
        return false;
    }

    // The points of this entity's Spline belong on the ground (a road): the Curve points tool drags them over it.
    virtual bool splineOnGround(const World& /*world*/, EntityId /*entity*/) const { return false; }

    // ---- preferences of the user (Edit > Preferences): the package's own section at the end
    // (a SeparatorText heading and its widgets; stored with packageSettings)
    virtual void drawPreferences() {}

    // ---- project settings (Edit > Project Settings): pages with English names
    virtual std::vector<std::string> settingsPages() const { return {}; }
    // Returns true if a setting changed (the editor saves and applies it).
    virtual bool drawSettingsPage(const std::string& /*page*/, ProjectSettings& /*settings*/) { return false; }

    // ---- assets: importers turn source files into what the game loads (e.g. models -> .mesh)
    virtual bool importsFile(const std::filesystem::path& /*file*/) const { return false; }
    // Imports what is outdated (force = everything it owns). Returns the ids that changed.
    virtual std::vector<AssetId> importAssets(AssetDatabase& /*assets*/, bool /*force*/) { return {}; }
    // Importing on a worker thread while a project opens (the editor shows a progress screen and
    // calls nothing else of the package meanwhile). A package that returns true here splits its
    // import in two: importAssetsWork() does the file work on the worker (no renderer, no UI, no
    // EditorContext calls except assets()), assetsImported() then runs on the main thread with the ids
    // it returned (previews, renderer invalidation, open editors). importAssets() stays the
    // one-call version used at other times (usually: work + imported). Packages that keep the
    // default import on the main thread, one package per frame.
    virtual bool importsOnWorker() const { return false; }
    virtual std::vector<AssetId> importAssetsWork(AssetDatabase& /*assets*/, bool /*force*/) { return {}; }
    virtual void assetsImported(const std::vector<AssetId>& /*changed*/) {}

    // ---- tools (me/editor/EditorTools.h): what the package lets AI assistants and other programs
    // do, e.g. "git_commit", "db_query". Called once after attach(); the tools are removed when
    // the package is switched off. Handlers run on the main thread unless they ask for a worker.
    virtual void registerTools(ToolRegistry& /*tools*/) {}

    // A game build: what the package puts into the content of one side. Called for the client's and the
    // server's folder (dedicated: one each; a local server: one for both) after the project's Content/ was
    // copied, on the thread that builds. `content` is <build>/<side>/Content. False: the build fails with `error`.
    struct BuildContent {
        std::filesystem::path projectRoot;
        std::filesystem::path content;
        bool client = false;  // this side shows and plays the game
        bool server = false;  // this side simulates it
        std::function<void(const std::string&)> log;  // a line of the build's log
        int files = 0;        // add what the package copied (the build reports the total)
    };
    virtual bool buildContent(BuildContent& /*build*/, std::string* /*error*/) { return true; }

    // ---- the Scene view's tool palette (me/editor/SceneTools.h): the package's interactive scene tools
    // (brushes, drawing shapes, editing points). Called once after attach(); the tools are removed when the
    // package is switched off.
    virtual void registerPaletteTools(ScenePalette& /*palette*/) {}

protected:
    EditorContext* context_ = nullptr;
};

using EditorPackageFactory = std::unique_ptr<EditorPackage> (*)();

// What a package's editor library exports as `mePackageEditorEntry` (generated by
// me_add_package from EDITOR_FACTORY).
struct EditorPackageEntry {
    uint32_t abiVersion;  // kPackageAbiVersion of the SDK it was built with
    const char* id;
    EditorPackageFactory create;
};
using EditorPackageEntryFunction = const EditorPackageEntry* (*)();

}  // namespace me::editor
