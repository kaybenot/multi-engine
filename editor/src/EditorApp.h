#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include "me/rhi/CommandList.h"

#include "AgentService.h"
#include "BuildService.h"
#include "ConsolePanel.h"
#include "EditScene.h"
#include "EditorCamera.h"
#include "EditorSettings.h"
#include "GameBuild.h"
#include "NetworkPanel.h"
#include "PanelContext.h"
#include "PrefsPanel.h"
#include "PlayService.h"
#include "ProjectLayout.h"
#include "ProjectScan.h"
#include "ProjectTools.h"
#include "SceneService.h"
#include "SelectionService.h"
#include "Thumbnails.h"
#include "ScenePalette.h"
#include "ToolRegistryImpl.h"
#include "UiRecorder.h"
#include "code/CodeEditor.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/PrefabInstances.h"
#include "me/core/Input.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTask.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Git.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"
#include "me/netcode/NetComponents.h"
#include "me/packages/Package.h"
#include "me/packages/PackageRegistry.h"
#include "me/render/AppWindow.h"
#include "me/render/ClientFrame.h"
#include "me/render/GameWarmup.h"
#include "me/render/InputCollector.h"
#include "me/rendering/RenderingSettings.h"
#include "me/render/WorldView.h"
#include "me/runtime/PlaySession.h"
#include "me/runtime/Project.h"

struct SDL_Window;

namespace me {
class ManagedModule;
}
namespace me::editor::mcp {
class McpServer;
}

namespace me::editor {
class ToolArgs;
class EditorApp;

// The scene's undo history as the undo service sees it (EditScene keeps the steps). Nothing to undo in play mode.
class SceneUndo final : public UndoStack {
public:
    explicit SceneUndo(EditorApp& app);
    size_t undoCount() const override;
    size_t redoCount() const override;
    std::string undoName(size_t i = 0) const override;
    std::string redoName(size_t i = 0) const override;
    bool undo() override;
    bool redo() override;
    void edited(const std::string& what) override;
    std::string fingerprint() const override;

private:
    EditorApp& app_;
};

// The project's files as changed in the Project window (and by tools): renames, moves, new files, deletions. A
// deleted file (or an undone new one) waits in the project's trash, Library/Trash, so it can come back; when the
// project closes, the trash goes to the system's recycle bin.
class FilesUndo final : public UndoStack {
public:
    explicit FilesUndo(EditorApp& app);
    struct Op {
        enum class Kind { Move, Create, Delete, Write } kind = Kind::Move;
        std::string name;
        // Move: the old path -> the new one. Create: the new file -> where it waits in the trash while undone.
        // Delete: the file -> where it waits in the trash.
        std::filesystem::path path, other;
        std::string before, after;  // Write: the file's text
    };
    void record(Op op);
    void clear();
    bool replaying() const { return replaying_; }
    size_t undoCount() const override { return undo_.size(); }
    size_t redoCount() const override { return redo_.size(); }
    std::string undoName(size_t i = 0) const override { return i < undo_.size() ? undo_[undo_.size() - 1 - i].name : std::string(); }
    std::string redoName(size_t i = 0) const override { return i < redo_.size() ? redo_[redo_.size() - 1 - i].name : std::string(); }
    bool undo() override;
    bool redo() override;
    std::string fingerprint() const override;

private:
    bool apply(Op& op, bool forward);
    EditorApp& app_;
    std::vector<Op> undo_, redo_;
    bool replaying_ = false;
};

struct EditorOptions {
    std::filesystem::path engineDir;   // engine source folder: templates/, packages/, build.bat
    std::filesystem::path managedDir;  // bin/managed (Engine.Managed.dll)
    std::filesystem::path shaderDir;   // compiled shaders
    std::filesystem::path binDir;      // folder of editor.exe (GameServer / GameClient are next to it)
    std::filesystem::path userDir;     // per-user settings (AppData)
    // the default per-user folder, also when --user-dir chose another one: the list of running editors
    // (instances/<pid>.json, for Engine.Tools mcp) is shared by all of them
    std::filesystem::path sharedUserDir;
    std::filesystem::path project;     // project to open at start (optional; else the start screen)
    std::filesystem::path open;        // then a file of it to open (optional)
    bool initGit = false;              // then a git repository with a first commit (--create-project --git)
    // --self-test undo: opens every window, edits a value in each and checks Ctrl+Z / Ctrl+Y (UndoSelfTest.cpp); without
    // --project in a new project in the temp folder. The report (JSON) goes to selfTestReport; the editor then quits
    // with exit code 0 (passed) or 1.
    std::string selfTest;
    std::filesystem::path selfTestReport;
    // --background (docs/design/agent-mode.md): an AI assistant works with the editor while the user does something
    // else. The window is never shown or activated (unless a tool asks), frames are drawn offscreen at
    // backgroundWidth x backgroundHeight, at most activeFps / idleFps frames per second, the process runs at a lower
    // priority, play mode is silent, no native dialog, browser or Explorer window opens, and ImGui copies and pastes
    // through a clipboard of its own. 0 fps: from Preferences (AI Assistants window).
    bool background = false;
    int backgroundWidth = 1920, backgroundHeight = 1080;
    int activeFps = 0, idleFps = 0;
    bool eco = false;  // --eco: EcoQoS on top of the lower priority
};

// The editor. ECS workflow: entities are ids with components (pure data, defined in C# as
// [Component] structs); behaviour lives in systems. So the scene is edited as "which entities
// exist, with which components and values" and the inspector is generated from component
// metadata. Spawners, player starts and other server logic are just entities with components
// (marked ServerOnly) that server systems read.
//
// Play mode serializes the edited scene into a fresh server world and starts N clients; the
// edited scene itself is never touched by play mode.
//
// Packages (physics, profiler, version control, model import, ...) plug in through their
// editor libraries (EditorPackage); the editor is their EditorContext. A package that throws is switched off for
// the session instead of taking the editor down (see guard()).
class EditorApp final : public EditorContext {
public:
    EditorApp();
    ~EditorApp() override;

    bool init(render::AppWindow& window, const EditorOptions& options);
    void shutdown();

    void update(float dt);
    // The process's frame and the Game view's steps, shared with a built client (me/render/ClientFrame.h).
    render::ClientFrame& frame() { return frame_; }
    void beginUiFrame();
    void drawUi();
    void renderScene(rhi::CommandList& cmd, uint32_t frameIndex);

    // Every SDL event of the editor window (keys, mouse, gamepads): the Game view's input and
    // "Listen" when assigning input bindings.
    void onSdlEvent(const SDL_Event& event);
    void requestQuit();  // asks to save first (scripts, then the scene)
    bool wantsQuit() const { return quit_; }
    int exitCode() const { return exitCode_; }
    void onFocusGained();  // looks for files changed outside the editor, on a worker (pollProjectScan)
    void onFileDropped(const char* path);
    std::string title() const;
    // "Debug" or "Release": how this editor was compiled. Shown where the user and tools look (the window's title for
    // Debug, About, project_info, editor_state, the instance file) and what packages and the editor's own rebuild use.
    static const char* buildConfig();
    // Crash handler: writes an emergency copy of the unsaved scene (best effort).
    void writeRecoveryCopy() noexcept { scenes_.writeRecoveryCopy(); }

