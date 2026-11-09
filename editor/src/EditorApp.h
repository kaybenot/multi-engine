#pragma once
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <volk.h>

#include "EditScene.h"
#include "EditorCamera.h"
#include "EditorSettings.h"
#include "GameBuild.h"
#include "Git.h"
#include "Platform.h"
#include "ProjectTools.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Input.h"
#include "me/render/AppWindow.h"
#include "me/render/WorldView.h"
#include "me/runtime/PlaySession.h"
#include "me/runtime/Project.h"

struct SDL_Window;

namespace me {
class ManagedModule;
}

namespace me::editor {

struct EditorOptions {
    std::filesystem::path engineDir;   // engine source folder: templates/, build.bat
    std::filesystem::path managedDir;  // bin/managed (Engine.Managed.dll)
    std::filesystem::path shaderDir;   // compiled shaders
    std::filesystem::path binDir;      // folder of editor.exe (GameServer / GameClient are next to it)
    std::filesystem::path userDir;     // per-user settings (AppData)
    std::filesystem::path project;     // project to open at start (optional; else the hub)
};

// The editor. ECS workflow: entities are ids with components (pure data, defined in C# as
// [Component] structs); behaviour lives in systems. So the scene is edited as "which entities
// exist, with which components and values" and the inspector is generated from component
// metadata. Spawners, player starts and other server logic are just entities with components
// (marked ServerOnly) that server systems read.
//
// Play mode serializes the edited scene into a fresh server world and starts N clients; the
// edited scene itself is never touched by play mode.
class EditorApp {
public:
    EditorApp();
    ~EditorApp();

    bool init(render::AppWindow& window, const EditorOptions& options);
    void shutdown();

    void update(float dt);
    void beginUiFrame();
    void drawUi();
    void renderScene(VkCommandBuffer cmd, uint32_t frameIndex);

    void requestQuit();  // asks to save first
    bool wantsQuit() const { return quit_; }
    void onFocusGained();
    void onFileDropped(const char* path);
    std::string title() const;

private:
    enum class Modal { None, NewProject, CreateItem, Delete, SaveSceneAs, Unsaved, CloneProject };
    enum class CreateKind { Folder, Scene, Prefab, Script };
    enum class DialogKind { OpenProject, ProjectLocation, ImportFiles };
    struct RunningGame {  // server / client started from the editor
        std::string label;
        std::unique_ptr<ChildProcess> process;
        bool server = false;
    };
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

    // ---- project
    bool openProject(const std::filesystem::path& folder);
    void closeProject();
    void loadManagedModule();
    void rebuildTypes();
    void saveSettings();
    void writeEngineProps();  // Library/Engine.props: where this machine's engine is

    // ---- scenes
    void newScene();
    bool openScene(const std::filesystem::path& file);
    bool saveScene();  // asks for a name when the scene has no file yet
    void runOrAskToSave(std::function<void()> action);
    std::string sceneDisplayName() const;

    // ---- scripts
    void startScriptBuild();
    void pollScriptChanges(float dt);
    void onScriptBuildFinished(bool ok);
    std::filesystem::file_time_type newestScriptTime() const;
    bool scriptsOutdated() const;

    // ---- assets
    void refreshAssets();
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
    bool inAssets(const std::filesystem::path& path) const;
    void showOpenDialog(DialogKind kind);
    void processDialogResults();
    static void dialogCallback(void* userdata, const char* const* files, int filter);

    // ---- prefab editing (inspector)
    void loadPrefabForEditing(const std::filesystem::path& file);
    void savePrefabIfChanged();

    // ---- play mode
    void startPlay();
    void stopPlay();
    World* playWorld(int index);  // 0 = server, 1.. = client (index - 1)
    ClientHost* playClient(int index);
    std::string playWorldName(int index) const;
    int playWorldCount() const;
    World* viewedWorld();  // play world being looked at, or the edit world

    // ---- panels
    void drawMainMenu();
    void drawDockLayout();
    void drawHub();
    void drawPlaySettings();
    void drawHierarchy();
    void drawEditHierarchy();
    void drawPlayHierarchy();
    void drawInspector();
    void drawEditEntityInspector(EntityId e);
    void drawPlayEntityInspector();
    void drawAssetInspector();
    void drawPrefabInspector();
    // Component editor shared by the scene, prefab and play inspectors. Returns true if changed.
    bool drawComponentFields(const ComponentDesc& desc, uint8_t* data, const uint8_t* serverData, bool readOnly);
    // Components of one entity with add/remove (scene + prefab). Returns true if changed.
    bool drawColliderTools(World& world, EntityId e);  // "fit to model"
    void drawColliderShapes(ImDrawList* draw);  // wireframes in the scene view
    bool drawEditableComponents(World& world, EntityId e, const nlohmann::json* missing,
                                const std::function<void(const std::string&)>& removeMissing);
    void drawViewport();
    void drawViewportToolbar();
    bool drawGizmo();
    void drawContentBrowser();
    void drawFolderTree(const std::filesystem::path& folder, const char* label);
    void drawContentGrid();
    void drawContentContextMenu(const std::filesystem::path& folder);
    void drawItemContextMenu(const std::filesystem::path& path);
    bool acceptMoveDrop(const std::filesystem::path& targetFolder);
    void drawNetworkPanel();
    void drawConsole();
    void drawPreferences();
    void drawModals();
    void openModal(Modal modal) { requestedModal_ = modal; }
    void handleShortcuts();

    // ---- version control (git)
    void drawVersionControl();
    void drawGitChanges();
    void drawGitHistory();
    void drawGitBranches();
    void drawGitRemote();
    void initRepository(const std::filesystem::path& root, bool commit);
    void commitChanges(bool push);
    void pushCurrentBranch();

