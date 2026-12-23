#pragma once
// What the editor offers to the editor parts of packages (EditorPackage::context_).
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/core/Types.h"
#include "me/runtime/Project.h"
#include "me/world/ComponentRegistry.h"

namespace me {
class World;
class PlaySession;
class ClientHost;
class PackageSet;
struct CellRegion;
}  // namespace me
namespace me::render {
class SceneRenderer;
}

namespace me::editor {

class ToolRegistry;
class UndoService;
class ScenePalette;

class EditorContext {
public:
    virtual ~EditorContext() = default;

    // ---- project
    virtual const Project& project() const = 0;
    virtual ProjectSettings& projectSettings() = 0;
    virtual void saveProjectSettings() = 0;  // writes ProjectSettings/ and applies the change
    virtual const PackageSet& packages() const = 0;
    virtual const std::filesystem::path& engineDir() const = 0;
    virtual const std::filesystem::path& userDir() const = 0;  // per-user editor data (settings, crash reports)

    // ---- per-user preferences of a package (saved with the editor settings)
    virtual nlohmann::json& packageSettings(const std::string& packageId) = 0;
    virtual void saveEditorSettings() = 0;

    // ---- scene being edited
    virtual World& editWorld() = 0;
    virtual const ComponentRegistry& registry() const = 0;
    virtual EntityId selectedEntity() const = 0;  // kInvalidEntity when a file is selected
    virtual void selectEntity(EntityId entity) = 0;
    // New entity (Transform + Name) in front of the camera, selected, as one undo step.
    virtual EntityId createEntity(const char* name) = 0;
    // Removes an entity of the edited scene (with its Hierarchy data); part of the next undo step.
    virtual void destroyEntity(EntityId entity) = 0;
    virtual void markSceneChanged() = 0;  // after changing the edit world (undo step, dirty flag)
    // Every selected entity (Ctrl/Shift+click, the Hierarchy), selectedEntity() among them. Empty: none.
    virtual std::vector<EntityId> selectedEntities() const = 0;
    // Replaces the selection; the last one becomes selectedEntity() (the one in the inspector).
    virtual void selectEntities(const std::vector<EntityId>& entities) = 0;

    // ---- undo (me/editor/Undo.h): every window that edits data binds an undo stack while it draws (or says it
    // edits nothing undo follows); Ctrl+Z / Ctrl+Y go to the focused window's stack, else to the scene's.
    virtual UndoService& undo() = 0;

    // Undo of data that lives outside the scene but changes with it (a package's own files, e.g. meshes being
    // modeled, terrain heights): the scene's undo steps include it. Every undo step stores what `capture` returns next to the scene, and undo / redo
    // hand it back to `restore`. Capture must be cheap and deterministic (it is compared with the
    // last step to see whether anything changed). One participant per key.
    virtual void addUndoParticipant(const std::string& key, std::function<nlohmann::json()> capture,
                                    std::function<void(const nlohmann::json&)> restore) = 0;
    virtual void removeUndoParticipant(const std::string& key) = 0;
    // While held, finished edits are not turned into undo steps yet (a drag in the scene view
    // that is not an ImGui widget): the step is made when the hold ends.
    virtual void holdUndoStep(bool hold) = 0;
    // Values a package shows in the edit world that are not part of the scene (a clip previewed by the Animation
    // window): whenever the editor reads the scene (undo steps, saving, play mode, a prefab made of an entity) it calls
    // `hide` first (the scene's own values back) and `show` after. One preview per key; remove it when it ends.
    virtual void setScenePreview(const std::string& key, std::function<void()> hide, std::function<void()> show) = 0;
    virtual void removeScenePreview(const std::string& key) = 0;
    virtual bool sceneDirty() const = 0;
    virtual std::filesystem::path sceneFile() const = 0;  // empty: not saved yet
    virtual bool saveScene() = 0;
    virtual bool reloadScene() = 0;  // after the file changed on disk (git pull / switch)

    // ---- play mode
    virtual PlaySession* playSession() = 0;  // nullptr when not playing
    virtual World* viewedWorld() = 0;        // play world in the view, or the edit world
    virtual ClientHost* viewedClient() = 0;  // the client whose world is in the view (or nullptr)

    // ---- assets and rendering
    virtual AssetDatabase& assets() = 0;
    virtual void refreshAssets() = 0;  // rescan Assets/ and run importers
    virtual void selectFile(const std::filesystem::path& file) = 0;
    virtual void openFile(const std::filesystem::path& file) = 0;  // scene: opens it; script: code editor; ...
    virtual render::SceneRenderer& renderer() = 0;
    // Builds the project's C# scripts (as Ctrl+R); the result shows in the Console.
    virtual void buildScripts() = 0;
    virtual const std::string& gpuName() const = 0;

    // ---- C#
    // The database browser on the C# side (package me.database, me/scripting/NativeApi.h): a JSON
    // request in, a JSON answer out ({"ok": false, "error": "..."} when it fails). Blocks while
    // the database works: call it from a worker thread (it is thread-safe).
    virtual std::string databaseRequest(const std::string& json) = 0;
    // The same for the C# part of any package (ManagedPackage::HandleRequest), e.g. "me.auth".
    virtual std::string packageRequest(const std::string& package, const std::string& json) = 0;

    // ---- tools for programs outside the editor (AI assistants through MCP, see EditorTools.h).
    // Packages add theirs in EditorPackage::registerTools(); this is for calling or listing them.
    virtual ToolRegistry& tools() = 0;

    // ---- windows
    // Open / closed state of a window, remembered across sessions (id = the ImGui id after ###).
    virtual bool& windowOpen(const std::string& id, bool openByDefault = false) = 0;
    // ---- the agent mode (docs/design/agent-mode.md): the editor works in the background for an AI assistant
    // Sound of play mode and previews is off (the editor in the background, unless the agent turned it on).
    virtual bool audioMuted() const { return false; }
    // Native windows of the OS (file dialogs, message boxes, a browser, Explorer) may open. False in the background:
    // a package asks first and, when not allowed, says what the user (or the agent's tool) should give instead
    // through blockedAction().
    virtual bool nativeDialogsAllowed() const { return true; }
    // Something that would open a native window was not done (the agent's tool call reports it).
    virtual void blockedAction(const std::string& /*what*/) {}
    // Play mode: the client the Game view shows (it gets the keyboard, the mouse and the simulated pointer), or null.
    virtual ClientHost* gameViewClient() { return nullptr; }
    // Shows client `index` (0-based) in the Game view from the next frame; false when there is no such client.
    virtual bool showClientInGameView(int /*index*/) { return false; }
    virtual void focusWindow(const std::string& id) = 0;
    // ---- the Scene view's tool palette (me/editor/SceneTools.h): which tool is active, switching tools.
    // Null in hosts without a Scene view.
    virtual ScenePalette* scenePalette() { return nullptr; }
    // A streaming map edited in part (me/maps/MapCells.h; sceneFile() is its cells folder): the cells in editWorld(), the
    // others are only on disk. Null: the whole scene is there.
    virtual const CellRegion* sceneRegion() const { return nullptr; }
};

}  // namespace me::editor