    // ---- agent mode (AgentMode.cpp, docs/design/agent-mode.md): the main loop asks before every frame
    struct FramePlan {
        bool draw = true;     // false: nothing to draw now (a minimized window that no tool call needs)
        int minFrameMs = 0;   // the frame limit: the frame takes at least this long (0: vsync only)
    };
    // Where the next frame goes (the window, or offscreen while it is hidden / minimized and something needs
    // frames) and how long it should take.
    FramePlan planFrame();
    // After the last window of the frame (before ImGui::Render): a UI recording ends (editor_ui_tree, editor_state).
    void endUiFrame();
    // After the frame was submitted: tool calls that read it (editor_screenshot) or wait for frames (editor_wait).
    void afterFrame();
    // The frame limiter's wait: returns early when a tool call comes in.
    void waitForWork(int milliseconds) { agent_.waitForWork(milliseconds); }
    bool background() const { return options_.background; }
    // ---- EditorContext
    const Project& project() const override { return project_; }
    ProjectSettings& projectSettings() override { return project_.settings; }
    void saveProjectSettings() override;
    const PackageSet& packages() const override { return packages_; }
    const std::filesystem::path& engineDir() const override { return options_.engineDir; }
    const std::filesystem::path& userDir() const override { return options_.userDir; }
    nlohmann::json& packageSettings(const std::string& packageId) override;
    void saveEditorSettings() override { saveSettings(); }
    World& editWorld() override { return edit_.world(); }
    const ComponentRegistry& registry() const override { return const_cast<EditScene&>(edit_).registry(); }
    EntityId selectedEntity() const override { return selection_.entity(); }
    void selectEntity(EntityId entity) override;
    // for C# editor extensions (ManagedEditor.cpp: the functions C# calls)
    bool managedAssetField(uint64_t* id, uint32_t kinds);
    bool managedEntityField(uint32_t* entity);
    void managedAssetPreview(uint64_t id, float size);
    void* managedEditWorld();
    void* managedViewedWorld();
    bool managedIsPlaying() const;
    std::vector<EntityId> managedSelection();
    void managedSelect(const std::vector<EntityId>& entities);
    void managedMarkChanged();
    uint32_t managedCreateEntity(const char* name);
    std::string managedAssetPath(uint64_t id) const;
    uint64_t managedAssetByPath(const std::string& relative) const;
    std::string managedSelectedAsset() const;
    std::string managedProjectFolder() const;
    std::vector<AssetId> managedListAssets(uint32_t kinds) const;
    // files of the project's content for C# editor code (EditorAssets): relative paths under Assets/ or Audio/
    std::filesystem::path managedContentPath(const std::string& relative, std::string& error) const;
    uint64_t managedWriteAsset(const std::string& relative, const std::string& content, std::string& error);
    bool managedDeleteAsset(const std::string& relative, std::string& error);
    bool managedMoveAsset(const std::string& relative, const std::string& to, std::string& error);
    bool managedOpenAsset(const std::string& relative, bool selectOnly);  // open it in its editor / show it in the Project window
    SnapshotUndo& managedUndo(const std::string& window);  // the own undo of a C# window (EditorWindow.CaptureUndoState)
    EntityId createEntity(const char* name) override;
    void destroyEntity(EntityId entity) override {
        if (play_.running() || !edit_.world().alive(entity)) return;
        edit_.destroy(entity);
        selection_.forget(entity);
    }
    EntityId createCamera();  // Entity > Camera: Camera + ClientOnly, looking at the view's center
    void markSceneChanged() override {  // a package's change (in a tool call: the step is named after the tool)
        edit_.markChanged(tools_.running().empty() ? std::string() : trf("Tool {}", tools_.running()));
    }
    bool sceneDirty() const override { return edit_.dirty(); }
    std::filesystem::path sceneFile() const override { return edit_.file(); }
    bool saveScene() override { return scenes_.save(); }
    bool reloadScene() override { return scenes_.reload(); }
    PlaySession* playSession() override { return play_.session(); }
    World* viewedWorld() override;
    ClientHost* viewedClient() override { return play_.viewedClient(); }
    AssetDatabase& assets() override { return assets_; }
    void refreshAssets() override;
    void assetsRescanned();     // the index was read again: importers convert what changed
    void pollProjectScan();     // once a frame: takes over what the worker found
    void selectFile(const std::filesystem::path& file) override { selectAsset(file); }
    void openFile(const std::filesystem::path& file) override { openPath(file); }
    render::SceneRenderer& renderer() override { return *scene_; }
    // An asset changed on disk: the scene and the thumbnails reload it.
    void assetChanged(AssetId id) {
        scene_->invalidateAsset(id);
        if (thumbnails_) thumbnails_->invalidate(id);
    }
    const std::string& gpuName() const override;
    bool& windowOpen(const std::string& id, bool openByDefault = false) override;
    void focusWindow(const std::string& id) override;
    bool audioMuted() const override { return agent_.muted; }
    ClientHost* gameViewClient() override { return gameClient(); }
    bool showClientInGameView(int index) override;
    bool nativeDialogsAllowed() const override;
    void blockedAction(const std::string& what) override { agent_.blocked(what); }
    std::string databaseRequest(const std::string& json) override;
    std::string packageRequest(const std::string& package, const std::string& json) override;
    void buildScripts() override { startScriptBuild(); }
    ToolRegistry& tools() override { return tools_; }
    ScenePalette* scenePalette() override { return &palette_; }
    const CellRegion* sceneRegion() const override { return edit_.cellRegion(); }
    UndoService& undo() override { return undoService(); }

private:
    friend class SceneUndo;
    friend class FilesUndo;
    // ---- --self-test undo (UndoSelfTest.cpp)
    struct UndoSelfTest;
    std::shared_ptr<UndoSelfTest> selfTest_;  // (shared_ptr: the type is complete only in UndoSelfTest.cpp)
    int exitCode_ = 0;
    bool prepareUndoSelfTest();  // in init(): the project to test (--self-test agent: prepareAgentSelfTest)
    void undoSelfTestFrame();    // at the end of every frame
    // ---- --self-test agent (AgentSelfTest.cpp): the background mode and the agent's tools, through MCP
    struct AgentSelfTest;
    std::shared_ptr<AgentSelfTest> agentTest_;
    bool prepareAgentSelfTest();
    void agentSelfTestFrame();  // after every frame: the report and the exit once the test thread is done
    std::atomic<int> framesDrawn_{0};  // frames drawn so far (the self-test checks the frame limit)
    // One editor per project: Library/editor.lock while it is open (a second editor, e.g. an assistant's in the
    // background, is told who has it instead of both writing Library/ and the scene).
    FileLock projectLock_;
    std::string lastOpenError_;  // why the last openProject() failed (project_open says it)

    // ---- agent mode (AgentMode.cpp, AgentTools.cpp; docs/design/agent-mode.md)
    AgentService agent_;  // its state (AgentService.h): frame rates, the limiter's wait, the UI recorder, shots, waits, actions
    using EditorShot = AgentService::Shot;    // editor_screenshot
    using UiWait = AgentService::Wait;        // editor_wait
    using AgentAction = AgentService::Action;  // editor_ui_action (AgentInput.cpp)
    void registerAgentActionTool();
    void updateAgentActions();       // update(): the next step of the running action
    void finishAgentAction(AgentAction& a, const std::string& error);
    bool userInputEvent(const SDL_Event& event);  // the user's own mouse / keyboard on the editor's window
    void drawAgentBar();
    nlohmann::json editorState(const UiRecording& recording);
    nlohmann::json tasksState() const;
    nlohmann::json popupsState(const UiRecording& recording) const;
    nlohmann::json windowsState() const;
    // writeTo of the agent's tools: the result as JSON under Library/Automation/ (the relative path written, "" when not asked)
    std::string writeAutomation(const ToolArgs& args, const nlohmann::json& value);
    void updateUiWaits();
    void initAgentMode();       // init(): the background's process settings, the wake-up of tool calls, the blocks
    void registerAgentTools();  // editor_window (and the agent's tools of later stages)
    bool agentBusy() const;     // play mode, a task, a tool call: the background's active frame rate
    bool framesWanted() const;  // a pending tool call needs frames (screenshots, ...)
    nlohmann::json windowStatus() const;