    // ---- build & run
    void drawBuildWindow();
    void startGameBuild(bool runAfter, bool scriptsJustBuilt = false);
    void onGameBuildFinished(bool ok);
    void runServer();
    void runClient();
    void stopGame();
    void rebuildEditorFromSource();

    // ---- play mode: controlling a player from the viewport
    void updatePlayInput(bool viewportActive);
    bool controllingPlayer();

    // ---- viewport helpers
    bool viewportRay(ImVec2 mouse, Vec3& origin, Vec3& direction) const;
    Vec3 groundPointUnder(ImVec2 mouse) const;
    Vec3 placementPoint() const;  // in front of the camera, on the ground
    EntityId pick(ImVec2 mouse) const;
    void focusOn(EntityId e);
    void sampleStats(float dt);

    // ---- state
    render::AppWindow* app_ = nullptr;
    SDL_Window* window_ = nullptr;
    render::VulkanContext* ctx_ = nullptr;
    render::SceneRenderer* scene_ = nullptr;
    EditorOptions options_;
    EditorSettings settings_;
    std::filesystem::path settingsFile_;
    bool quit_ = false;

    // version control
    GitClient git_;
    char commitMessage_[2048] = {};
    std::vector<std::string> unchecked_;  // changed files left out of the next commit (repo-relative)
    int selectedCommit_ = -1;
    std::string commitDetails_;
    char newBranch_[96] = {};
    char remoteUrl_[512] = {};
    char githubName_[96] = {};
    bool githubPrivate_ = true;
    bool ghAvailable_ = false;
    float gitTimer_ = 0;
    bool showVersionControl_ = true;

    // build & run
    std::thread gameBuildThread_;
    std::atomic<int> gameBuildState_{0};  // 0 idle, 1 running, 2 ok, 3 failed
    std::string gameBuildError_;
    bool runAfterBuild_ = false;
    bool buildAfterScripts_ = false;
    bool newProjectGit_ = true;
    std::vector<RunningGame> running_;
    bool showBuild_ = false;

    // hub
    char hubFilter_[64] = {};
    char cloneUrl_[512] = {};

    // project
    bool projectOpen_ = false;
    Project project_;
    AssetDatabase assets_;
    std::unique_ptr<ManagedModule> managedModule_;  // the CLR stays loaded for the whole process
    EditScene edit_;

    // scripts (dotnet build on a worker thread)
    std::thread buildThread_;
    std::atomic<int> buildState_{0};  // 0 idle, 1 running, 2 succeeded, 3 failed
    std::atomic<int> buildErrors_{0};
    bool lastBuildFailed_ = false;
    bool playAfterBuild_ = false;
    float scriptPollTimer_ = 0;
    std::filesystem::file_time_type scriptStamp_{};

    // play
    PlaySettings playSettings_;
    std::unique_ptr<PlaySession> session_;
    bool paused_ = false;
    bool stepOnce_ = false;
    float timeScale_ = 1.0f;
    int viewedPlayWorld_ = 0;
    bool interpolate_ = true;
    bool controlPlayer_ = true;   // viewing a client: camera behind its player, WASD controls it
    InputState playInput_{};
    render::FollowCamera followCamera_;
    ClientHost* inputClient_ = nullptr;

    // selection
    EntityId selected_ = kInvalidEntity;
    std::filesystem::path selectedAsset_;
    bool inspectAsset_ = false;
    char hierarchyFilter_[64] = {};
    bool focusRequested_ = false;
    bool renameEntityRequested_ = false;

    // prefab inspector
    std::unique_ptr<World> prefabWorld_;
    EntityId prefabEntity_ = kInvalidEntity;
    nlohmann::json prefabMissing_;
    std::filesystem::path prefabFile_;
    bool prefabChanged_ = false;

    // content browser
    std::filesystem::path contentFolder_;
    char contentFilter_[64] = {};
    std::filesystem::path renaming_;
    char renameBuffer_[256] = {};
    bool renameFocus_ = false;
    float tileSize_ = 84.0f;
    std::string assetFilter_;  // asset picker popup

    // viewport
    EditorCamera camera_;
    VkDescriptorSet viewportTexture_ = VK_NULL_HANDLE;
    bool viewportActive_ = false;  // hovered or focused (keyboard goes to the controlled player)
    ImVec2 viewportSize_{0, 0};
    ImVec2 requestedViewportSize_{640, 360};
    ImVec2 viewportOrigin_{0, 0};
    render::Mat4 lastViewProj_;
    std::vector<render::DrawItem> drawItems_;
    std::vector<DrawRef> drawn_;
    bool flying_ = false;
    int gizmoOperation_ = 0;  // 0 move, 1 rotate, 2 scale
    bool gizmoLocal_ = false;
    bool snap_ = false;
    float snapMove_ = 1.0f, snapAngle_ = 15.0f, snapScale_ = 0.1f;
    bool gizmoWasUsing_ = false;

    // modals
    Modal requestedModal_ = Modal::None;
    std::function<void()> afterSave_;  // Unsaved: what to do after save / discard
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
    DialogRequest dialogRequests_[3];
    std::string dialogDefault_;

    // network stats (one sample per second)
    static constexpr int kHistory = 120;
    float statsTimer_ = 0;
    uint64_t lastReliable_ = 0, lastUnreliable_ = 0;
    float reliableKBs_[kHistory] = {};
    float unreliableKBs_[kHistory] = {};
    int statsOffset_ = 0;
    float fps_ = 0;

    // ui
    bool layoutBuilt_ = false;
    bool forceLayout_ = false;
    bool showPreferences_ = false;
    bool showDemo_ = false;
    bool consoleAutoScroll_ = true;
    int consoleMinLevel_ = 1;
};

}  // namespace me::editor
