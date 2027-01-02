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
#include "AiAssistantsPanel.h"
#include "AssetPicker.h"
#include "BuildService.h"
#include "BuildSettingsPanel.h"
#include "ConsolePanel.h"
#include "ContentBrowserPanel.h"
#include "EditScene.h"
#include "EditorCamera.h"
#include "EditorOptions.h"
#include "EditorSettings.h"
#include "EngineUpdate.h"
#include "EventsPanel.h"
#include "FontFiles.h"
#include "GameBuild.h"
#include "GameViewPanel.h"
#include "HierarchyPanel.h"
#include "HistoryPanel.h"
#include "InputActionsPanel.h"
#include "InspectorPanel.h"
#include "InstancesPanel.h"
#include "MapService.h"
#include "MapsPanel.h"
#include "NetworkPanel.h"
#include "PackageManagerPanel.h"
#include "PanelContext.h"
#include "PlayService.h"
#include "PlaySettingsPanel.h"
#include "PreferencesPanel.h"
#include "PrefabService.h"
#include "PrefsPanel.h"
#include "ProjectLayout.h"
#include "ProjectLayoutPanel.h"
#include "ProjectScan.h"
#include "ProjectSettingsPanel.h"
#include "ProjectTools.h"
#include "SceneEditing.h"
#include "DocumentRecovery.h"
#include "SceneService.h"
#include "SceneViewPanel.h"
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
#include "me/render/Fonts.h"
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
    void requestQuit();  // asks to save first (scripts, the windows that edit a file, the scene)
    bool wantsQuit() const { return quit_; }
    int exitCode() const { return exitCode_; }
    void onFocusGained();  // looks for files changed outside the editor, on a worker (pollProjectScan)
    void onFileDropped(const char* path);
    std::string title() const;
    // "Debug" or "Release": how this editor was compiled. Shown where the user and tools look (the window's title for
    // Debug, About, project_info, editor_state, the instance file) and what packages and the editor's own rebuild use.
    static const char* buildConfig();
    // Crash handler: writes an emergency copy of the unsaved scene (best effort).
    void writeRecoveryCopy() noexcept {
        scenes_.writeRecoveryCopy();
        recovery_.writeCopies();
    }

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
    ClientHost* gameViewClient() override { return game_.shownClient(); }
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
    std::map<std::filesystem::path, std::unique_ptr<SnapshotUndo>> assetUndo_;
    std::map<std::string, std::unique_ptr<SnapshotUndo>> managedUndo_;  // C# windows by type name

    enum class Modal { None, NewProject, CreateItem, Delete, SaveSceneAs, Unsaved, CloneProject, AddPackage, About, Recovery, BuildTools, DotNetSdk, UnsavedDocuments, EngineUpdate };
    enum class CreateKind { Folder, Scene, Prefab, Script };
    enum class DialogKind { OpenProject, ProjectLocation, ImportFiles, OpenScene, PackageFolder, InterfaceFont, CodeFont };
    static constexpr int kDialogKinds = 7;
    using GameLog = BuildService::GameLog;  // server / client started from the editor (BuildService.h)
    using RunningGame = BuildService::RunningGame;
    void registerBuiltClientTools();  // AgentTools.cpp
    struct DialogRequest {
        EditorApp* app;
        DialogKind kind;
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
    void addEditorPackage(const std::string& id, const std::function<std::unique_ptr<EditorPackage>()>& create);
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
    // The windows of packages that edit a file (AssetDocument.h): graphs, clips, sounds, UI documents.
    void runOrAskToSaveDocuments(std::function<void()> action);
    DocumentRecovery recovery_;  // copies of their unsaved changes, offered back after a crash
    std::function<void()> afterDocuments_;  // what waits for that question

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


    void openPrefab(const std::filesystem::path& file);  // edit it in the Scene view (parts, nested prefabs)

    // ---- play mode (PlayService.h: the session, pause / step, which world is viewed)
    void startPlay();
    void stopPlay();
    // The worlds to look at (server instances, clients): the items of the Hierarchy's and Scene view's menu.
    void drawPlayWorldItems();
    void registerServerTools();  // list_instances, transfer_player, create_instance, close_instance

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
    // ---- newer releases of the engine (EngineUpdateUi.cpp)
    static constexpr std::chrono::seconds kEngineUpdateAge = std::chrono::hours(1);  // GitHub is asked again after this
    EngineUpdateCheck engineUpdates_;
    std::string engineUpdateLogged_;  // the version the Console told about
    void checkEngineUpdates(std::chrono::seconds maxAge);
    void pollEngineUpdates();
    const EngineRelease* engineUpdateNews() const;  // the newest release to tell about (null: none, or the user dismissed it)
    void openEngineUpdates();  // the dialog, with a new check
    void drawEngineUpdate();
    nlohmann::json engineUpdateJson() const;  // for project_info; null: nothing newer
    std::vector<std::string> projectNativePackages() const;

    // ---- panels
    void drawStartScreen();
    // Runs Engine.Tools (api, api-overview, docs) for a tool call on a worker thread, with the engine folder and the
    // open project; format turns its exit code and output into the answer.
    ToolResult runEngineTools(ToolCall& call, std::vector<std::string> args, std::function<ToolResult(int exitCode, const std::string& output)> format);
    // The files AI assistants read that the editor keeps up to date: Library/AI/api-overview.md (and AGENTS.md's
    // generated part). Project open, packages changed, game type changed.
    void refreshAiFiles();
    bool aiFilesDirty_ = false;  // refreshAiFiles on the next frame (Player > Game type / Start mode changed)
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
    // C# [ToolbarItem("Scene" | "Game" | "Hierarchy" | "Project")] methods (ManagedEditor.cpp)
    void drawManagedToolbarItems(const char* toolbar);
    void drawCreateMenuItems(const std::filesystem::path& folder);
    void drawModals();
    void openModal(Modal modal) { requestedModal_ = modal; }

    // ---- tools for AI assistants / other programs (BuiltinTools.cpp, BuiltinToolsProject.cpp,
    // Screenshot.cpp); served by the MCP package me.mcp
    void registerBuiltinTools();
    void registerSceneTools();
    void registerAssetTools();
    void registerProjectTools();
    void registerEngineUpdateTools();  // EngineUpdateUi.cpp
    void registerPlayTools();
    void applyNetworkArgs(const ToolArgs& args);  // play_start / play_control: latencyMs, jitterMs, lossPercent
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
        int sharpFrames = 300;  // more of them at most while textures around the camera get sharper (texture streaming)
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

    // ---- native code of project packages (PackageBuild.cpp)
    std::filesystem::path sdkCmakeDir() const;  // MultiEngineConfig.cmake of this engine ("" = none)
    static bool hasNativeSource(const PackageManifest& m);  // Packages/<id>/Native/CMakeLists.txt
    bool nativePackageOutdated(const PackageManifest& m) const;
    bool startPackageBuild(const std::vector<std::string>& ids);  // false: nothing to build, or a build runs already
    void buildOutdatedPackages();
    void onPackageBuildFinished(bool ok);
    void swapInRebuiltPackages();

    // ---- project settings, packages (ProjectSettingsWindow.cpp, PackageManager.cpp)
    // ---- the package registry (PackageManager.cpp, docs/design/package-registry.md)
    void clearPackageBuild(const std::string& folder);  // PackageBuild.cpp: forgets what was compiled from Packages/<folder>

    // ---- build settings & run (BuildAndRun.cpp)
    void startGameBuild(bool runAfter, bool scriptsJustBuilt = false);
    void onGameBuildFinished(bool ok);
    void runServer();
    void runWebGame();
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
    // 'fail' / 'save' / 'discard' of the tools that leave the project: saves, or throws a ToolError naming what is unsaved.
    void saveOrRefuseUnsaved(const std::string& unsaved);
    void saveOrDiscardBeforeQuit(const std::string& unsaved);  // 'fail' / 'save' / 'discard' of editor_quit and engine_rebuild
    void drawBuildTools();
    void registerBuildTools();

    ClientHost* gameClient();  // the client the Game view shows (play mode), or null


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
    // The background's editor closes itself when no assistant uses it (AgentMode.cpp, UnusedEditor.h).
    void updateUnused();
    bool closeUnused(UnusedEditor::Close why);
    void readQuitLimits();
    bool keepRecovery_ = false;  // it does: the copies of what is unsaved stay for the next start
    std::chrono::steady_clock::time_point unusedChecked_{}, quitLimitsRead_{};
    nlohmann::json takenBack_;  // project_info: what such an editor had left unsaved and is back, unsaved
    void checkRecovery();       // after a project was opened
    // An assistant may close the user's own editor only when the user asked for it: throws a ToolError otherwise.
    bool usersEditor() const;

    // tools (before the packages: destroyed after them)
    EditorToolRegistry tools_;
    EditorScenePalette palette_;  // the Scene view's tools (ScenePalette.cpp, SceneView.cpp)

    // packages
    PackageSet packages_;
    std::vector<ActivePackage> editorPackages_;
    std::vector<std::string> packageWarnings_;
    bool packagesDirty_ = false;  // reload requested (applied between frames)
    bool scriptsAfterReload_ = false;  // ... and the scripts built after it

    // the built-in code editor (+ the C# language server it runs for the project)
    CodeEditor codeEditor_;

    // git: operations with no project (clone, init of new projects); the project's git is a module
    GitClient git_;

    // builds on worker threads (BuildService.h): the scripts, the game, native packages; the games started after
    BuildService build_;
    bool newProjectGit_ = true;
    int newProjectGameType_ = 0;  // GameType of a new project
    std::vector<ProjectPreset> projectPresets_;  // ProjectPresets.h; read when the dialog opens
    int newProjectPreset_ = 0;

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
    // what is done with the selected entities (SceneEditing.h): the Hierarchy, the Scene view, menus and tools
    SceneEditing editing_{*this, scenes_, selection_, play_};
    // prefab instances and nested prefabs (PrefabService.h, PrefabEditing.cpp)
    PrefabService prefabs_{*this, scenes_, selection_, play_};
    // the project's maps (MapService.h, ProjectMaps.cpp)
    MapService maps_{project_, assets_, scenes_, selection_};
    render::ClientFrame frame_;  // the frame's steps; the Game view's camera, cut, items and drawing
    // Play: the shader warm-up of the Game view (its map's materials, docs/design/pipeline-cache.md) and the
    // material pipelines made during gameplay (Shader Warmup > Record Keys: ProjectSettings/PipelineKeys.txt at Stop)
    std::unique_ptr<render::GameWarmup> playWarmup_;
    std::vector<render::SceneRenderer::PipelineRecipe> playRecipes_;
    // ... and the prefabs the game spawned from code, per map (ProjectSettings/SpawnedPrefabs.txt at Stop)
    static void recordSpawn(const World& world, AssetId prefab);  // scene::setPrefabSpawnObserver (the server's threads)
    static std::mutex playSpawnsMutex_;
    static std::vector<render::SpawnedPrefab> playSpawns_;

    std::future<ProjectScan> projectScan_;  // files changed outside the editor, looked for on a worker
    bool projectScanWanted_ = false;        // the window got focus back since the last one started
    uint64_t projectFilesStamp_ = 0;        // of the files the editor last took over (0: not yet)
    std::string assetFilter_;  // component / entity picker popups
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
    std::vector<ProjectSettingsPanel::ManagedPage> managedSettingsPages_;
    nlohmann::json managedFieldHints_ = nlohmann::json::object();
    bool managedWindowsRestored_ = false;

    double editorTime_ = 0.0;  // seconds since start (shader Time node in the Scene view)
    bool undoHeld_ = false;  // EditorContext::holdUndoStep: a package's drag in the scene view

    // project settings / package manager windows
    char packageUrl_[512] = {};  // the dialog "Package from git URL"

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

    // ui
    bool layoutBuilt_ = false;
    bool forceLayout_ = false;
    int frontTabsIn_ = 0;  // frames until the default layout's front tabs are chosen (0: nothing to do)
    bool showDemo_ = false;

    // ---- panels that are classes of their own (PanelContext.h): they get the services, not the editor
    PanelContext panels_{.editor = *this, .selection = selection_, .scenes = scenes_, .editing = editing_, .maps = maps_, .play = play_, .build = build_,
                         .agent = agent_, .settings = settings_, .options = options_};
    void setupPanels();  // what they ask the editor to do (PanelHosts.cpp)
    AiAssistantsPanel aiAssistants_{panels_, tools_};
    AssetPicker assetPicker_{panels_};  // the asset fields of the Inspector and of C# windows
    BuildSettingsPanel buildSettings_{panels_};
    ConsolePanel console_{panels_};
    EventsPanel events_{panels_};
    GameViewPanel game_{panels_, frame_};
    HierarchyPanel hierarchy_{panels_};
    HistoryPanel history_{panels_};
    InputActionsPanel inputActions_{panels_};
    InspectorPanel inspector_{panels_, assetPicker_, prefabs_};
    InstancesPanel instances_{panels_};
    MapsPanel mapsPanel_{panels_, assetPicker_};
    NetworkPanel network_{panels_};
    PackageManagerPanel packageManager_{panels_, git_};
    PlaySettingsPanel playSettings_{panels_};
    PreferencesPanel preferences_{panels_, codeEditor_};
    PrefsPanel prefs_{panels_};
    ProjectLayoutPanel projectLayout_{panels_};
    ContentBrowserPanel content_{panels_, projectLayout_};
    ProjectSettingsPanel projectSettings_{panels_, mapsPanel_, assetPicker_};
    SceneViewPanel sceneView_{panels_, palette_};
};

}  // namespace me::editor