    // ---- undo (EditorUndo.cpp)
    void setupUndo();
    bool undoScene();
    bool redoScene();
    void drawUndoMenuItems();  // Edit > Undo <step> / Redo <step> / History
    void drawUndoHistory();    // Window > General > History: the steps of the focused window's stack
    nlohmann::json preferencesState();
    void restorePreferences(const nlohmann::json& state);
    nlohmann::json projectSettingsState();
    void restoreProjectSettings(const nlohmann::json& state);
    nlohmann::json playSettingsState() const;
    void restorePlaySettings(const nlohmann::json& state);
    nlohmann::json buildSettingsState() const;
    void restoreBuildSettings(const nlohmann::json& state);
    SnapshotUndo& assetUndo(const std::filesystem::path& file);  // the Inspector of a file
    // the project's trash (Library/Trash): a file (with its .meta) waits there while its deletion can be undone
    bool trashPath(const std::filesystem::path& path, std::filesystem::path* where);
    bool untrashPath(const std::filesystem::path& where, const std::filesystem::path& path);
    void emptyProjectTrash();  // to the system's recycle bin
    void afterPathRemoved(const std::filesystem::path& path);
    void recordFileCreated(const std::filesystem::path& file);
    void recordFileWritten(const std::filesystem::path& file, std::string before, std::string after);  // a tool rewrote it
    void recordFilesCreatedIn(const std::filesystem::path& folder, const std::vector<std::filesystem::path>& before);
    std::unique_ptr<SceneUndo> sceneUndo_;
    std::unique_ptr<FilesUndo> filesUndo_;
    std::unique_ptr<SnapshotUndo> settingsUndo_, preferencesUndo_, playUndo_, buildUndo_;
    std::map<std::filesystem::path, std::unique_ptr<SnapshotUndo>> assetUndo_;
    std::map<std::string, std::unique_ptr<SnapshotUndo>> managedUndo_;  // C# windows by type name

    enum class Modal { None, NewProject, CreateItem, Delete, SaveSceneAs, Unsaved, CloneProject, AddPackage, About, Recovery, BuildTools, DotNetSdk };
    enum class CreateKind { Folder, Scene, Prefab, Script };
    enum class DialogKind { OpenProject, ProjectLocation, ImportFiles, OpenScene, PackageFolder };
    static constexpr int kDialogKinds = 5;
    using GameLog = BuildService::GameLog;  // server / client started from the editor (BuildService.h)
    using RunningGame = BuildService::RunningGame;
    void registerBuiltClientTools();  // AgentTools.cpp
    struct DialogRequest {
        EditorApp* app;
        DialogKind kind;
    };
    struct DrawRef {  // what was drawn last frame (for picking)
        EntityId entity;
        render::MeshHandle mesh;
        render::SceneInstance instance;
        bool marker;  // ServerOnly entity (drawn as a marker with its name)
    };
    struct ActivePackage {  // editor part of an enabled package
        std::string id;
        std::unique_ptr<EditorPackage> module;
        bool faulted = false;  // threw: switched off until the project is opened again
    };

    // ---- project
    // Opening (ProjectOpen.cpp) is an EditorTask with a progress screen over the window: steps run on a
    // worker or in frame-sized slices, the editor keeps drawing. Returns false at once when the folder
    // is not a project; then(ok) runs when it is open (or failed / was cancelled).
    bool openProject(const std::filesystem::path& folder, std::function<void(bool ok)> then = {});
    bool projectLoading() const { return loadTask_ != nullptr; }
    void pumpProjectLoad();    // update(): the next slice of the task
    void drawLoadingScreen();  // drawUi(): the progress screen (a modal over everything)
    struct ProjectLoad;
    std::unique_ptr<EditorTask> loadTask_;
    std::shared_ptr<ProjectLoad> loadState_;  // (shared: the type is complete only in ProjectOpen.cpp)
    std::function<void(bool)> loadThen_;
    uint64_t loadLogStart_ = 0;    // log lines after this one are shown on the progress screen
    bool loadEditorLive_ = false;  // the last step: the editor is drawn (and the scene rendered) under the screen
    void closeProject();
    void loadManagedModule();
    void configureManaged();  // tells C# the project, its settings and modules (after load, settings or module changes)
    void ensureSavedIgnored();  // Saved/ (play mode database, prefs) is not for git
    void rebuildTypes();
    void saveSettings();
    void writeEngineProps();  // Library/Engine.props: where this machine's engine is

    // ---- packages (EditorPackages.cpp)
    void loadPackages();    // runtime objects + editor libraries of the project's enabled packages
    // loadPackages() in parts (opening a project: one editor library per frame): the enabled ids,
    // then each package, then the warnings.
    std::vector<std::string> beginLoadPackages();
    void loadEditorPackage(const std::string& id);
    void endLoadPackages();
    void unloadPackages();
    void reloadPackages();  // after enabling / disabling one (stops play mode)
    void setPackageEnabled(const std::string& id, bool enabled);
    // Calls fn(package) for every working editor package; one that throws is switched off.
    void forEachPackage(const char* what, const std::function<void(EditorPackage&)>& fn);
    // Runs `fn`, turning a C++ exception into an error message (and a restored ImGui state).
    // zone: its name in the profiler (default: what)
    bool guard(const char* what, const std::function<void()>& fn, const char* zone = nullptr);

    // ---- scenes (SceneService.h: new, open, save, the unsaved-changes question, the recovery copy)
    // Unsaved scripts in the code editor too (quit, switching projects, rebuilding the editor).
    void runOrAskToSaveAll(std::function<void()> action);

    // ---- scripts
    void startScriptBuild();
    void pollScriptChanges(float dt);
    void onScriptBuildFinished(bool ok);
    std::filesystem::file_time_type newestScriptTime() const;
    bool scriptsOutdated() const;

    // ---- assets
    void importAssetFiles(const std::vector<std::filesystem::path>& files, const std::filesystem::path& folder);
    void selectAsset(const std::filesystem::path& path);
    bool createPrefabFromEntity(EntityId e, const std::filesystem::path& folder);
    bool createPrefabFromModel(AssetId model, const std::filesystem::path& folder);
    EntityId placeAsset(AssetId asset, Vec3 position);
    void deletePath(const std::filesystem::path& path);
    bool movePath(const std::filesystem::path& from, const std::filesystem::path& toFolder);
    bool renamePath(const std::filesystem::path& from, const std::string& newName);
    void duplicatePath(const std::filesystem::path& path);
    void openPath(const std::filesystem::path& path);
    // A text file: the built-in code editor, or the external one (Preferences). Line / column 1-based.
    void openScript(const std::filesystem::path& file, int line = 0, int column = 0);
    void openDocumentation(const std::string& page = "index.html");  // bin/docs in the editor's language
    bool inAssets(const std::filesystem::path& path) const;
    // Files with asset ids: under Assets/ or Audio/ (the project's sounds, package me.audio).
    bool inContent(const std::filesystem::path& path) const;
    void showOpenDialog(DialogKind kind);
    void processDialogResults();
    static void dialogCallback(void* userdata, const char* const* files, int filter);
    void beginCreate(CreateKind kind, ScriptKind script = ScriptKind::Component);

    // ---- prefab editing (inspector)
    void loadPrefabForEditing(const std::filesystem::path& file);
    void savePrefabIfChanged();

    // ---- prefab instances and nested prefabs (PrefabEditing.cpp, me/assets/PrefabInstances.h)
    // A prefab's entities with every field of the components the editor knows (instances compare against it).
    void normalizePrefab(nlohmann::json& prefab) const;
    // Prefab files changed (written by the editor, or on disk): the open scene and every scene and prefab file
    // that holds instances of them follow, nested prefabs first.
    void prefabsChanged(const std::vector<AssetId>& changed);
    // The files under Assets/ with instances of `changed` (all prefabs when empty) brought up to date; returns how
    // many were written. Prefab files that changed on the way are added to `changed`.
    int updatePrefabInstanceFiles(std::vector<AssetId>& changed, bool all);
    void updateAllPrefabInstances();  // Assets > Update Prefab Instances
    void checkPrefabFiles(float dt);  // now and then: prefab files changed outside the editor
    // The prefab entity an entity of the scene was placed from (its resolved components), or nullptr.
    const nlohmann::json* prefabEntityOf(EntityId e);
    // Changes the lists of overrides of an instance's entity (or of all its entities) and rebuilds the instance:
    // what the lists no longer name comes back from the prefab.
    void editPrefabLinks(EntityId e, bool wholeInstance, const std::function<void(scene::PrefabLink& link, bool root)>& edit);
    // Writes an instance's override into its prefab file: a field (component + field), a component the instance
    // added (field empty) or removed (remove). wholeInstance with an empty component: every override.
    bool applyToPrefab(EntityId e, const std::string& component, const std::string& field, bool remove, bool wholeInstance = false);
    void unpackPrefab(EntityId e);
    void openPrefab(const std::filesystem::path& file);  // edit it in the Scene view (parts, nested prefabs)
    void drawPrefabInstanceBar(EntityId e);

    // ---- play mode (PlayService.h: the session, pause / step, which world is viewed)
    void startPlay();
    void stopPlay();
    // The worlds to look at (server instances, clients): the items of the Hierarchy's and Scene view's menu.
    void drawPlayWorldItems();
    void drawMapsWindow();       // Window > Server > Maps
    void drawInstancesWindow();  // Window > Server > Instances
    // Draws a server's status (ServerAdmin.h); `local`: the play mode server (View buttons). The
    // command of a clicked button, or null.
    nlohmann::json drawServerStatus(const nlohmann::json& status, bool local);
    // A command for a server (ServerAdmin.h): the play mode server, else the dedicated server the
    // Instances window is connected to; {"ok": false, "error"} when there is neither.
    nlohmann::json runServerCommand(const nlohmann::json& command);
    void registerServerTools();  // list_instances, transfer_player, create_instance, close_instance
    void drawClientStartMaps();  // Play Settings: where each test client starts

    // ---- menus and windows (Menus.cpp)
    void drawMainMenu();
    void drawStartMenu();
    void drawPlayControls();
    void drawStatus();
    void drawWindowMenu();
    void drawComponentMenu();
    void drawEntityMenu();
    // The "create an entity" items (Entity menu, Hierarchy "+" and right-click menu share them).
    void drawCreateEntityItems();
    // Items of C# [MenuItem("<menu>/...")] methods for a top menu ("Tools", "Entity", ...).
    void drawManagedMenuItems(const char* menu);
    void drawAssetsMenu();
    void handleShortcuts();
    void drawDockLayout();
    void drawAbout();

    // ---- panels
    void drawStartScreen();
    void drawPlaySettings();
    // Play settings that fit Player > Game type (singleplayer: one client, no simulated network).
    void playDefaultsForGameType();
    // Runs Engine.Tools (api, api-overview, docs) for a tool call on a worker thread, with the engine folder and the
    // open project; format turns its exit code and output into the answer.
    ToolResult runEngineTools(ToolCall& call, std::vector<std::string> args, std::function<ToolResult(int exitCode, const std::string& output)> format);
    // The files AI assistants read that the editor keeps up to date: Library/AI/api-overview.md (and AGENTS.md's
    // generated part). Project open, packages changed, game type changed.
    void refreshAiFiles();
    bool aiFilesDirty_ = false;  // refreshAiFiles on the next frame (Player > Game type / Start mode changed)
    void drawHierarchy();
    void drawEditHierarchy();
    void drawPlayHierarchy();
    // selection (SelectionService.h); what is done with the selected entities is in Hierarchy.cpp
    void syncSelection();  // once a frame and before the selection is used as a list: it follows the edited world
    std::vector<EntityId> selectedEntities() const override { return selection_.entities(); }
    void selectEntities(const std::vector<EntityId>& entities) override { managedSelect(entities); }
    void addUndoParticipant(const std::string& key, std::function<nlohmann::json()> capture,
                            std::function<void(const nlohmann::json&)> restore) override {
        edit_.addUndoParticipant(key, std::move(capture), std::move(restore));
    }
    void removeUndoParticipant(const std::string& key) override { edit_.removeUndoParticipant(key); }
    void setScenePreview(const std::string& key, std::function<void()> hide, std::function<void()> show) override {
        edit_.setPreview(key, std::move(hide), std::move(show));
    }
    void removeScenePreview(const std::string& key) override { edit_.removePreview(key); }
    void holdUndoStep(bool hold) override { undoHeld_ = hold; }
    void clickSelect(EntityId e, bool ctrl, bool shift, const std::vector<EntityId>* order = nullptr);
    void deleteSelection();
    void duplicateSelection();
    void moveToFolder(const std::vector<EntityId>& entities, const std::string& folder);
    // Selected entities that show the same model as one Foliage entity (package me.rendering).
    bool convertToFoliage(const std::vector<EntityId>& entities);
    // Adds / removes the Static marker (package me.netcode) on edited entities (not on ServerOnly / ClientOnly ones).
    void setStatic(const std::vector<EntityId>& entities, bool isStatic);
    std::string newFolderName(const std::string& parent) const;
    // Where new entities go: the folder selected in the Hierarchy (or of the selected entity).
    std::string currentCreateFolder() const;
    void putInCurrentFolder(EntityId e);
    void drawEntityRow(World& world, EntityId e, const std::vector<EntityId>& order, bool showFolder);
    // Hangs the entities on `parent` (Attachment) where they are now; refuses loops.
    void attachEntities(const std::vector<EntityId>& entities, EntityId parent);
    void drawEntityContextMenu(EntityId e);
    void drawInspector();
    void drawEditEntityInspector(EntityId e);
    // Icon, name field, id and chips (server / client only, prefab, folder) of an entity.
    void drawEntityHeader(World& world, EntityId e, bool editable, const char* where);
    void drawPlayEntityInspector();
    void drawAssetInspector();
    void drawPrefabInspector();
    // Component editor shared by the scene, prefab and play inspectors (and event values in the
    // Events window: showSync = false). Returns true if changed.
    // How the inspector shows a field (degrees, color, enum, ...): core components, then packages.
    FieldWidget fieldWidget(const ComponentDesc& desc, const FieldDesc& field, const uint8_t* data);
    bool drawComponentFields(const ComponentDesc& desc, uint8_t* data, const uint8_t* serverData, bool readOnly, bool showSync = true);
    // Components of one entity with add/remove (scene + prefab). Returns true if changed.
    bool drawEditableComponents(World& world, EntityId e, const nlohmann::json* missing,
                                const std::function<void(const std::string&)>& removeMissing);
    bool addComponentList(World& world, EntityId e);  // the "Add component" choices
    // Below a Model's fields: no mesh (nothing is drawn), no material or a broken one (the error material), a mesh
    // that is not imported (the error mesh).
    void drawModelProblems(const Model& model);
    // A component's "..." menu (reset, copy / paste values, edit script, remove).
    bool drawComponentMenu(World& world, EntityId e, const ComponentDesc& desc, bool& remove);
    ui::Icon componentIcon(const std::string& name) const;
    std::filesystem::path scriptDeclaring(std::string_view typeName) const;  // .cs declaring a type ("" if none)
    // ---- C# editor extensions (ManagedEditor.cpp)
    void initManagedEditor();     // gives C# the editor's functions (before C# loads)
    void refreshManagedEditor();  // after C# (re)loaded: menus, toolbars, inspectors, field attributes
    void saveManagedWindows();    // which C# windows are open (reopened with the project)
    int32_t editorCall(int32_t op, int64_t a, int64_t b, const char* text);
    bool editorCallReady() const;
    void drawManagedWindows();
    std::vector<std::string> managedTopMenus() const;  // menus of their own ("MyGame/...")
    // C# ComponentInspector<T> for a component; `replaced`: draw no default fields.
    bool drawManagedInspector(World& world, EntityId e, const ComponentDesc& desc, bool& replaced);
    // C# ProjectSettingsPage (Project Settings window): true when it changed its section in `settings`.
    bool drawManagedSettingsPage(const std::string& page, ProjectSettings& settings);
    // C# field attributes ([Range], [Tooltip], [Header], [AssetType], ...) of a component's field.
    void applyManagedFieldHints(const ComponentDesc& desc, const FieldDesc& field, FieldWidget& widget) const;
    // A reference to a project file of the kinds in `mask` (AssetPicker.cpp). Returns true if changed.
    bool assetField(const char* id, uint64_t& value, uint32_t mask, bool readOnly = false);
    // The asset's thumbnail (or its kind's icon) in a rectangle of the current window.
    void drawAssetPicture(const AssetInfo* info, ImVec2 min, ImVec2 max, float rounding);
    void drawViewport();
    void drawViewportToolbar();
    void registerTransformTools();  // Move, Rotate, Scale: the first group of the Scene view's palette
    // C# [ToolbarItem("Scene" | "Game" | "Hierarchy" | "Project")] methods (ManagedEditor.cpp)
    void drawManagedToolbarItems(const char* toolbar);
    bool drawGizmo();
    // Game view (GameView.cpp): what the player sees through the active camera entity of a
    // client (play mode) or of the edited scene (edit mode). In play mode it has the input.
    void drawGameView();
    // Input actions (InputActionsWindow.cpp): Window > General > Input Actions
    void drawInputActionsWindow();
    bool controlPicker(const char* id, nlohmann::json& owner, const char* key, const std::string& actionType, bool compositePart,
                       bool modifierPart);
    void drawContentBrowser();
    void drawFolderTree(const std::filesystem::path& folder, const char* label);
    void drawContentGrid();
    void drawProjectLayoutWindow();  // Tools > Check Project Layout
    void drawContentContextMenu(const std::filesystem::path& folder);
    void drawCreateMenuItems(const std::filesystem::path& folder);
    void drawItemContextMenu(const std::filesystem::path& path);
    bool acceptMoveDrop(const std::filesystem::path& targetFolder);
    // Events window (EventsWindow.cpp)
    void drawEventsWindow();
    void updateEventTracing();  // tracing in play worlds while it records; "pause on emit"
    void drawPreferences();
    void drawAppearancePreferences();  // themes (ThemeEditor.cpp)
    std::filesystem::path themesFolder() const { return options_.userDir / "Themes"; }
    void applyThemeNamed(const std::string& name);
    void drawModals();
    void openModal(Modal modal) { requestedModal_ = modal; }

    // ---- tools for AI assistants / other programs (BuiltinTools.cpp, BuiltinToolsProject.cpp,
    // Screenshot.cpp); served by the MCP package me.mcp
    void registerBuiltinTools();
    void registerSceneTools();
    void registerAssetTools();
    void registerProjectTools();
    void registerPlayTools();
    void applyNetworkArgs(const ToolArgs& args);  // play_start / play_control: latencyMs, jitterMs, lossPercent
    bool drawNetConditions(const char* id, NetConditions& c);  // play settings: presets and sliders
    void registerManagedTools();  // [EditorTool] methods of C# (after every script build)
    void requireProject() const;  // throws ToolError when no project is open
    void requireEditMode() const;  // ... and when play mode runs
    World& toolWorld(const std::string& name);  // "edit", "server", "client0", ...
    std::filesystem::path projectPath(const std::string& relative, bool mustExist) const;  // inside the project, else ToolError
    void commitToolChange();  // one undo step per tool call
    std::string relativePath(const std::filesystem::path& path) const;  // "Assets/Scenes/Main.scene"
    // Screenshots of the scene view: requested by a tool, taken a few frames later.
    struct ScreenshotJob {
        ToolReply reply;
        int frames = 2;
        uint32_t maxWidth = 1024;
        bool game = false;  // the Game view instead of the Scene view
        bool restoreCamera = false;
        bool broughtToFront = false;  // its view's tab was brought to the front once
        EditorCamera savedCamera;
        std::string caption;
    };
    void updateScreenshots();
    // RGBA8 rows (width x height) as PNG, scaled down to at most maxWidth (the size it got in outWidth / outHeight)
    static std::string encodePng(const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height, uint32_t maxWidth, uint32_t& outWidth,
                                 uint32_t& outHeight, std::string* error);
    // PNG bytes of the Scene view's (target 0) or the Game view's image
    std::string captureView(render::SceneRenderer::TargetHandle target, uint32_t maxWidth, uint32_t& width, uint32_t& height, std::string* error);
    std::vector<ScreenshotJob> screenshots_;
    std::string focusTabRequest_;  // a window to bring to the front at the start of the next UI frame ("Game", "Viewport")
    // play_run: play mode watched for a while, then a summary (what was logged, what changed)
    struct PlayWatch {
        ToolReply reply;
        double startTime = 0;  // session time
        double seconds = 5;
        std::chrono::steady_clock::time_point wallDeadline;  // in case the game is paused or slowed down
        uint64_t logAfter = 0;    // console lines after this sequence number belong to the run
        uint64_t checkedSeq = 0;  // lines looked at for the conditions
        std::string untilLog;     // lower case
        std::string untilComponent;
        std::string untilWorld = "server";
        int64_t untilCount = 1;
        bool stopOnError = true;
        bool stopPlayAfter = false;
        int maxLogLines = 30;
        std::map<std::string, int64_t> countsBefore;  // server world: component -> entities
        struct ScheduledInput {
            double at = 0;          // seconds after the start of the run
            nlohmann::json step;    // like play_input's arguments
        };
        std::vector<ScheduledInput> inputs;  // sorted by `at`
        size_t nextInput = 0;
        std::vector<std::string> inputErrors;
    };
    // play_input / play_run inputs: one step ({action, mode, client, seconds, x, y}) for running play mode.
    // Returns a short description; throws ToolError on bad arguments.
    std::string applyPlayInput(const nlohmann::json& step);
    // play_pointer / play_run inputs with "pointer": the simulated mouse of a client (AgentTools.cpp)
    std::string applyPointer(const nlohmann::json& step);
    void updatePlayWatches();
    void finishPlayWatch(PlayWatch& watch, const std::string& reason);
    std::vector<PlayWatch> playWatches_;
    std::vector<std::string> managedTools_;   // names of the registered C# tools
    // the MCP server for AI assistants and its window (McpWindow.cpp)
    void startMcpServer();  // (re)starts with the settings (or stops when switched off)
    void updateMcpDiscovery();  // the project, mode, ... in the discovery files (project opened / closed)
    nlohmann::json discoveryInfo() const;
    void stopMcpServer();
    void applyMcpOptions();  // read-only mode, switched-off tools
    void drawMcpWindow();
    std::unique_ptr<mcp::McpServer> mcp_;
    std::string mcpError_;

    // ---- native code of project packages (PackageBuild.cpp)
    std::filesystem::path sdkCmakeDir() const;  // MultiEngineConfig.cmake of this engine ("" = none)
    static bool hasNativeSource(const PackageManifest& m);  // Packages/<id>/Native/CMakeLists.txt
    bool nativePackageOutdated(const PackageManifest& m) const;
    bool startPackageBuild(const std::vector<std::string>& ids);  // false: nothing to build, or a build runs already
    void buildOutdatedPackages();
    void onPackageBuildFinished(bool ok);
    void swapInRebuiltPackages();

    // ---- project settings, packages (ProjectSettingsWindow.cpp, PackageManager.cpp)
    void drawProjectSettings();
    // ---- maps (ProjectMaps.cpp)
    // The project's maps (Project Settings > Maps), read once and kept until invalidateMaps().
    // A project from before maps gets "Main" from its startup scene (in memory).
    const MapRegistry& projectMaps();
    void invalidateMaps() { mapsLoaded_ = false; }
    // Where the game starts: the default map's first scene ("" if there is none).
    std::string startupScenePath();
    // "Set as startup scene": the default map's first scene (a project from before maps: its startup scene).
    void setStartupScene(const std::string& scene);
    // Play mode: the project's maps (the open scene with its unsaved changes); startMap: the map of the open scene.
    std::vector<PlayMap> playMaps(std::string& startMap);
    void drawMapsSettings();  // Project Settings > Maps
    // Writes the maps being edited (new ones to Assets/Maps/) and the Maps section.
    bool saveMaps(std::vector<MapDefinition>& maps, const std::string& defaultMap, std::string* error);
    // Streaming maps: the map's cells (all, or a region) become the open scene; saving writes them per cell.
    bool openCells(const MapDefinition& map, const CellRegion* region);
    // Adds the entities of the open scene to a streaming map's cells (each into its cell).
    bool addSceneToCells(const MapDefinition& map);
    void drawCellsSection(const MapDefinition& map);  // Project Settings > Maps: the cells of a streaming map
    // Every cell's static models merged into one simplified mesh (Library/Imported), for far away.
    bool buildHlods(const MapDefinition& map);
    bool drawRendererFeatures(std::vector<RendererFeatureEntry>& list);  // Project Settings > Rendering
    bool drawShaderWarmup(ShaderWarmupSettings& s);  // Project Settings > Rendering > Shader Warmup
    // "Warm up now" / "Simulate first launch" of Shader Warmup (outside Play): runs in update()
    std::unique_ptr<render::GameWarmup> toolWarmup_;
    std::chrono::steady_clock::time_point toolWarmupStart_{};
    bool materialField(const char* label, uint64_t& assetId);            // a .mat / .shadergraph picker
    void drawPackageManager();
    void drawPackageDetails();
    void addPackageFromGit(const std::string& url);
    void addPackageFromFolder(const std::filesystem::path& folder);
    void removePackage(const std::string& id);
    void updatePackage(const std::string& id);
    void onPackagesInstalled();
    void importSample(const PackageManifest& m, const PackageSample& sample);
    // ---- the package registry (PackageManager.cpp, docs/design/package-registry.md)
    std::string registryUrl() const;  // the project's, or the engine's public registry
    void fetchRegistry();
    // Signing keys the registry revoked: a copy in the user's folder (revoked-keys.json, by registry) is used from the
    // moment a project opens, and is refreshed in the background when the project has signed packages.
    void useRevokedKeys();       // the copy for this project's registry -> PackageCatalog
    void checkRevokedKeys();     // asks for the registry's current list (the answer: updateRevokedKeys)
    void updateRevokedKeys();    // every frame: takes over a list that was just loaded
    void warnRevokedPackages();  // project packages signed with a revoked key that load no native library anyway
    // Downloads a version's archive from the package's Releases, checks its SHA-256 and signature (in the background),
    // then installs it into Packages/<id> (replacing an older version). False when it cannot start (`error` says why).
    bool installFromRegistry(const std::string& id, const std::string& version, std::string* error = nullptr);
    void clearPackageBuild(const std::string& folder);  // PackageBuild.cpp: forgets what was compiled from Packages/<folder>
    void updateRegistryInstall();  // every frame: finishes a download on the main thread
    void drawRegistryDetails(const std::string& id);

    // ---- build settings & run (BuildAndRun.cpp)
    void drawBuildSettings();
    void startGameBuild(bool runAfter, bool scriptsJustBuilt = false);
    void onGameBuildFinished(bool ok);
    void runServer();
    // flags: the client's graphics as command-line flags (EditorSettings::runClientGraphics); empty = the game's choice
    void runClient(const std::string& graphics = {});
    void stopGame();
    void rebuildEditorFromSource() { rebuildEngine(buildConfig()); }

    // ---- building C++ from the editor (BuildTools.cpp): the build tools found on this computer, the engine's own
    // rebuild with a restart, and the tools build_environment, engine_rebuild, packages_build
    struct BuildEnvironment {
        struct Tool {
            std::string name;    // "MSVC (C++ compiler)", "CMake", ...
            std::string detail;  // where it is, or what to do when it is missing
            bool found = false;
            bool needed = true;  // false: nice to have (Ninja)
        };
        std::vector<Tool> tools;
        bool checked = false;
        bool compiler = false, cmake = false, dotnet = false, sdk = false;
    };
    struct EngineRebuild {  // what the rebuild that restarted this editor did (read at start)
        bool happened = false;
        bool ok = false;
        std::string config, finished;
        std::vector<std::string> errors;
        std::filesystem::path log;
    };
    BuildEnvironment buildEnv_;
    EngineRebuild lastRebuild_;
    void checkBuildEnvironment();
    bool engineHasSources() const;  // a source checkout (build.bat), not an installed engine
    // Why the engine cannot be rebuilt from this editor now ("" = it can).
    std::string engineRebuildBlocker();
    void rebuildEngine(const std::string& config);  // closes the editor, builds, starts it again with the project
    void readEngineRebuildResult();
    nlohmann::json engineRebuildJson() const;
    void saveOrDiscardBeforeQuit(const std::string& unsaved);  // 'fail' / 'save' / 'discard' of editor_quit and engine_rebuild
    void drawBuildTools();
    void registerBuildTools();

    // ---- play mode: the Game view's input goes to the client it shows
    void updateGameInput();
    ClientHost* gameClient();  // the client the Game view shows (play mode), or null
    // The people on that client's screen (me/runtime/LocalPlayers.h): the others' views; returns the first one's part.
    CameraViewport gameViewPlayers(std::vector<render::ClientFrame::OtherView>& others);
    World* gameWorld();        // its world; in edit mode the edited scene
    render::SceneView currentSceneView();  // camera + lighting of the scene view right now
    bool overlayProject(Vec3 world, ImVec2& screen) const;  // false when behind or far off screen
    struct SceneIcon {  // a light, a camera or an entity without a model in the Scene view's overlay
        EntityId entity;
        ImVec2 screen;
    };
    std::vector<SceneIcon> sceneIcons_;  // drawn this frame, for picking
    // Entities that nothing renders (no Model, not a light or camera, not drawn by a package): a small icon at
    // their position, clickable like a light's (EditorViewport.cpp). Gizmos menu: "Show entity icons".
    void drawEntityIcons(World& world, ImDrawList* draw);
    // What lies inside a rectangle of the Scene view (box selection): models by the center of their bounds, the
    // others by their icon. Locked entities are left out.
    std::vector<EntityId> entitiesInRect(ImVec2 lo, ImVec2 hi) const;
    bool boxSelecting_ = false;
    ImVec2 boxStart_{0, 0};

    // ---- viewport helpers
    bool viewportRay(ImVec2 mouse, Vec3& origin, Vec3& direction) const;
    Vec3 groundPointUnder(ImVec2 mouse) const;
    Vec3 placementPoint() const;  // in front of the camera, on the ground
    EntityId pick(ImVec2 mouse) const;
    // The nearest hit of EditorPackage::raycastScene over every package (terrains, ...).
    bool packageRaycast(Vec3 origin, Vec3 direction, float& distance, EntityId& entity) const;
    void focusOn(EntityId e);

    // ---- state
    render::AppWindow* app_ = nullptr;
    SDL_Window* window_ = nullptr;
    rhi::Device* ctx_ = nullptr;
    std::unique_ptr<render::SceneRenderer> sceneRenderer_;  // the scene view's renderer
    render::SceneRenderer* scene_ = nullptr;
    std::unique_ptr<Thumbnails> thumbnails_;  // content browser pictures (null if they failed to start)
    EditorOptions options_;
    EditorSettings settings_;
    std::filesystem::path settingsFile_;
    bool quit_ = false;
    float quitAfter_ = 0.0f;  // editor_quit: closes after its answer has gone out

    // tools (before the packages: destroyed after them)
    EditorToolRegistry tools_;
    EditorScenePalette palette_;  // the Scene view's tools (ScenePalette.cpp, EditorViewport.cpp)

    // packages
    PackageSet packages_;
    std::vector<ActivePackage> editorPackages_;
    std::vector<std::string> packageWarnings_;
    bool packagesDirty_ = false;  // reload requested (applied between frames)

    // the built-in code editor (+ the C# language server it runs for the project)
    CodeEditor codeEditor_;

    // git: operations with no project (clone, init of new projects); the project's git is a module
    GitClient git_;

    // builds on worker threads (BuildService.h): the scripts, the game, native packages; the games started after
    BuildService build_;
    bool newProjectGit_ = true;
    int newProjectGameType_ = 0;  // GameType of a new project

    // no project open
    char cloneUrl_[512] = {};

    // project
    bool projectOpen_ = false;
    Project project_;
    AssetDatabase assets_;
    std::unique_ptr<ManagedModule> managedModule_;  // the CLR stays loaded for the whole process
    std::mutex managedMutex_;                       // databaseRequest() runs on module worker threads
    // selection: entities or a file (SelectionService.h)
    SelectionService selection_;
    // the edited scene as a document (SceneService.h); edit_ is its model: the world, the undo steps
    SceneService scenes_{selection_};
    EditScene& edit_ = scenes_.scene();

    // play mode (PlayService.h): the session, its settings, time control, the viewed world
    PlayService play_;
    MapRegistry maps_;
    bool mapsLoaded_ = false;
    // Project Settings > Maps: the maps being edited (written when an edit is finished)
    struct MapsPage {
        bool loaded = false;
        std::vector<MapDefinition> maps;
        std::string defaultMap;
        std::string selected;
        bool dirty = false;
        // the cell map of the selected streaming map
        std::string indexOf;  // which map's index is loaded ("" = none)
        CellIndex index;
        CellRegion region{{0, 0}, {0, 0}};
        bool dragging = false;
        CellCoord dragStart;
    } mapsPage_;
    // Window > Server > Instances on a dedicated server: its admin channel (the token stays in memory)
    struct DedicatedServer {
        bool show = false;  // the window shows it instead of play mode
        bool connected = false;
        char host[128] = "127.0.0.1";
        int port = 7780;
        char token[128] = "";
        nlohmann::json status;  // the last answer to "status"
        std::string error;
        std::future<nlohmann::json> request;  // on its way (one at a time)
        bool requestIsStatus = false;
        std::vector<nlohmann::json> queued;   // commands from the window, sent one by one
        std::chrono::steady_clock::time_point nextPoll{};
    } dedicated_;
    bool streamingOverlay_ = true;        // Game view: the cells of a streaming map (Play Settings)
    bool interpolate_ = true;
    InputState playInput_{};      // the Game view's keyboard / mouse / gamepad
    render::InputCollector gameInput_;
    ClientHost* inputClient_ = nullptr;
    // Shift+Esc, or the editor's window lost the keyboard: the game has no input until a click into the view
    bool gameReleased_ = false;
    bool gameHovered_ = false;  // the cursor is over the Game view's image (a free cursor's clicks and wheel count there only)
    void releaseGameInput();    // the keyboard and mouse are the editor's again (GameView.cpp)
    void applyGameCursor();     // the cursor follows what the game asked for, inside the Game view
    // True for an event only the game gets while the Game view has the input: ImGui never sees it
    bool gameTakesEvent(const SDL_Event& event) const;

    // Game view
    int gameClient_ = 0;  // which client it shows (0-based)
    render::SceneRenderer::TargetHandle gameTarget_ = 0;
    uint64_t gameTexture_ = 0;  // ImGui texture (uiAddTexture)
    rhi::TextureView gameTextureView_ = {};
    ImVec2 gameOrigin_{0, 0};
    ImVec2 gameSize_{0, 0};
    ImVec2 requestedGameSize_{640, 360};
    bool gameVisible_ = false;  // drawn this frame (hidden tabs are not rendered)
    bool gameFocused_ = false;
    int gameAspect_ = 0;        // 0 free, 1 16:9, 2 16:10, 3 4:3, 4 21:9
    render::ClientFrame frame_;  // the frame's steps; the Game view's camera, cut, items and drawing
    // Play: the shader warm-up of the Game view (its map's materials, docs/design/pipeline-cache.md) and the
    // material pipelines made during gameplay (Shader Warmup > Record Keys: ProjectSettings/PipelineKeys.txt at Stop)
    std::unique_ptr<render::GameWarmup> playWarmup_;
    std::vector<render::SceneRenderer::PipelineRecipe> playRecipes_;
    // ... and the prefabs the game spawned from code, per map (ProjectSettings/SpawnedPrefabs.txt at Stop)
    static void recordSpawn(const World& world, AssetId prefab);  // scene::setPrefabSpawnObserver (the server's threads)
    static std::mutex playSpawnsMutex_;
    static std::vector<render::SpawnedPrefab> playSpawns_;
    ImGuiID sceneDockId_ = 0;  // the Game view opens as a tab next to the Scene view

    // Input actions window
    int inputMap_ = 0;
    int inputAction_ = -1;
    int inputBinding_ = -1;  // -1: the action itself is selected
    bool inputSettingsDirty_ = false;
    bool listening_ = false;    // "Listen": the next control pressed goes to the binding
    std::string heardControl_;
    char controlFilter_[64] = {};

    // Hierarchy and Scene view requests
    char hierarchyFilter_[64] = {};
    bool focusRequested_ = false;
    bool renameEntityRequested_ = false;
    // Hierarchy (Hierarchy.cpp): folders, grouping
    int hierarchyGroup_ = 0;                     // 0 folders, 1 prefab, 2 kind, 3 none
    std::string hierarchyFolder_;                // the selected folder (new entities go there)
    bool hierarchyFolderSelected_ = false;
    std::string renamingFolder_;
    char folderNameBuffer_[128] = {};
    bool folderRenameFocus_ = false;
    int setAllFoldersOpen_ = -1;  // -1 keep, 0 collapse, 1 expand (applied for one frame)
    bool showHiddenEntities_ = false;
    render::SceneRenderer::ShadowDebugView sceneShadowDebug_ = render::SceneRenderer::ShadowDebugView::None;  // Scene view > Draw mode
    // themes (Preferences > Appearance)
    float dpiScale_ = 1.0f;
    std::vector<ui::Theme> themes_;
    ui::Theme themeDraft_;        // being edited (applied live)
    bool themeEdited_ = false;    // the draft differs from the saved theme
    char themeName_[64] = {};

    // prefab inspector
    std::unique_ptr<World> prefabWorld_;
    EntityId prefabEntity_ = kInvalidEntity;
    nlohmann::json prefabMissing_;
    nlohmann::json prefabData_;  // the whole file: its other entities and links are written back as they were
    std::filesystem::path prefabFile_;
    bool prefabChanged_ = false;

    // prefab instances: resolved prefabs (nested ones brought up to date), what the inspector marks
    scene::PrefabLibrary prefabs_{[this](AssetId id) {
                                      const AssetInfo* info = assets_.find(id);
                                      return info && info->type == AssetType::Prefab ? info->path : std::filesystem::path();
                                  },
                                  [this](nlohmann::json& prefab) { normalizePrefab(prefab); }};
    float prefabCheckTimer_ = 0;
    const nlohmann::json* inspectorPrefab_ = nullptr;  // drawComponentFields: the prefab components of the entity shown
    bool inspectorPrefabRoot_ = false;                 // its position and rotation are its own (root, attached)
    std::string prefabApplyComponent_, prefabApplyField_;  // "Apply to prefab" chosen on a field (done after drawing)
    uint64_t prefabListsRevision_ = ~0ull;             // the instance bar's lists, worked out once per scene change
    EntityId prefabListsEntity_ = kInvalidEntity;
    nlohmann::json prefabLists_;                       // the instance's entities as saved (with their links)

    // content browser
    std::filesystem::path contentFolder_;
    char contentFilter_[64] = {};
    std::filesystem::path renaming_;
    char renameBuffer_[256] = {};
    bool renameFocus_ = false;
    float tileSize_ = 84.0f;
    bool contentListView_ = false;
    int contentKind_ = -1;  // AssetType shown (search), -1 = all
    std::vector<LayoutIssue> layoutIssues_;
    double layoutCheckedAt_ = -10.0;
    std::future<ProjectScan> projectScan_;  // files changed outside the editor, looked for on a worker
    bool projectScanWanted_ = false;        // the window got focus back since the last one started
    uint64_t projectFilesStamp_ = 0;        // of the files the editor last took over (0: not yet)
    std::future<std::vector<LayoutIssue>> layoutCheck_;  // the periodic check, on a worker
    std::string assetFilter_;  // asset / component picker popups
    bool assetPickerGrid_ = true;
    nlohmann::json componentClipboard_;  // Copy values / Paste values of a component
    // C# editor extensions (ManagedEditor.cpp)
    struct ManagedMenuItem {
        std::string path;
        bool window = false;
        bool editModeOnly = false;
    };
    std::vector<ManagedMenuItem> managedMenus_;
    void runManagedMenuItem(const std::string& path);
    std::unordered_set<std::string> managedToolbars_;
    std::unordered_set<std::string> managedInspectors_;
    struct ManagedSettingsPage {
        std::string name;     // in the list of pages
        std::string section;  // ProjectSettings/<section>.json
    };
    std::vector<ManagedSettingsPage> managedSettingsPages_;
    nlohmann::json managedFieldHints_ = nlohmann::json::object();
    bool managedWindowsRestored_ = false;

    // viewport
    EditorCamera camera_;
    uint64_t viewportTexture_ = 0;  // ImGui texture (uiAddTexture)
    bool viewportActive_ = false;  // hovered or focused (keyboard goes to the controlled player)
    ImVec2 viewportSize_{0, 0};
    ImVec2 requestedViewportSize_{640, 360};
    ImVec2 viewportOrigin_{0, 0};
    render::Mat4 lastViewProj_;
    render::SceneView frameView_;     // camera of this frame, fixed before the overlays are drawn
    bool frameViewValid_ = false;
    bool sceneVisible_ = false;       // the Scene view was drawn this frame (hidden tabs are not rendered)
    double editorTime_ = 0.0;         // seconds since start (shader Time node in the scene view)
    std::vector<render::DrawItem> drawItems_;
    std::vector<DrawRef> drawn_;
    bool flying_ = false;
    int gizmoOperation_ = 0;  // 0 move, 1 rotate, 2 scale (the palette's transform tool last used)
    bool gizmoLocal_ = false;
    bool snap_ = false;
    float snapMove_ = 1.0f, snapAngle_ = 15.0f, snapScale_ = 0.1f;
    bool gizmoWasUsing_ = false;
    bool undoHeld_ = false;  // EditorContext::holdUndoStep: a package's drag in the scene view

    // project settings / package manager windows
    std::string settingsPage_ = "Player";
    bool projectSettingsDirty_ = false;
    std::string selectedPackage_;
    char packageUrl_[512] = {};
    PackageRegistryIndex registryIndex_;
    std::string registryStatus_;
    std::string registryLoadedFrom_;  // URL of registryIndex_
    std::atomic<int> registryState_{0};  // 0 idle, 1 loading, 2 done
    std::thread registryThread_;
    std::mutex registryMutex_;
    struct RegistryInstall {
        std::thread thread;
        std::atomic<int> state{0};  // 0 idle, 1 downloading and checking, 2 done (main thread finishes it)
        std::string id, version, publicKey, status;
        bool ok = false;
        std::filesystem::path work, folder;  // Library/PackageDownloads/<id>-<version>, the checked package folder in it
        std::vector<std::function<void(bool ok, const std::string& status)>> waiters;  // packages_install (MCP)
    } registryInstall_;
    bool revokedKeysWanted_ = false;                // checkRevokedKeys waits for a load that is running
    std::atomic<bool> revokedKeysLoaded_{false};    // registryIndex_ is new: updateRevokedKeys looks at its list
    std::vector<std::function<void()>> registryWaiters_;  // packages_registry (MCP): called once the index is loaded
    std::string registryVersionChoice_;  // the version picked in the details of a registry package
    std::string languageCode_;  // Preferences: new translation file
    std::string languageName_;

    // modals
    Modal requestedModal_ = Modal::None;
    bool dotNetSdkShown_ = false;  // the dialog about a missing .NET SDK opens once, not at every automatic build
    CreateKind createKind_ = CreateKind::Folder;
    ScriptKind createScriptKind_ = ScriptKind::Component;
    std::filesystem::path createFolder_;
    char nameBuffer_[128] = {};
    std::filesystem::path deleteTarget_;
    char newProjectName_[64] = "MyGame";
    char newProjectLocation_[512] = {};

    // OS dialogs (callbacks may come from another thread)
    std::mutex dialogMutex_;
    std::vector<std::pair<DialogKind, std::vector<std::string>>> dialogResults_;
    DialogRequest dialogRequests_[kDialogKinds];
    std::string dialogDefault_;

    float fps_ = 0;  // the status bar's frame rate (smoothed)

    // events window
    int eventsWorld_ = -1;  // play world index; -1 = the one in the scene view
    bool eventsRecording_ = true;
    bool eventsAutoScroll_ = true;
    bool eventsScrollToSelection_ = false;
    int eventsCapacity_ = 5000;
    char eventsFilter_[96] = {};
    uint32_t eventsSelectedType_ = 0;    // type hash (same in every world); 0 = all
    uint64_t eventsSelectedRecord_ = 0;  // trace record id
    std::unordered_set<uint32_t> eventsHidden_;  // type hashes left out of the log
    std::unordered_set<uint32_t> eventsBreak_;   // type hashes that pause play mode when emitted
    std::unordered_map<uint32_t, std::vector<uint8_t>> eventsDraft_;  // "Send" values per type
    std::vector<uint64_t> eventsSeen_;  // per play world: newest trace id checked for "pause on emit"

    // ui
    bool layoutBuilt_ = false;
    bool forceLayout_ = false;
    bool showDemo_ = false;

    // ---- panels that are classes of their own (PanelContext.h): they get the services, not the editor
    PanelContext panels_{selection_, scenes_, play_, build_, agent_, {}, {}, {}};
    ConsolePanel console_{panels_};
    NetworkPanel network_{panels_};
    PrefsPanel prefs_{panels_};
};

}  // namespace me::editor
