// EditorApp: project / scene / script / asset management, play mode, menus and dialogs.
// Panels are in EditorPanels.cpp, EditorViewport.cpp and ContentBrowser.cpp.
#include "EditorApp.h"
#include "DotNetSdk.h"
#include "EditorHelpers.h"
#include "ProjectLayout.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"

#include "code/LspClient.h"

#include <algorithm>
#include <optional>
#include <cstring>
#include <fstream>
#include <iterator>
#include <regex>
#include <sstream>

#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_video.h>
#include "me/render/AppWindow.h"
#include <imgui_internal.h>
// clang-format off
#include <ImGuizmo.h>
// clang-format on

#include "LogBuffer.h"
#include "mcp/McpServer.h"
#include "me/editor/Platform.h"
#include "me/assets/Mesh.h"
#include "me/assets/Scene.h"
#include "me/maps/Maps.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/netcode/NetComponents.h"
#include "me/netcode/NetworkSettings.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/RenderingSettings.h"
#include "me/world/Builtins.h"

#ifdef ME_WITH_DOTNET
#include "me/scripting/ManagedModule.h"
#endif

namespace me::editor {

LogBuffer& LogBuffer::instance() {
    static LogBuffer buffer;
    return buffer;
}

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

bool isUnder(const fs::path& path, const fs::path& folder) {
    auto rel = path.lexically_normal().lexically_relative(folder.lexically_normal());
    return !rel.empty() && *rel.begin() != "..";
}

bool isTextLike(const fs::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".cs" || ext == ".csproj" || ext == ".props" || ext == ".txt" || ext == ".md" || ext == ".json" ||
           ext == ".slang" || ext == ".hlsl" || ext == ".xml" || ext == ".yaml" || ext == ".ini";
}

// Renames "class Old" / "struct Old" / "record Old" in a C# file after the file was renamed.
void renameCSharpType(const fs::path& file, const std::string& oldName, const std::string& newName) {
    if (!isIdentifier(oldName) || !isIdentifier(newName)) return;
    std::ifstream in(file, std::ios::binary);
    if (!in) return;
    std::ostringstream ss;
    ss << in.rdbuf();
    in.close();
    std::string text = ss.str();
    std::regex decl("\\b(class|struct|record|interface|enum)(\\s+)" + oldName + "\\b");
    std::string replaced = std::regex_replace(text, decl, "$1$2" + newName);
    // constructor of the renamed type
    replaced = std::regex_replace(replaced, std::regex("\\bpublic " + oldName + "\\("), "public " + newName + "(");
    if (replaced != text) {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << replaced;
    }
}

// "https://github.com/user/My-Game.git" -> "My-Game"
std::string repositoryName(std::string url) {
    while (!url.empty() && (url.back() == '/' || url.back() == '\\')) url.pop_back();
    if (url.size() > 4 && url.substr(url.size() - 4) == ".git") url.resize(url.size() - 4);
    size_t slash = url.find_last_of("/\\:");
    return slash == std::string::npos ? url : url.substr(slash + 1);
}

std::filesystem::file_time_type newestIn(const fs::path& dir, bool scriptsOnly) {
    fs::file_time_type newest{};
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const fs::path& p = it->path();
        if (it->is_directory(ec)) {
            std::string name = p.filename().string();
            if (name == "bin" || name == "obj" || (!name.empty() && name[0] == '.')) it.disable_recursion_pending();
            continue;
        }
        if (scriptsOnly) {
            std::string ext = p.extension().string();
            if (ext != ".cs" && ext != ".csproj" && ext != ".props") continue;
        }
        newest = std::max(newest, it->last_write_time(ec));
    }
    return newest;
}

}  // namespace

// ============================================================================ lifecycle

EditorApp::EditorApp() {
    // what panels ask the editor to do (PanelContext.h)
    panels_.project = [this]() -> const Project* { return projectOpen_ ? &project_ : nullptr; };
    panels_.windowOpen = [this](const std::string& id) -> bool& { return windowOpen(id); };
    panels_.openScript = [this](const fs::path& file, int line, int column) { openScript(file, line, column); };
    panels_.projectSettings = [this]() -> ProjectSettings& { return project_.settings; };
    panels_.saveProjectSettings = [this] { saveProjectSettings(); };
    panels_.componentFields = [this](const ComponentDesc& desc, uint8_t* data, bool readOnly) { return drawComponentFields(desc, data, nullptr, readOnly, false); };
    // game code that throws in play mode stops play mode, not the editor (PlayService.h)
    play_.setGuard([this](const char* what, const std::function<void()>& fn) { return guard(what, fn); });
    // What the scene's file operations (SceneService.h) need from the editor around them.
    scenes_.setHost({
        .project = [this]() -> const Project* { return projectOpen_ ? &project_ : nullptr; },
        .playing = [this] { return play_.running(); },
        .autosaveSeconds = [this] { return settings_.autosaveSeconds; },
        .opened = [this] { forEachPackage("onEvent", [](EditorPackage& m) { m.onEvent(EditorEvent::SceneOpened); }); },
        .saved =
            [this] {
                if (!edit_.editingCells()) assets_.ensure(edit_.file());  // cells are the map's data, not an asset
                // a prefab edited in the Scene view: its instances in other scenes and prefabs follow
                if (edit_.editingPrefab())
                    if (const AssetInfo* info = assets_.findByPath(edit_.file())) prefabsChanged({info->id});
                invalidateMaps();
                mapsPage_.indexOf.clear();  // the cell map reads the new index
                forEachPackage("onEvent", [](EditorPackage& m) { m.onEvent(EditorEvent::SceneSaved); });
            },
        .ask =
            [this](SceneService::Prompt prompt) {
                switch (prompt) {
                    case SceneService::Prompt::SaveAs:
                        std::strncpy(nameBuffer_, "Main", sizeof(nameBuffer_) - 1);
                        openModal(Modal::SaveSceneAs);
                        break;
                    case SceneService::Prompt::Unsaved: openModal(Modal::Unsaved); break;
                    case SceneService::Prompt::Recovery: openModal(Modal::Recovery); break;
                }
            },
    });
    edit_.setPrefabSource(prefabs_.source());  // prefab instances follow their prefabs (PrefabEditing.cpp)
}
EditorApp::~EditorApp() = default;

bool EditorApp::init(render::AppWindow& window, const EditorOptions& options) {
    app_ = &window;
    window_ = window.window();
    ctx_ = &window.device();
    sceneRenderer_ = std::make_unique<render::SceneRenderer>();
    {
        std::string error;
        if (!sceneRenderer_->init(*ctx_, window.shaderDirectory(), &error)) {
            logError("renderer: {}", error);
            return false;
        }
    }
    scene_ = sceneRenderer_.get();
    frame_.configure({scene_, &packages_, "Editor", true});
    gameTarget_ = scene_->createTarget();  // the Game view draws with the same renderer (meshes, materials)
    options_ = options;
    // Tools for AI assistants (served by the MCP package): the editor's own, packages add theirs.
    tools_.setGuard([this](const char* what, const std::function<void()>& fn) { return guard(what, fn); });
    palette_.setGuard([this](const char* what, const std::function<void()>& fn) { return guard(what, fn); });
    palette_.setFaulted([this](const std::string& owner) {
        for (ActivePackage& m : editorPackages_)
            if (m.id == owner && !m.faulted) {
                m.faulted = true;
                logError("{}", trf("Package {} was switched off after an error in {}. It comes back when the project is opened again.", m.id, tr("Scene tool")));
            }
    });
    registerTransformTools();
    setupUndo();
    registerBuiltinTools();
    registerAgentTools();
    settingsFile_ = options_.userDir / "settings.json";
    settings_.load(settingsFile_);
    readEngineRebuildResult();  // this start ends an engine rebuild (BuildTools.cpp): its result goes to the Console
    initAgentMode();  // the background (docs/design/agent-mode.md): frame limits, sound, no native windows
    initManagedEditor();
    // the look: a theme (Preferences > Appearance); the monitor's scale was set by the window
    dpiScale_ = ImGui::GetStyle().FontScaleDpi > 0 ? ImGui::GetStyle().FontScaleDpi : 1.0f;
    themes_ = ui::loadThemes(themesFolder());
    applyThemeNamed(settings_.theme);

    // Engine packages: packages/<id>/package.json, their libraries next to the editor.
    PackageCatalog::instance().scanEngine(options_.engineDir / "packages", options_.binDir);
    for (const std::string& e : PackageCatalog::instance().scanErrors()) logError("{}", e);

    // Translations: the editor's own and those of every package (packages/<id>/locales).
    std::vector<LocaleFolder> localeFolders = {{"", options_.engineDir / "editor" / "locales"}};
    std::error_code ec;
    for (const PackageManifest& m : PackageCatalog::instance().packages())
        if (fs::is_directory(m.folder / "locales", ec)) localeFolders.push_back({m.id, m.folder / "locales"});
    loadLanguages(localeFolders);
    if (settings_.language.empty()) {  // first start: the system's language if we have it
        settings_.language = systemLanguage();
        saveSettings();
    }
    setLanguage(settings_.language);

    play_.settings().clientCount = 2;
    play_.settings().network = {.latencyMs = 60, .jitterMs = 10, .lossPercent = 2};
    for (int i = 0; i < kDialogKinds; ++i) dialogRequests_[i] = {this, static_cast<DialogKind>(i)};
    // New projects go next to the last one by default (or next to the engine).
    fs::path location = options_.engineDir.parent_path();
    if (!settings_.recentProjects.empty()) location = pathFromUtf8(settings_.recentProjects.front()).parent_path();
    std::strncpy(newProjectLocation_, pathToUtf8(location.make_preferred()).c_str(), sizeof(newProjectLocation_) - 1);

    scene_->setMeshLoader([this](uint64_t id, MeshData& out) {
        return assets_.isOpen() && readMesh(assets_.importedPath(id, ".mesh"), out);
    });
    scene_->setAssetLoader(render::defaultAssetLoader(assets_));  // materials, compiled shader graphs, textures
    // meshes and textures are read on a worker: opening a scene never stalls a frame on files (both loaders only
    // read files under Library/Imported; closeProject() drains the worker before the project closes)
    scene_->setAsyncLoading(true);
    thumbnails_ = std::make_unique<Thumbnails>();
    if (std::string error; !thumbnails_->init(*ctx_, pathToUtf8(options_.shaderDir), &error)) {
        logWarn("content browser thumbnails are off: {}", error);
        thumbnails_.reset();
    }

    // the code editor: opens files here, the external editor on request
    codeEditor_.applySettings(settings_.modules.value("codeEditor", nlohmann::json::object()));
    codeEditor_.setHost({
        .showWindow = [this] { focusWindow("CodeEditor"); },
        .openExternal = [this](const fs::path& file, int line) { openInScriptEditor(settings_.scriptEditor, project_.root, file, line); },
        .filesSaved = [this] { if (settings_.autoBuildScripts) build_.scripts.stamp = {}; },  // build on the next poll
    });

    // AI assistants (MCP): available from the start, also with no project open (they can open one)
    startMcpServer();

    // A project from the command line, the last one (if set in preferences), or the start screen.
    if (!options_.selfTest.empty() && !prepareUndoSelfTest()) {
        exitCode_ = 1;
        quit_ = true;
        return true;
    }
    if (!options_.project.empty()) {
        openProject(options_.project, [this](bool ok) {
            if (ok && options_.initGit) initRepository(git_, project_.root, options_.engineDir, true);
            if (!ok || options_.open.empty()) return;
            fs::path file = options_.open;
            if (file.is_relative()) file = project_.root / file;
            openPath(file);
        });
    }
    // (the background opens only the project it was started with: the last one may be open in the user's editor)
    else if (settings_.openLastProject && !options_.background && !settings_.recentProjects.empty()) openProject(pathFromUtf8(settings_.recentProjects.front()));
    return true;
}

void EditorApp::shutdown() {
    loadTask_.reset();  // a project still opening: its worker step ends first
    loadState_.reset();
    // pending tool calls fail first (an MCP request waiting for one would hold up stopping the server)
    tools_.shutdown();
    stopMcpServer();  // no new requests
    agentTest_.reset();  // (its thread was joined when it finished)
    screenshots_.clear();
    settings_.modules["codeEditor"] = codeEditor_.settings();
    if (projectOpen_) saveManagedWindows();  // C# windows reopen next time
    codeEditor_.closeProject();  // stops the C# language server
    build_.scripts.job.wait();
    build_.packages.job.wait();
    if (registryThread_.joinable()) registryThread_.join();
    if (registryInstall_.thread.joinable()) registryInstall_.thread.join();
    stopPlay();
    savePrefabIfChanged();
    prefabWorld_.reset();
    build_.game.job.wait();
    unloadPackages();
    git_.close();
    std::error_code ec;
    if (!edit_.dirty()) scenes_.removeRecoveryCopy();  // a clean exit needs no recovery
    saveSettings();
    setActiveAssets(nullptr);
    managedModule_.reset();
    if (thumbnails_) thumbnails_->shutdown();
    thumbnails_.reset();
    if (sceneRenderer_) {
        ctx_->waitIdle();
        if (gameTexture_) me::render::uiRemoveTexture(gameTexture_);
        gameTexture_ = {};
        sceneRenderer_->shutdown();
        sceneRenderer_.reset();
        scene_ = nullptr;
        frame_.dropGameView();
        frame_.configure({nullptr, &packages_, "Editor", true});
    }
}

void EditorApp::saveSettings() { settings_.save(settingsFile_); }

void EditorApp::writeEngineProps() {
    // Machine-specific, so it lives in Library/ (never in git); Scripts/Directory.Build.props imports it.
    std::string engine = pathToUtf8(fs::absolute(options_.engineDir).lexically_normal().make_preferred());
    while (!engine.empty() && (engine.back() == '\\' || engine.back() == '/')) engine.pop_back();
    std::error_code ec;
    fs::create_directories(project_.libraryDir(), ec);
    std::ostringstream text;
    text << "<Project>\n  <!-- Written by the Multi Engine editor: where the engine is on this machine, and the C# assemblies of\n"
            "       the packages this project uses (Project Settings > Packages / Package Manager). -->\n"
            "  <PropertyGroup>\n    <MultiEngineDir>"
         << engine << "</MultiEngineDir>\n  </PropertyGroup>\n"
            "  <!-- Deep profiling of the scripts (Profiler window): written while it is on, never in game builds. -->\n"
            "  <Import Project=\"$(MSBuildThisFileDirectory)DeepProfile.props\" Condition=\"Exists('$(MSBuildThisFileDirectory)DeepProfile.props')\" />\n"
            "  <ItemGroup>\n";
#ifdef ME_WITH_DOTNET
    for (const fs::path& assembly : ManagedModule::packageAssemblies(packages_, options_.managedDir))
        text << "    <Reference Include=\"" << pathToUtf8(assembly.stem()) << "\">\n      <HintPath>" << pathToUtf8(fs::absolute(assembly).make_preferred())
             << "</HintPath>\n      <Private>false</Private>\n    </Reference>\n";
#endif
    text << "  </ItemGroup>\n"
            "  <!-- Scripts/Editor and Packages/<id>/Scripts/Editor: editor extensions (Game.Editor, loaded only by the editor). -->\n"
            "  <PropertyGroup Condition=\"'$(MSBuildProjectName)' == 'Game.Editor'\">\n"
            "    <MultiEnginePackageArea>Editor</MultiEnginePackageArea>\n"
            "  </PropertyGroup>\n"
            "  <!-- Samples imported from packages (Package Manager > Samples > Import) compile with the game:\n"
            "       Assets/Samples/<package>/<sample>/Scripts/Shared|Server|Client like Scripts/. -->\n"
            "  <ItemGroup Condition=\"'$(MultiEnginePackageArea)' != ''\">\n"
            "    <Compile Include=\"$(MSBuildThisFileDirectory)..\\Assets\\Samples\\**\\Scripts\\$(MultiEnginePackageArea)\\**\\*.cs\" />\n"
            "  </ItemGroup>\n"
            "  <!-- The audio events (Audio/Events, package me.audio), the input actions, the maps and the collision layers:\n"
            "       Engine.Generators turns them into the AudioEvents, InputActions, MapNames, PhysicsLayers, NavAgentTypes / NavAreas,\n"
            "       ActionTags (package me.actions) and InteractionTypes / ProjectileTypes (package me.interactions) classes. -->\n"
            "  <ItemGroup Condition=\"'$(MSBuildProjectName)' == 'Game.Shared'\">\n"
            "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)..\\Audio\\Events\\**\\*.audioevent.meta\" />\n"
            "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)..\\Audio\\Events\\**\\*.audioevent\" />\n"
            "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)..\\ProjectSettings\\Input.json\" />\n"
            "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)..\\ProjectSettings\\Physics.json\" />\n"
            "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)..\\ProjectSettings\\Navigation.json\"\n"
            "                     Condition=\"Exists('$(MSBuildThisFileDirectory)..\\ProjectSettings\\Navigation.json')\" />\n"
            "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)..\\ProjectSettings\\Actions.json\"\n"
            "                     Condition=\"Exists('$(MSBuildThisFileDirectory)..\\ProjectSettings\\Actions.json')\" />\n"
            "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)..\\ProjectSettings\\Interactions.json\"\n"
            "                     Condition=\"Exists('$(MSBuildThisFileDirectory)..\\ProjectSettings\\Interactions.json')\" />\n"
            "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)..\\Assets\\**\\*.map\" />\n"
            "  </ItemGroup>\n"
            "  <!-- The UI documents (Assets/**/*.meui, package me.ui): Engine.Generators turns them into the UiDocuments class. -->\n"
            "  <ItemGroup Condition=\"'$(MSBuildProjectName)' == 'Game.Client'\">\n"
            "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)..\\Assets\\**\\*.meui\" />\n"
            "    <AdditionalFiles Include=\"$(MSBuildThisFileDirectory)..\\Assets\\**\\*.meui.meta\" />\n"
            "  </ItemGroup>\n</Project>\n";
    // rewritten only when it changes (a new timestamp would rebuild the scripts)
    const fs::path file = project_.libraryDir() / "Engine.props";
    std::ifstream in(file, std::ios::binary);
    const std::string old((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    if (old == text.str()) return;
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text.str();
}

void EditorApp::requestQuit() {
    runOrAskToSaveAll([this] { quit_ = true; });
}

void EditorApp::onFocusGained() {
    // Files may have been added/changed outside the editor (Explorer, VS Code, git, ...).
    if (projectOpen_ && !loadTask_) projectScanWanted_ = true;
}

void EditorApp::pollProjectScan() {
    if (!projectOpen_ || loadTask_) return;
    // (not in the middle of a drag: taking the files over can cost a frame)
    if (projectScan_.valid() && !ImGui::IsAnyMouseDown() && projectScan_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        ProjectScan found;
        try {
            found = projectScan_.get();
        } catch (const std::exception& e) {  // (a folder that went away while it was read)
            logWarn("assets: looking for changed files failed: {}", e.what());
            found.stamp = projectFilesStamp_;  // looked for again at the next return to the window
        }
        if (found.stamp != projectFilesStamp_) {
            if (found.assetsRevision != assets_.revision()) {
                projectScanWanted_ = true;  // the editor changed its assets meanwhile: that index is old
            } else {
                ME_PROFILE_SCOPE("Editor: files changed outside");
                projectFilesStamp_ = found.stamp;
                assets_.apply(std::move(found.assets));
                assetsRescanned();
                forEachPackage("onEvent", [](EditorPackage& m) { m.onEvent(EditorEvent::FilesChanged); });
                codeEditor_.onFilesChanged();
            }
        }
    }
    if (!projectScanWanted_ || projectScan_.valid()) return;
    projectScanWanted_ = false;
    // compiled graphs and effects depend on the packages' shader sources too (worked on while the editor is open)
    std::vector<fs::path> shaders;
    std::error_code ec;
    for (const auto& package : fs::directory_iterator(options_.engineDir / "packages", ec)) shaders.push_back(package.path() / "shaders");
    projectScan_ = std::async(std::launch::async, [root = assets_.root(), shaders = std::move(shaders), known = projectFilesStamp_,
                                                   revision = assets_.revision()] { return scanProject(root, shaders, known, revision); });
}

const char* EditorApp::buildConfig() {
#ifdef NDEBUG
    return "Release";
#else
    return "Debug";
#endif
}

std::string EditorApp::title() const {
    // a Debug editor says so: it is several times slower, and which one is running is otherwise hard to tell
#ifdef NDEBUG
    const std::string name = "Multi Engine";
#else
    const std::string name = "Multi Engine [Debug]";
#endif
    if (loadTask_) return name + " - " + trf("Opening {}...", loadTask_->title());
    if (!projectOpen_) return name;
    return name + " - " + project_.name + " - " + scenes_.displayName() + (edit_.dirty() ? "*" : "");
}

// ============================================================================ project

void EditorApp::closeProject() {
    if (projectOpen_) saveManagedWindows();
    managedWindowsRestored_ = false;
    if (layoutCheck_.valid()) layoutCheck_.wait();  // of this project: dropped
    layoutCheck_ = {};
    if (projectScan_.valid()) projectScan_.wait();
    projectScan_ = {};
    projectScanWanted_ = false;
    projectFilesStamp_ = 0;
    layoutIssues_.clear();
    codeEditor_.closeProject();
    stopPlay();
    build_.scripts.job.discard();  // a build of the closing project: its result is not wanted
    savePrefabIfChanged();
    prefabWorld_.reset();
    prefabFile_.clear();
    edit_.clear();
    prefabs_.forgetAll();  // the next project's prefabs have other ids
    // the next project's undo starts empty; what waits in this one's trash goes to the recycle bin
    if (projectOpen_) emptyProjectTrash();
    if (filesUndo_) filesUndo_->clear();
    for (SnapshotUndo* s : {settingsUndo_.get(), playUndo_.get(), buildUndo_.get()})
        if (s) s->forget();
    prefs_.forgetHistory();
    assetUndo_.clear();
    selection_.reset();
    unloadPackages();
    std::error_code ec;
    scenes_.removeRecoveryCopy();
    scene_->invalidateAllAssets();  // first: meshes / textures being read in the background use assets_
    setActiveAssets(nullptr);
    assets_.close();
    if (thumbnails_) thumbnails_->setAssets(nullptr);
    projectOpen_ = false;
    projectLock_.release();  // another editor may open it now
    stopWatchingProjectFolder();
    updateMcpDiscovery();
}

void EditorApp::loadManagedModule() {
#ifdef ME_WITH_DOTNET
    std::string error;
    {
        std::lock_guard lock(managedMutex_);
        managedModule_ =
            ManagedModule::load(options_.managedDir, project_.managedDir(), &error, ManagedModule::packageAssemblies(packages_, options_.managedDir));
    }
    if (!managedModule_) logError("{}", trf("C# could not be loaded: {}", error));
    configureManaged();
#endif
    rebuildTypes();
    registerManagedTools();
    refreshManagedEditor();  // C# windows, menu items, inspectors
}

void EditorApp::configureManaged() {
#ifdef ME_WITH_DOTNET
    if (managedModule_ && projectOpen_)
        managedModule_->configure("editor", project_.root, project_.name, project_.settings, packages_.enabledIds(), nlohmann::json::object());
#endif
}

std::string EditorApp::databaseRequest(const std::string& json) { return packageRequest("me.database", json); }

std::string EditorApp::packageRequest(const std::string& package, const std::string& json) {
#ifdef ME_WITH_DOTNET
    std::lock_guard lock(managedMutex_);
    if (managedModule_) return managedModule_->packageRequest(package, json);
#endif
    (void)package;
    (void)json;
    return R"json({"ok":false,"error":"C# is not loaded (build the scripts)"})json";
}

void EditorApp::ensureSavedIgnored() {
    // Play mode writes its database and prefs to Saved/: test data, not something to commit.
    const fs::path file = project_.root / ".gitignore";
    std::error_code ec;
    if (!fs::exists(file, ec)) return;
    std::string text;
    {
        std::ifstream in(file, std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line == "Saved/" || line == "/Saved/" || line == "Saved") return;
    }
    if (!text.empty() && text.back() != '\n') text += '\n';
    text += "\n# Written by play mode: database (SQLite) and prefs. Delete it to start from scratch.\nSaved/\n";
    std::ofstream out(file, std::ios::binary);
    out << text;
    logInfo("{}", tr("Added Saved/ (play mode database and prefs) to the project's .gitignore"));
}

void EditorApp::rebuildTypes() {
    savePrefabIfChanged();
    prefabWorld_.reset();
    prefabs_.forgetAll();  // prefabs are read with every field of the known components: the components changed
#ifdef ME_WITH_DOTNET
    edit_.rebuildTypes(managedModule_.get(), &packages_);
#else
    edit_.rebuildTypes(nullptr, &packages_);
#endif
    prefabs_.forgetAll();  // (read again with the new components' fields)
    selection_.dropDead(edit_.world());
    if (!prefabFile_.empty()) loadPrefabForEditing(prefabFile_);
}

// ============================================================================ scenes

void EditorApp::runOrAskToSaveAll(std::function<void()> action) {
    codeEditor_.runOrAskToSave([this, action = std::move(action)]() mutable { scenes_.runOrAskToSave(std::move(action)); });
}

// ============================================================================ scripts

fs::file_time_type EditorApp::newestScriptTime() const {
    if (!projectOpen_) return fs::file_time_type{};
    // the project's scripts, those of its packages (Packages/<id>/Scripts) and of imported samples
    return std::max({newestIn(project_.scriptsDir(), true), newestIn(project_.packagesDir(), true),
                     newestIn(project_.assetsDir() / "Samples", true)});
}

bool EditorApp::scriptsOutdated() const {
    std::error_code ec;
    fs::file_time_type oldestDll = fs::file_time_type::max();
    for (const char* dll : {"Game.Shared.dll", "Game.Server.dll", "Game.Client.dll", "Game.Editor.dll"}) {
        if (std::string_view(dll) == "Game.Editor.dll" && !fs::exists(project_.scriptsDir() / "Editor" / "Game.Editor.csproj", ec)) continue;
        fs::path p = project_.managedDir() / dll;
        if (!fs::exists(p, ec)) return true;
        oldestDll = std::min(oldestDll, fs::last_write_time(p, ec));
    }
    return newestScriptTime() > oldestDll;
}

void EditorApp::startScriptBuild() {
    if (projectOpen_) build_.startScripts(project_);
}

void EditorApp::pollScriptChanges(float dt) {
    if (!projectOpen_) return;
    build_.scripts.pollTimer += dt;
    if (build_.scripts.pollTimer < 1.0f) return;
    build_.scripts.pollTimer = 0;
    auto stamp = newestScriptTime();
    if (stamp == build_.scripts.stamp) return;
    build_.scripts.stamp = stamp;
    if (settings_.autoBuildScripts && !build_.scripts.job.running()) startScriptBuild();
}

void EditorApp::onScriptBuildFinished(bool ok) {
    // tool calls waiting for this build (scripts_build, play_start, ...) get their answer last
    struct RunWaiters {
        EditorApp* app;
        bool ok;
        ~RunWaiters() { app->build_.scripts.notify(ok); }
    } runWaiters{this, ok};
    build_.scripts.lastFailed = !ok;
    if (!ok) {
        if (!build_.scripts.sdkMissing) {
            logError("{}", trf("Script build failed ({} errors). Double-click an error to open it.", build_.scripts.errors.load()));
        } else if (!dotNetSdkShown_ && !background()) {
            dotNetSdkShown_ = true;
            openModal(Modal::DotNetSdk);
        }
        build_.scripts.playAfter = false;
        if (build_.game.afterScripts) {
            logError("{}", tr("Game build cancelled: fix the script errors first."));
            build_.game.notify(false);
        }
        build_.game.afterScripts = false;
        return;
    }
    logInfo("{}", tr("Scripts built."));
#ifdef ME_WITH_DOTNET
    if (!managedModule_) {
        loadManagedModule();
    } else if (play_.running()) {
        managedModule_->reload(false);  // systems only; components can change after Stop
    } else if (managedModule_->reload(true)) {
        rebuildTypes();
    }
    registerManagedTools();  // [EditorTool] methods may have changed
    refreshManagedEditor();
#endif
    if (build_.scripts.playAfter) {
        build_.scripts.playAfter = false;
        startPlay();
    }
    if (build_.game.afterScripts) {
        build_.game.afterScripts = false;
        startGameBuild(build_.game.runAfter, true);
    }
    forEachPackage("onEvent", [](EditorPackage& m) { m.onEvent(EditorEvent::ScriptsBuilt); });
}

// ============================================================================ assets

bool EditorApp::inAssets(const fs::path& path) const { return projectOpen_ && isUnder(path, project_.assetsDir()); }
bool EditorApp::inContent(const fs::path& path) const { return inAssets(path) || (projectOpen_ && isUnder(path, project_.audioDir())); }

void EditorApp::refreshAssets() {
    ME_PROFILE_SCOPE("Editor: refresh assets");
    if (assets_.isOpen()) assets_.refresh();
    assetsRescanned();
}

void EditorApp::assetsRescanned() {
    invalidateFolderListings();  // the Project window reads the folders again
    invalidateMaps();            // .map files may have been added, renamed or edited
    if (!assets_.isOpen()) return;
    // importers (model import module, ...) convert what changed
    forEachPackage("importAssets", [this](EditorPackage& m) {
        for (AssetId id : m.importAssets(assets_, false)) assetChanged(id);
    });
    std::error_code ec;
    if (!selection_.file().empty() && !fs::exists(selection_.file(), ec)) selection_.selectFile({});
    if (!contentFolder_.empty() && !fs::is_directory(contentFolder_, ec)) contentFolder_ = project_.assetsDir();
}

void EditorApp::importAssetFiles(const std::vector<fs::path>& files, const fs::path& folder) {
    if (!projectOpen_) return;
    fs::path last;
    for (const fs::path& source : files) {
        std::error_code ec;
        fs::path target = folder;
        // the project's layout (ProjectLayout.h): C# into a Scripts/ area, content into Assets/
        const AssetType type = AssetDatabase::typeFromExtension(source);
        if (source.extension() == ".cs") {
            if (scriptAreaOf(project_, folder / source.filename()) == ScriptArea::None) {
                std::ifstream in(source, std::ios::binary);
                const std::string code((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                const ScriptArea area = guessScriptArea(code);
                target = project_.scriptsDir() / scriptAreaName(area == ScriptArea::None ? ScriptArea::Shared : area);
                logInfo("{}", trf("{}: C# goes into Scripts/ (not Assets/): {}", pathToUtf8(source.filename()), relativePath(target)));
            }
        } else if (isAudioType(type)) {
            // sounds and audio events live in the project's Audio/ folder (package me.audio)
            if (!isUnder(target, project_.audioDir())) target = project_.audioDir() / audioFolderFor(type);
        } else {
            if (!inAssets(target) && target != project_.assetsDir()) target = project_.assetsDir();
            // dropped on Assets/ itself: into the folder of its kind (Preferences)
            if (settings_.sortImportedFiles && target == project_.assetsDir() && !fs::is_directory(source, ec) && *assetFolderFor(type))
                target = project_.assetsDir() / assetFolderFor(type);
        }
        fs::create_directories(target, ec);
        fs::path dest = uniquePath(target, pathToUtf8(source.stem()), pathToUtf8(source.extension()));
        if (fs::is_directory(source, ec)) {
            dest = uniquePath(target, pathToUtf8(source.filename()), "");
            fs::copy(source, dest, fs::copy_options::recursive, ec);
        } else {
            fs::copy_file(source, dest, ec);
        }
        if (ec) {
            logError("{}", trf("Cannot import {}: {}", pathToUtf8(source), ec.message()));
            continue;
        }
        logInfo("{}", trf("Imported {}", pathToUtf8(dest.lexically_relative(project_.root))));
        last = dest;
    }
    refreshAssets();
    if (!last.empty()) selectAsset(last);
}

void EditorApp::onFileDropped(const char* path) {
    if (!projectOpen_ || loadTask_ || !path) return;
    importAssetFiles({pathFromUtf8(path)}, contentFolder_.empty() ? project_.assetsDir() : contentFolder_);
}

void EditorApp::selectAsset(const fs::path& path) {
    if (prefabFile_ != path) savePrefabIfChanged();
    selection_.selectFile(path);
    if (AssetDatabase::typeFromExtension(path) == AssetType::Prefab) loadPrefabForEditing(path);
    else {
        prefabWorld_.reset();
        prefabFile_.clear();
    }
}

bool EditorApp::createPrefabFromEntity(EntityId e, const fs::path& folder) {
    World& world = edit_.world();
    if (!world.alive(e)) return false;
    // the entity and what hangs on it (Attachment, also further down); the stored ids only link the parts
    // (scene::loadPrefabEntities gives them new ones)
    std::vector<EntityId> order{e};
    for (size_t i = 0; i < order.size(); ++i)
        for (EntityId deeper : attachedTo(world, order[i]))
            if (std::find(order.begin(), order.end(), deeper) == order.end()) order.push_back(deeper);
    const json all = edit_.save();  // (with up-to-date lists of the prefab instances among them)
    std::unordered_map<EntityId, const json*> saved;
    for (const json& entity : all["entities"]) saved[entity.value("id", kInvalidEntity)] = &entity;
    json entities = json::array();
    for (EntityId id : order) {
        auto it = saved.find(id);
        if (it == saved.end()) continue;
        json data = *it->second;
        // the scene's folders etc. are not part of the prefab; instances of other prefabs inside it stay linked
        // (nested prefabs) when their whole instance comes along
        json link = data.contains("editor") && data["editor"].is_object() && data["editor"].contains("prefab") ? data["editor"]["prefab"] : json();
        data.erase("editor");
        if (const auto l = link.is_object() ? scene::prefabLinkFromJson(link) : std::nullopt;
            l && l->linked() && std::find(order.begin(), order.end(), l->instance) != order.end())
            data["editor"] = json{{"prefab", link}};
        entities.push_back(std::move(data));
    }
    if (entities.empty()) return false;
    // A prefab is placed by whoever instantiates it: reset position and heading.
    if (entities[0]["components"].contains(kTransformName)) {
        entities[0]["components"][kTransformName]["position"] = json::array({0, 0, 0});
        entities[0]["components"][kTransformName]["rotation"] = json::array({0, 0, 0, 1});
    }
    std::string name = "Entity";
    if (const Name* n = world.get<Name>(e); n && n->text[0]) name = n->text;
    fs::path file = uniquePath(inAssets(folder) ? folder : project_.assetsDir() / "Prefabs", name, ".prefab");
    std::string error;
    if (!scene::writeJson(file, json{{"version", scene::kVersion}, {"entities", std::move(entities)}}, &error)) {
        logError("{}", error);
        return false;
    }
    refreshAssets();
    logInfo("{}", trf("Prefab created: {}", pathToUtf8(file.lexically_relative(project_.root))));
    // the entities become an instance of the new prefab (their old links live on inside it)
    if (const AssetInfo* created = assets_.findByPath(file)) {
        for (EntityId id : order) {
            if (!world.alive(id)) continue;
            EntityMeta meta = edit_.meta(id);
            scene::PrefabLink link;
            link.asset = created->id;
            link.source = id;
            link.instance = e;
            meta.setPrefabLink(link);
            edit_.setMeta(id, meta);
        }
        edit_.markChanged(tr("Create Prefab"));
    }
    return true;
}

bool EditorApp::createPrefabFromModel(AssetId model, const fs::path& folder) {
    const AssetInfo* info = assets_.find(model);
    if (!info) return false;
    World temp(edit_.registry());
    EntityId e = temp.create();
    temp.add<Transform>(e);
    temp.add<Model>(e)->mesh = model;
    std::string name = pathToUtf8(info->path.stem());
    std::strncpy(temp.add<Name>(e)->text, name.c_str(), sizeof(Name::text) - 1);
    fs::path file = uniquePath(inAssets(folder) ? folder : project_.assetsDir() / "Prefabs", name, ".prefab");
    std::string error;
    if (!scene::writeJson(file, json{{"version", scene::kVersion}, {"entities", json::array({scene::saveEntity(temp, e)})}}, &error)) {
        logError("{}", error);
        return false;
    }
    refreshAssets();
    selectAsset(file);
    logInfo("{}", trf("Prefab created: {}", pathToUtf8(file.lexically_relative(project_.root))));
    return true;
}

EntityId EditorApp::placeAsset(AssetId asset, Vec3 position) {
    if (play_.running()) return kInvalidEntity;
    const AssetInfo* info = assets_.find(asset);
    if (!info) return kInvalidEntity;
    EntityId e = kInvalidEntity;
    if (info->type == AssetType::Model) {
        e = edit_.createEntity(pathToUtf8(info->path.stem()).c_str());
        edit_.world().add<Model>(e)->mesh = asset;
    } else if (info->type == AssetType::Prefab) {
        // into a prefab edited in the Scene view: a nested prefab, unless it would contain itself
        if (edit_.editingPrefab())
            if (const AssetInfo* self = assets_.findByPath(edit_.file()); self && prefabs_.nests(asset, self->id)) {
                logError("{}", trf("{} cannot be placed into {}: a prefab cannot contain itself.", pathToUtf8(info->path.filename()), pathToUtf8(edit_.file().filename())));
                return kInvalidEntity;
            }
        const json* resolved = prefabs_.get(asset);  // nested prefabs up to date, every entity with its stored id
        if (!resolved) {
            logError("{}", prefabs_.lastError());
            return kInvalidEntity;
        }
        // the root, then its parts (Attachment); stored ids only link them. Every entity stays linked to the prefab.
        std::vector<EntityId> created;
        std::vector<EntityId> sources;
        std::unordered_map<EntityId, EntityId> fromStored;
        for (const json& stored : (*resolved)["entities"]) {
            json entity = stored;
            entity.erase("editor");  // the prefab's own folders and links are not this scene's
            const EntityId x = edit_.instantiate(entity);
            if (x == kInvalidEntity) continue;
            const EntityId source = stored.value("id", kInvalidEntity);
            fromStored[source] = x;
            created.push_back(x);
            sources.push_back(source);
            if (x != created.front()) putInCurrentFolder(x);
        }
        scene::remapEntityReferences(edit_.world(), created, fromStored);
        if (created.empty()) return kInvalidEntity;
        e = created.front();
        for (size_t i = 0; i < created.size(); ++i) {
            EntityMeta meta = edit_.meta(created[i]);
            scene::PrefabLink link;
            link.asset = asset;
            link.source = sources[i];
            link.instance = e;
            meta.setPrefabLink(link);
            edit_.setMeta(created[i], meta);
        }
        if (!edit_.world().get<Name>(e)) std::strncpy(edit_.world().add<Name>(e)->text, pathToUtf8(info->path.stem()).c_str(), sizeof(Name::text) - 1);
    } else if (info->type == AssetType::Scene) {
        fs::path file = info->path;
        scenes_.runOrAskToSave([this, file] { scenes_.open(file); });
        return kInvalidEntity;
    } else {
        return kInvalidEntity;
    }
    Transform* t = edit_.world().add<Transform>(e);
    t->position = position;
    updateAttachments(edit_.world());
    putInCurrentFolder(e);
    edit_.markChanged();
    selection_.select(e);
    return e;
}

// Deleting is an undo step: the file (with its .meta) waits in the project's trash, Library/Trash, and goes to the
// system's recycle bin when the project closes.
void EditorApp::deletePath(const fs::path& path) {
    fs::path where;
    if (!trashPath(path, &where)) return;
    if (filesUndo_) filesUndo_->record({FilesUndo::Op::Kind::Delete, trf("Delete {}", pathToUtf8(path.filename())), path, where});
    logInfo("{}", trf("Deleted {} (Ctrl+Z in the Project window brings it back)", pathToUtf8(path.filename())));
}

bool EditorApp::trashPath(const fs::path& path, fs::path* where) {
    std::error_code ec;
    const fs::path trash = project_.root / "Library" / "Trash";
    fs::create_directories(trash, ec);
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path target = trash / pathFromUtf8(std::to_string(stamp) + "_" + pathToUtf8(path.filename()));
    fs::rename(path, target, ec);
    if (ec) {
        logError("{}", trf("Cannot delete {}: {}", pathToUtf8(path.filename()), ec.message()));
        return false;
    }
    fs::path meta = path, targetMeta = target;
    meta += ".meta";
    targetMeta += ".meta";
    if (fs::exists(meta, ec)) fs::rename(meta, targetMeta, ec);
    afterPathRemoved(path);
    if (where) *where = target;
    return true;
}

bool EditorApp::untrashPath(const fs::path& where, const fs::path& path) {
    std::error_code ec;
    if (fs::exists(path, ec)) {
        logError("{}", trf("{} already exists there", pathToUtf8(path.filename())));
        return false;
    }
    fs::create_directories(path.parent_path(), ec);
    fs::rename(where, path, ec);
    if (ec) {
        logError("{}", trf("Cannot restore {}: {}", pathToUtf8(path.filename()), ec.message()));
        return false;
    }
    fs::path meta = where, targetMeta = path;
    meta += ".meta";
    targetMeta += ".meta";
    if (fs::exists(meta, ec)) fs::rename(meta, targetMeta, ec);  // the same id: references to it work again
    refreshAssets();
    return true;
}

void EditorApp::emptyProjectTrash() {
    std::error_code ec;
    const fs::path trash = project_.root / "Library" / "Trash";
    if (!fs::is_directory(trash, ec)) return;
    for (const auto& entry : fs::directory_iterator(trash, ec)) {
        std::string error;
        if (!moveToTrash(entry.path(), &error)) logWarn("{}", trf("Cannot move {} to the recycle bin: {}", pathToUtf8(entry.path().filename()), error));
    }
    fs::remove(trash, ec);  // when empty
}

void EditorApp::afterPathRemoved(const fs::path& path) {
    if (!edit_.file().empty() && (edit_.file() == path || isUnder(edit_.file(), path))) edit_.setFile({});
    if (selection_.file() == path || isUnder(selection_.file(), path)) selectAsset({});
    if (contentFolder_ == path || isUnder(contentFolder_, path)) contentFolder_ = path.parent_path();
    refreshAssets();
}

bool EditorApp::movePath(const fs::path& from, const fs::path& toFolder) {
    if (from == toFolder || isUnder(toFolder, from) || from.parent_path() == toFolder) return false;
    {  // the project's layout: no C# into Assets/, no content out of it
        std::error_code ec;
        if (!fs::is_directory(from, ec)) {
            std::string code;
            if (from.extension() == ".cs") {
                std::ifstream in(from, std::ios::binary);
                code.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            }
            fs::path suggested;
            const std::string problem = layoutProblem(project_, toFolder / from.filename(), from.extension() == ".cs" ? &code : nullptr, &suggested);
            if (!problem.empty()) {
                logWarn("{}", trf("Not moved: {}", problem));
                return false;
            }
        }
    }
    const bool fromAssets = inContent(from),
               toAssets = inContent(toFolder) || toFolder == project_.assetsDir() || toFolder == project_.audioDir();
    if (fromAssets != toAssets) {
        logWarn("{}", tr("Files can only be moved within Assets / Audio or within Scripts."));
        return false;
    }
    fs::path target = toFolder / from.filename();
    std::error_code ec;
    if (fs::exists(target, ec)) {
        logError("{}", trf("{} already exists there", pathToUtf8(from.filename())));
        return false;
    }
    std::string error;
    bool ok = true;
    if (fromAssets) {
        ok = assets_.move(from, target, &error);
    } else {
        fs::rename(from, target, ec);
        ok = !ec;
        error = ec.message();
    }
    if (!ok) {
        logError("{}", error);
        return false;
    }
    if (edit_.file() == from) edit_.setFile(target);
    selection_.fileMoved(from, target);
    if (prefabFile_ == from) prefabFile_ = target;
    if (filesUndo_) filesUndo_->record({FilesUndo::Op::Kind::Move, trf("Move {}", pathToUtf8(from.filename())), from, target});
    refreshAssets();
    return true;
}

bool EditorApp::renamePath(const fs::path& from, const std::string& newName) {
    if (newName.empty() || newName.find_first_of("/\\:*?\"<>|") != std::string::npos) {
        logError("{}", tr("Invalid name."));
        return false;
    }
    std::error_code ec;
    const bool isDir = fs::is_directory(from, ec);
    fs::path target = from.parent_path() / pathFromUtf8(isDir ? newName : newName + pathToUtf8(from.extension()));
    if (target == from) return true;
    if (fs::exists(target, ec)) {
        logError("{}", trf("{} already exists there", pathToUtf8(target.filename())));
        return false;
    }
    std::string error;
    bool ok = true;
    if (inContent(from)) {
        ok = assets_.move(from, target, &error);
    } else {
        fs::rename(from, target, ec);
        ok = !ec;
        error = ec.message();
    }
    if (!ok) {
        logError("{}", error);
        return false;
    }
    if (target.extension() == ".cs") renameCSharpType(target, pathToUtf8(from.stem()), newName);
    if (edit_.file() == from) edit_.setFile(target);
    selection_.fileMoved(from, target);
    if (prefabFile_ == from) prefabFile_ = target;
    if (contentFolder_ == from) contentFolder_ = target;
    if (filesUndo_) filesUndo_->record({FilesUndo::Op::Kind::Move, trf("Rename {}", pathToUtf8(from.filename())), from, target});
    refreshAssets();
    return true;
}

void EditorApp::duplicatePath(const fs::path& path) {
    std::error_code ec;
    if (fs::is_directory(path, ec)) return;
    std::string stem = pathToUtf8(path.stem());
    if (path.extension() == ".cs") stem += "Copy";
    fs::path target = uniquePath(path.parent_path(), stem, pathToUtf8(path.extension()));
    fs::copy_file(path, target, ec);  // no .meta: the copy gets a new id
    if (ec) {
        logError("{}", ec.message());
        return;
    }
    if (target.extension() == ".cs") renameCSharpType(target, pathToUtf8(path.stem()), pathToUtf8(target.stem()));
    recordFileCreated(target);
    refreshAssets();
    selectAsset(target);
}

void EditorApp::openPath(const fs::path& path) {
    std::error_code ec;
    if (fs::is_directory(path, ec)) {
        contentFolder_ = path;
        return;
    }
    if (const AssetInfo* info = assets_.findByPath(path)) {  // modules first: e.g. the shader graph editor
        bool handled = false;
        forEachPackage("openAsset", [&](EditorPackage& m) { handled = handled || m.openAsset(*info); });
        if (handled) return;
    }
    switch (AssetDatabase::typeFromExtension(path)) {
        case AssetType::Scene: {
            if (play_.running()) stopPlay();
            scenes_.runOrAskToSave([this, path] { scenes_.open(path); });
            return;
        }
        case AssetType::Prefab:
        case AssetType::Material:
        case AssetType::Texture:
        case AssetType::Model:
        case AssetType::VolumeProfile: selectAsset(path); return;  // edited in the inspector
        default: break;
    }
    if (isTextLike(path)) openScript(path);
    else openWithDefaultApp(path);
}

void EditorApp::openScript(const fs::path& file, int line, int column) {
    if (settings_.builtinCodeEditor && codeEditor_.open(file, line, column)) return;
    openInScriptEditor(settings_.scriptEditor, project_.root.empty() ? file.parent_path() : project_.root, file, line, column);
}

void EditorApp::openDocumentation(const std::string& page) {
    // generated by build.bat (Engine.Tools docs), in English
    fs::path file = options_.engineDir / "bin" / "docs" / "en" / pathFromUtf8(page);
    std::error_code ec;
    if (fs::exists(file, ec)) {
        openUrl(pathToUri(file));
        return;
    }
    logWarn("{}", tr("The documentation is not generated yet: build the engine (build.bat), it is written to bin/docs."));
    openInScriptEditor(settings_.scriptEditor, options_.engineDir, options_.engineDir / "docs" / "engine-guide.md");
}

void EditorApp::dialogCallback(void* userdata, const char* const* files, int) {
    auto* request = static_cast<DialogRequest*>(userdata);
    if (!files || !files[0]) return;  // error or cancelled
    std::vector<std::string> list;
    for (const char* const* f = files; *f; ++f) list.emplace_back(*f);
    std::lock_guard lock(request->app->dialogMutex_);
    request->app->dialogResults_.emplace_back(request->kind, std::move(list));
}

void EditorApp::showOpenDialog(DialogKind kind) {
    if (!nativeDialogsAllowed()) {  // the editor in the background: a native dialog would pop up over the user's work
        static const char* instead[] = {"the native 'open project' folder dialog: use the tool project_open with the folder",
                                        "the native 'project location' folder dialog: use the tool project_create with the folder",
                                        "the native 'import files' dialog: copy the files with file tools, then assets_refresh",
                                        "the native 'open scene' dialog: use the tool scene_open with the path",
                                        "the native 'package folder' dialog: type the folder into the field instead",
                                        "the native 'font file' dialog: choose an installed font instead",
                                        "the native 'font file' dialog: choose an installed font instead"};
        blockedAction(instead[static_cast<int>(kind)]);
        return;
    }
    DialogRequest* request = &dialogRequests_[static_cast<int>(kind)];
    switch (kind) {
        case DialogKind::OpenProject:
            // projects live next to each other (and next to the engine), not inside it
            dialogDefault_ = pathToUtf8(settings_.recentProjects.empty() ? options_.engineDir.parent_path()
                                                                          : pathFromUtf8(settings_.recentProjects.front()).parent_path());
            SDL_ShowOpenFolderDialog(&EditorApp::dialogCallback, request, window_, dialogDefault_.c_str(), false);
            break;
        case DialogKind::ProjectLocation:
            dialogDefault_ = newProjectLocation_;
            SDL_ShowOpenFolderDialog(&EditorApp::dialogCallback, request, window_, dialogDefault_.c_str(), false);
            break;
        case DialogKind::ImportFiles:
            dialogDefault_ = pathToUtf8(contentFolder_);
            SDL_ShowOpenFileDialog(&EditorApp::dialogCallback, request, window_, nullptr, 0, nullptr, true);
            break;
        case DialogKind::OpenScene: {
            static const SDL_DialogFileFilter filter{"Scene", "scene"};
            dialogDefault_ = pathToUtf8(project_.assetsDir());
            SDL_ShowOpenFileDialog(&EditorApp::dialogCallback, request, window_, &filter, 1, dialogDefault_.c_str(), false);
            break;
        }
        case DialogKind::PackageFolder:
            dialogDefault_ = pathToUtf8(project_.root.parent_path());
            SDL_ShowOpenFolderDialog(&EditorApp::dialogCallback, request, window_, dialogDefault_.c_str(), false);
            break;
        case DialogKind::InterfaceFont:
        case DialogKind::CodeFont: {
            static const SDL_DialogFileFilter filter{"TrueType, OpenType", "ttf;otf;ttc;otc"};
            SDL_ShowOpenFileDialog(&EditorApp::dialogCallback, request, window_, &filter, 1, nullptr, false);
            break;
        }
    }
}

void EditorApp::processDialogResults() {
    std::vector<std::pair<DialogKind, std::vector<std::string>>> results;
    {
        std::lock_guard lock(dialogMutex_);
        results.swap(dialogResults_);
    }
    for (auto& [kind, files] : results) {
        switch (kind) {
            case DialogKind::OpenProject: {
                fs::path folder = pathFromUtf8(files[0]);
                runOrAskToSaveAll([this, folder] { openProject(folder); });
                break;
            }
            case DialogKind::ProjectLocation:
                std::strncpy(newProjectLocation_, files[0].c_str(), sizeof(newProjectLocation_) - 1);
                break;
            case DialogKind::ImportFiles: {
                std::vector<fs::path> paths;
                for (const auto& f : files) paths.push_back(pathFromUtf8(f));
                importAssetFiles(paths, contentFolder_);
                break;
            }
            case DialogKind::OpenScene: {
                fs::path file = pathFromUtf8(files[0]);
                if (!play_.running()) scenes_.runOrAskToSave([this, file] { scenes_.open(file); });
                break;
            }
            case DialogKind::PackageFolder: addPackageFromFolder(pathFromUtf8(files[0])); break;
            case DialogKind::InterfaceFont: chooseFontFile(render::UiFont::Interface, pathFromUtf8(files[0])); break;
            case DialogKind::CodeFont: chooseFontFile(render::UiFont::Monospace, pathFromUtf8(files[0])); break;
        }
    }
}

// ============================================================================ prefab inspector

void EditorApp::loadPrefabForEditing(const fs::path& file) {
    prefabWorld_ = std::make_unique<World>(edit_.registry());
    prefabEntity_ = kInvalidEntity;
    prefabMissing_ = json::object();
    prefabData_ = json();
    prefabFile_ = file;
    prefabChanged_ = false;
    json data;
    std::string error;
    if (!scene::readJson(file, data, &error)) {
        logError("{}", error);
        return;
    }
    if (!data.contains("entities") || !data["entities"].is_array()) data = json{{"version", scene::kVersion}, {"entities", json::array({data})}};
    if (data["entities"].empty()) return;
    prefabData_ = data;
    json entity = data["entities"][0];  // the root: its parts and nested prefabs are edited in the Scene view (Open)
    if (entity.contains("components") && entity["components"].is_object()) {
        for (const auto& [name, fields] : entity["components"].items())
            if (!edit_.registry().find(name)) prefabMissing_[name] = fields;
        for (const auto& [name, fields] : prefabMissing_.items()) entity["components"].erase(name);
    }
    prefabEntity_ = scene::loadEntity(*prefabWorld_, entity);
}

void EditorApp::savePrefabIfChanged() {
    if (!prefabChanged_ || !prefabWorld_ || prefabEntity_ == kInvalidEntity || prefabFile_.empty() || !prefabData_.is_object()) return;
    prefabChanged_ = false;
    json entity = scene::saveEntity(*prefabWorld_, prefabEntity_);
    for (const auto& [name, fields] : prefabMissing_.items()) entity["components"][name] = fields;
    // only the root's components change: its id, links and the other entities stay as they were
    json data = prefabData_;
    data["entities"][0]["components"] = entity["components"];
    data["version"] = scene::kVersion;
    // the root may itself be an instance of a nested prefab: what it overrides there
    scene::updatePrefabOverrides(data, prefabs_.source());
    std::string error;
    if (!scene::writeJson(prefabFile_, data, &error)) {
        logError("{}", error);
        return;
    }
    prefabData_ = std::move(data);
    if (const AssetInfo* info = assets_.findByPath(prefabFile_)) prefabsChanged({info->id});  // every instance follows
}

// ============================================================================ play mode

void EditorApp::startPlay() {
    if (play_.running() || !projectOpen_) return;
    if (build_.scripts.job.running()) {
        build_.scripts.playAfter = true;
        logInfo("{}", tr("Waiting for the script build to finish..."));
        return;
    }
#ifdef ME_WITH_DOTNET
    if (!managedModule_) {
        logError("{}", tr("C# is not loaded - build the engine with build.bat (it needs the .NET SDK)."));
        return;
    }
    savePrefabIfChanged();
    edit_.commit();
    play_.settings().maps = playMaps(play_.settings().startMap);  // players start in the map of the open scene
    // A singleplayer game plays like its build: the local server's settings (Network > Local game).
    const bool localGame = project_.settings.player.gameType == GameType::Singleplayer;
    play_.settings().server = serverSettings(project_.settings, localGame);
    play_.settings().client = clientSettings(project_.settings, localGame);
    play_.settings().positions = positionEncoding(project_.settings);
    // A game with a local server: test clients play as its player "local" (without package me.auth).
    play_.settings().localAccount = project_.settings.player.hasLocalServer();
    // Session (C#): test clients start as the built game would (Player > Game type, Start mode)
    play_.settings().gameType = project_.settings.player.gameType;
    play_.settings().hostCoop = project_.settings.player.hostCoop;
    // Server loop afterCommands: play mode ticks right after the clients' commands too (thread: in the frame)
    play_.settings().ticksAfterCommands = localGame && project_.settings.get<NetworkSettings>().local.serverLoop == LocalServerLoop::AfterCommands;
    play_.settings().startMode = project_.settings.player.playModeStart();  // its own when set (builds: the menu, F5: the game)
    packages_.configure(project_.settings);
    if (!play_.start(*managedModule_, &packages_)) return;
    inputClient_ = nullptr;
    playInput_.clear();
    gameReleased_ = false;
    // Like a real game: the Game view shows (and controls) the first client; the Scene view and the
    // Hierarchy show the same client's world (PlayService::start).
    gameClient_ = 0;
    focusWindow("Game");
    network_.reset();
    logInfo("{}", trf("Play: server + {} client(s)", play_.settings().clientCount));
    // the shader warm-up of the Game view (its map's materials) and the pipelines made while playing
    // (docs/design/pipeline-cache.md): recorded for the warm-up of game builds
    {
        const ShaderWarmupSettings& warm = project_.settings.get<RenderingSettings>().shaderWarmup;
        playWarmup_ = std::make_unique<render::GameWarmup>();
        playWarmup_->init({scene_, &projectMaps(), &assets_, project_.root, {}, warm, true, project_.settingsDir() / "SpawnedPrefabs.txt"});
        playRecipes_.clear();
        {
            std::lock_guard lock(playSpawnsMutex_);
            playSpawns_.clear();
        }
        if (warm.recordKeys) {
            scene_->setRecipeRecorder([this](const render::SceneRenderer::PipelineRecipe& r) {
                if (std::find(playRecipes_.begin(), playRecipes_.end(), r) == playRecipes_.end()) playRecipes_.push_back(r);
            });
            scene::setPrefabSpawnObserver(&EditorApp::recordSpawn);
        }
    }
    forEachPackage("onPlayStarted", [](EditorPackage& m) { m.onPlayStarted(); });
#else
    logError("{}", tr("This editor was built without .NET - C# gameplay is not available."));
#endif
}

void EditorApp::playDefaultsForGameType() {
    if (project_.settings.player.gameType != GameType::Singleplayer) return;
    play_.settings().clientCount = 1;  // the player
    play_.settings().network = {};     // an in-memory network: no lag, no loss
}

std::mutex EditorApp::playSpawnsMutex_;
std::vector<render::SpawnedPrefab> EditorApp::playSpawns_;

void EditorApp::recordSpawn(const World& world, AssetId prefab) {
    // the server's threads: only the map instances of this process are known (a client's world is not one)
    std::string map = mapOfWorld(world);
    if (map.empty()) return;
    render::SpawnedPrefab p{std::move(map), prefab};
    std::lock_guard lock(playSpawnsMutex_);
    if (std::find(playSpawns_.begin(), playSpawns_.end(), p) == playSpawns_.end()) playSpawns_.push_back(std::move(p));
}

void EditorApp::stopPlay() {
    if (!play_.running()) return;
    inputClient_ = nullptr;
    setActiveQualityLevel(-1);  // the game's quality choice ends with it (a build starts at the default too)
    playInput_.clear();
    gameFocused_ = false;
    gameReleased_ = false;
    applyGameCursor();  // the mouse is the editor's again
    if (!ImGui::GetIO().WantTextInput) gameInput_.applyTextInput(window_, playInput_);  // ImGui's own text fields keep theirs
    gameInput_.applyRumble(playInput_);  // (cleared: the motors stop)
    events_.reset();
    play_.stop();
    // the pipelines the game made while it was played: the warm-up of builds replays them
    scene_->setRecipeRecorder({});
    if (!playRecipes_.empty()) {
        if (std::string err; render::appendPipelineKeys(project_.settingsDir() / "PipelineKeys.txt", playRecipes_, &err))
            logInfo("{}", trf("Shader warm-up: {} pipeline(s) made during play recorded (ProjectSettings/PipelineKeys.txt)", playRecipes_.size()));
        else
            logWarn("{}", err);
        playRecipes_.clear();
    }
    // the prefabs it spawned from code: a map's warm-up prepares their materials (the server is gone: no more spawns)
    scene::setPrefabSpawnObserver(nullptr);
    {
        std::lock_guard lock(playSpawnsMutex_);
        if (!playSpawns_.empty()) {
            const size_t before = render::readSpawnedPrefabs(project_.settingsDir() / "SpawnedPrefabs.txt").size();
            if (std::string err; render::appendSpawnedPrefabs(project_.settingsDir() / "SpawnedPrefabs.txt", playSpawns_, &err)) {
                const size_t added = render::readSpawnedPrefabs(project_.settingsDir() / "SpawnedPrefabs.txt").size() - before;
                if (added) logInfo("{}", trf("Shader warm-up: {} prefab(s) spawned from code recorded for their maps (ProjectSettings/SpawnedPrefabs.txt)", added));
            } else {
                logWarn("{}", err);
            }
            playSpawns_.clear();
        }
    }
    playWarmup_.reset();
    scene_->device().setPipelinePhase(rhi::PipelinePhase::Editing);
    forEachPackage("onPlayStopped", [](EditorPackage& m) { m.onPlayStopped(); });
    selection_.dropDead(edit_.world());
    logInfo("{}", tr("Stop"));
}

World* EditorApp::viewedWorld() {
    if (play_.running()) return play_.viewedWorld();
    return projectOpen_ ? &edit_.world() : nullptr;
}

void EditorApp::update(float dt) {
    applyFonts();
    if (toolWarmup_ && toolWarmup_->warmup()) {  // Project Settings > Rendering > Shader Warmup: Warm up now
        toolWarmup_->update(nullptr, false);
        if (!toolWarmup_->warmup()->running()) {
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - toolWarmupStart_).count();
            logInfo("{}", trf("Shader warm-up done in {:.2f} s", s));
            toolWarmup_.reset();
        }
    }
    if (loadTask_) {
        // a project is opening: only its task runs (tool calls and dialogs wait until it is open); in its
        // last step the editor is drawn under the progress screen, so packages update as usual
        pumpProjectLoad();
        if (mcp_) mcp_->update();
        if (quitAfter_ > 0.0f && (quitAfter_ -= dt) <= 0.0f) quit_ = true;
        editorTime_ += dt;
        if (loadTask_ && !loadEditorLive_) return;
    } else {
        processDialogResults();
        tools_.pump();  // tool calls from AI assistants (MCP) run here, between frames
    }
    if (quitAfter_ > 0.0f && (quitAfter_ -= dt) <= 0.0f) quit_ = true;
    updateScreenshots();
    updateRegistryInstall();
    updateRevokedKeys();
    updatePlayWatches();
    updateAgentActions();  // editor_ui_action: the next step (AgentInput.cpp)
    if (mcp_) mcp_->update();  // tells clients when the tool list changed
    if (const auto built = build_.scripts.job.takeResult()) onScriptBuildFinished(*built);
    if (const auto built = build_.packages.job.takeResult()) onPackageBuildFinished(*built);
    pollScriptChanges(dt);
    pollProjectScan();
    if (aiFilesDirty_) {
        aiFilesDirty_ = false;
        refreshAiFiles();
    }
    if (projectOpen_ && !play_.running()) updateAttachments(edit_.world());  // attached entities follow their parents while editing
    git_.update();  // no project: clone / init results
    codeEditor_.setLanguage(language());
    codeEditor_.update(dt);

    // modules enabled or disabled in the Package Manager: applied between frames
    if (packagesDirty_) {
        packagesDirty_ = false;
        reloadPackages();
    }
    forEachPackage("update", [dt](EditorPackage& m) { m.update(dt); });
    scenes_.autosave(dt);
    checkPrefabFiles(dt);

    // game build + processes started from the editor
    if (const auto built = build_.game.job.takeResult()) onGameBuildFinished(*built);
    build_.reapExited([](const RunningGame& game) { logInfo("{}", trf("{} exited (code {})", game.label, game.process->exitCode())); });

    fps_ = fps_ * 0.95f + (dt > 0 ? 1.0f / dt : 0) * 0.05f;
    editorTime_ += dt;
    if (!play_.running()) return;
    updateGameInput();
    if (!play_.advance(dt)) {
        logError("{}", tr("Play mode stopped after an error (see above). The edited scene is not affected."));
        stopPlay();
        return;
    }
    guard("Events", [this] { events_.update(); });
    // what the game asked for (Input.CursorMode: mouse look, confined), while the Game view has the input
    applyGameCursor();
    // a text field of the game's UI has focus (package me.ui); the editor's own fields manage text input themselves
    if (!ImGui::GetIO().WantTextInput) gameInput_.applyTextInput(window_, playInput_);
    gameInput_.applyRumble(playInput_);  // what the game asked for (Input.Rumble)
    playInput_.endFrame();
    network_.sample(dt);
}

// ============================================================================ frame + menus

void EditorApp::beginUiFrame() {
    agent_.recorder.beginFrame();  // an agent asked for the UI as data: this frame is recorded (AgentMode.cpp)
    ImGuizmo::BeginFrame();
    // The scene target follows the size the viewport panel asked for last frame.
    uint32_t w = static_cast<uint32_t>(std::max(1.0f, requestedViewportSize_.x));
    uint32_t h = static_cast<uint32_t>(std::max(1.0f, requestedViewportSize_.y));
    scene_->ensureTarget(w, h);
    viewportTexture_ = app_->sceneTexture(scene_->colorView());
    viewportSize_ = {static_cast<float>(w), static_cast<float>(h)};
    // The Game view's target likewise; its ImGui texture is made again when the image changed.
    scene_->setTarget(gameTarget_);
    const uint32_t gw = static_cast<uint32_t>(std::max(1.0f, requestedGameSize_.x));
    const uint32_t gh = static_cast<uint32_t>(std::max(1.0f, requestedGameSize_.y));
    const bool recreated = scene_->ensureTarget(gw, gh);
    if (recreated || scene_->colorView() != gameTextureView_ || !gameTexture_) {
        if (gameTexture_) {
            const uint64_t old = gameTexture_;
            me::render::uiRemoveTexture(old);
        }
        gameTextureView_ = scene_->colorView();
        gameTexture_ = gameTextureView_ ? me::render::uiAddTexture(gameTextureView_) : 0;
    }
    gameSize_ = {static_cast<float>(gw), static_cast<float>(gh)};
    scene_->setTarget(0);
}

void EditorApp::drawUi() {
    undoService().beginFrame();
    // A project is opening: the progress screen alone, and in the task's last step over the editor.
    if (loadTask_ && !loadEditorLive_) {
        guard("Loading screen", [this] { drawLoadingScreen(); });
        return;
    }
    // Every panel is guarded: an exception in one (e.g. a broken file) shows an error and the
    // rest of the editor keeps working. ImGui's own error recovery handles push/pop mistakes.
    guard("Menu", [this] { drawMainMenu(); });
    if (!focusTabRequest_.empty()) {
        ImGui::SetWindowFocus(("###" + focusTabRequest_).c_str());
        focusTabRequest_.clear();
    }
    if (projectOpen_) {
        drawDockLayout();
        auto panel = [this](const char* id, bool byDefault, const char* what, void (EditorApp::*draw)()) {
            if (windowOpen(id, byDefault)) guard(what, [this, draw] { (this->*draw)(); });
        };
        panel("PlaySettings", true, "Play settings", &EditorApp::drawPlaySettings);
        panel("Hierarchy", true, "Hierarchy", &EditorApp::drawHierarchy);
        panel("Inspector", true, "Inspector", &EditorApp::drawInspector);
        guard("Scene view", [this] { drawViewport(); });  // always there: the dock space's center
        panel("Game", true, "Game view", &EditorApp::drawGameView);
        panel("Content", true, "Project", &EditorApp::drawContentBrowser);
        // panels that are classes of their own
        auto window = [this](const char* id, bool byDefault, const char* what, Panel& p) {
            if (windowOpen(id, byDefault)) guard(what, [&p] { p.draw(); });
        };
        window("Network", true, "Network", network_);
        window("Console", true, "Console", console_);
        window("Prefs", false, "Prefs", prefs_);
        window("Events", false, "Events", events_);
        window("InputActions", false, "Input actions", inputActions_);
        panel("BuildSettings", false, "Build settings", &EditorApp::drawBuildSettings);
        panel("ProjectSettings", false, "Project settings", &EditorApp::drawProjectSettings);
        panel("PackageManager", false, "Package manager", &EditorApp::drawPackageManager);
        panel("ProjectLayout", false, "Project layout", &EditorApp::drawProjectLayoutWindow);
        panel("Maps", false, "Maps", &EditorApp::drawMapsWindow);
        window("Instances", false, "Instances", instances_);
        if (bool& open = windowOpen("CodeEditor", false)) guard("Code editor", [this, &open] { codeEditor_.draw(&open); });
        forEachPackage("drawWindows", [](EditorPackage& m) { m.drawWindows(); });
        guard("C# windows", [this] { drawManagedWindows(); });  // EditorWindow subclasses (Scripts/Editor)
    } else {
        guard("Start screen", [this] { drawStartScreen(); });
    }
    if (windowOpen("Preferences", false)) guard("Preferences", [this] { drawPreferences(); });
    if (windowOpen("AiAssistants", false)) guard("AI assistants", [this] { drawMcpWindow(); });
    if (windowOpen("UndoHistory", false)) guard("History", [this] { history_.draw(); });
    if (showDemo_) ImGui::ShowDemoWindow(&showDemo_);
    guard("Dialogs", [this] { drawModals(); });
    guard("Code editor", [this] { codeEditor_.drawModals(); });
    drawAgentBar();  // "An AI assistant is using the editor" while it clicks (window on screen only)
    if (loadTask_) {  // the last step of opening: the editor is there, but not usable yet
        guard("Loading screen", [this] { drawLoadingScreen(); });
        return;
    }
    handleShortcuts();

    // One undo step per finished interaction (not per frame of a drag).
    if (!play_.running() && !ImGui::IsAnyItemActive() && !ImGuizmo::IsUsing() && !undoHeld_) edit_.commit();
    // ...and of the other stacks (a node dragged on a canvas: when the mouse button is up)
    bool mouseDown = false;
    for (bool down : ImGui::GetIO().MouseDown) mouseDown = mouseDown || down;
    undoService().endFrame(!ImGui::IsAnyItemActive() && !ImGuizmo::IsUsing() && !mouseDown);
    if (selfTest_) undoSelfTestFrame();
    if (!ImGui::IsAnyItemActive()) savePrefabIfChanged();
}

// ============================================================================ modals

void EditorApp::drawModals() {
    static const char* ids[] = {"",          "###mNewProject", "###mCreate",     "###mDelete", "###mSaveAs",
                                "###mUnsaved", "###mClone",      "###mAddPackage", "###mAbout",  "###mRecovery",
                                "###mBuildTools", "###mDotNetSdk"};
    if (requestedModal_ != Modal::None && !loadTask_) {  // the loading screen would close it
        ImGui::OpenPopup(ids[static_cast<int>(requestedModal_)]);
        requestedModal_ = Modal::None;
    }
    const ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize;
    ImVec2 center = ImGui::GetMainViewport()->GetCenter();

    // ---- new project
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal((std::string(tr("New project")) + " " + ids[1]).c_str(), nullptr, flags)) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::InputText(tr("Name"), newProjectName_, sizeof(newProjectName_));
        ImGui::SetNextItemWidth(380);
        ImGui::InputText("##location", newProjectLocation_, sizeof(newProjectLocation_));
        ImGui::SameLine();
        if (ui::button(tr("Browse..."))) showOpenDialog(DialogKind::ProjectLocation);
        ImGui::SameLine();
        ImGui::TextUnformatted(tr("Location"));
        fs::path target = pathFromUtf8(newProjectLocation_) / pathFromUtf8(newProjectName_);
        ImGui::TextDisabled("%s", pathToUtf8(target).c_str());
        ImGui::TextDisabled("%s", trf("C# namespace: {}", toIdentifier(newProjectName_)).c_str());
        {
            const char* types[] = {tr("Multiplayer (dedicated server)"), tr("Singleplayer (local server)"), tr("Both")};
            ImGui::Combo(tr("Game type"), &newProjectGameType_, types, 3);
            ui::hint(tr("Singleplayer: the game runs its server inside the client; the code is split into server and client all the same. "
                        "Can be changed later (Project Settings > Player)."));
        }
        ImGui::Checkbox(tr("Create a git repository (version control)"), &newProjectGit_);
        bool valid = newProjectName_[0] != 0 && newProjectLocation_[0] != 0;
        ImGui::BeginDisabled(!valid);
        if (ui::button(tr("Create"), ui::Icon::None, nullptr, false, 120)) {
            Project created;
            std::string error;
            if (createProject(options_.engineDir, pathFromUtf8(newProjectLocation_), newProjectName_, static_cast<GameType>(newProjectGameType_), created,
                              &error)) {
                logInfo("{}", trf("Project created: {}", pathToUtf8(created.root)));
                const bool git = newProjectGit_;
                const fs::path root = created.root;
                openProject(created.root, [this, git, root](bool ok) {
                    if (ok && git) initRepository(git_, root, options_.engineDir, true);
                });
                ImGui::CloseCurrentPopup();
            } else {
                logError("{}", trf("Cannot create project: {}", error));
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ui::button(tr("Cancel"), ui::Icon::None, nullptr, false, 120)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ---- clone a project from git
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal((std::string(tr("Clone project from git")) + " " + ids[6]).c_str(), nullptr, flags)) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(460);
        ImGui::InputTextWithHint(tr("URL"), "https://github.com/user/game.git", cloneUrl_, sizeof(cloneUrl_));
        ImGui::SetNextItemWidth(380);
        ImGui::InputText("##location", newProjectLocation_, sizeof(newProjectLocation_));
        ImGui::SameLine();
        if (ui::button(tr("Browse..."))) showOpenDialog(DialogKind::ProjectLocation);
        ImGui::SameLine();
        ImGui::TextUnformatted(tr("Location"));
        const std::string name = repositoryName(cloneUrl_);
        fs::path target = pathFromUtf8(newProjectLocation_) / pathFromUtf8(name);
        if (!name.empty()) ImGui::TextDisabled("%s", pathToUtf8(target).c_str());
        std::error_code ec;
        const bool exists = !name.empty() && fs::exists(target, ec);
        if (exists) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", tr("The folder already exists."));
        ImGui::BeginDisabled(name.empty() || exists || git_.busy());
        if (ui::button(tr("Clone"), ui::Icon::None, nullptr, false, 120)) {
            fs::path location = pathFromUtf8(newProjectLocation_);
            fs::create_directories(location, ec);
            git_.runIn(location, {"clone", cloneUrl_, name}, "clone", [this, target](bool ok, const std::string&) {
                if (!ok) return;
                Project p;
                if (Project::load(target, p)) runOrAskToSaveAll([this, target] { openProject(target); });
                else logWarn("{}", tr("Cloned, but the repository has no .meproject: it is not a Multi Engine project."));
            });
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ui::button(tr("Cancel"), ui::Icon::None, nullptr, false, 120) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ---- create folder / scene / prefab / script
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    const char* createTitle = createKind_ == CreateKind::Folder   ? tr("New folder")
                              : createKind_ == CreateKind::Scene  ? tr("New scene")
                              : createKind_ == CreateKind::Prefab ? tr("New prefab")
                                                                  : tr(scriptKindName(createScriptKind_));
    if (ImGui::BeginPopupModal((std::string(createTitle) + " " + ids[2]).c_str(), nullptr, flags)) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        bool enter = ImGui::InputText(tr("Name"), nameBuffer_, sizeof(nameBuffer_), ImGuiInputTextFlags_EnterReturnsTrue);
        fs::path folder = createFolder_;
        bool valid = nameBuffer_[0] != 0;
        if (createKind_ == CreateKind::Script) {
            folder = scriptFolderFor(project_, createScriptKind_, createFolder_);
            valid = isIdentifier(nameBuffer_);
            if (!valid && nameBuffer_[0]) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", tr("Use letters, digits and _ (a C# type name)."));
            ImGui::TextDisabled("%s", trf("Namespace: {}", scriptNamespace(project_, folder)).c_str());
            switch (createScriptKind_) {
                case ScriptKind::Component:
                    ImGui::TextWrapped("%s", tr("A component is data attached to entities. Fields with [Sync] are sent to clients. Put it in Scripts/Server if only the server needs it."));
                    break;
                case ScriptKind::ServerSystem:
                    ImGui::TextWrapped("%s", tr("A server system runs game logic on the server every tick (authoritative)."));
                    break;
                case ScriptKind::ClientSystem:
                    ImGui::TextWrapped("%s", tr("A client system runs on each client: presentation, input, effects."));
                    break;
                case ScriptKind::Message:
                    ImGui::TextWrapped("%s", tr("A message (RPC) is sent between client and server; the serialization is generated."));
                    break;
                case ScriptKind::Event:
                    ImGui::TextWrapped("%s", tr("An event tells systems and UI of the same world that something happened (emit, [Handler], Read). It never goes over the network. Put it in Shared if both sides use it."));
                    break;
                case ScriptKind::EditorWindow:
                    ImGui::TextWrapped("%s", tr("A window of the editor written in C# (Scripts/Editor): it docks like the editor's own windows and opens from the Tools menu. Editor code never goes into the game."));
                    break;
                case ScriptKind::Inspector:
                    ImGui::TextWrapped("%s", tr("How the Inspector shows one component: buttons, previews, checks. Change the component type in the file (ComponentInspector<Health>)."));
                    break;
            }
        }
        ImGui::TextDisabled("%s", trf("In: {}", pathToUtf8(folder.lexically_relative(project_.root).generic_u8string())).c_str());
        ImGui::BeginDisabled(!valid);
        if (ui::button(tr("Create"), ui::Icon::None, nullptr, false, 120) || (enter && valid)) {
            std::error_code ec;
            std::string error;
            fs::path created;
            switch (createKind_) {
                case CreateKind::Folder:
                    created = uniquePath(folder, nameBuffer_, "");
                    fs::create_directories(created, ec);
                    break;
                case CreateKind::Scene:
                    created = uniquePath(folder, nameBuffer_, ".scene");
                    scene::writeJson(created, json{{"version", scene::kVersion}, {"entities", json::array()}}, &error);
                    break;
                case CreateKind::Prefab: {
                    World temp(edit_.registry());
                    EntityId e = temp.create();
                    temp.add<Transform>(e);
                    std::strncpy(temp.add<Name>(e)->text, nameBuffer_, sizeof(Name::text) - 1);
                    created = uniquePath(folder, nameBuffer_, ".prefab");
                    scene::writeJson(created, json{{"version", scene::kVersion}, {"entities", json::array({scene::saveEntity(temp, e)})}}, &error);
                    break;
                }
                case CreateKind::Script:
                    if (createScriptKind_ == ScriptKind::EditorWindow || createScriptKind_ == ScriptKind::Inspector)
                        ensureEditorScriptsProject(options_.engineDir, project_, &error);  // projects from before Scripts/Editor
                    fs::create_directories(folder, ec);
                    if (createScript(options_.engineDir, project_, createScriptKind_, folder, nameBuffer_, &created, &error)) {
                        openScript(created, 1);
                        if (settings_.autoBuildScripts) build_.scripts.stamp = {};  // build on the next poll
                    }
                    break;
            }
            if (ec) error = ec.message();
            if (!error.empty()) {
                logError("{}", error);
            } else {
                recordFileCreated(created);
                refreshAssets();
                if (createKind_ == CreateKind::Folder) contentFolder_ = created;
                else selectAsset(created);
                logInfo("{}", trf("Created {}", pathToUtf8(created.lexically_relative(project_.root).generic_u8string())));
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ui::button(tr("Cancel"), ui::Icon::None, nullptr, false, 120) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ---- delete
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal((std::string(tr("Delete")) + " " + ids[3]).c_str(), nullptr, flags)) {
        ImGui::TextUnformatted(trf("Delete \"{}\"?", pathToUtf8(deleteTarget_.filename())).c_str());
        ImGui::TextDisabled("%s", tr("Ctrl+Z in the Project window brings it back; when the project closes it goes to the recycle bin."));
        if (deleteTarget_.extension() == ".cs")
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Components of this script stay in scenes as missing data until you remove them."));
        if (ui::button(tr("Delete"), ui::Icon::None, nullptr, false, 120) || ImGui::IsKeyPressed(ImGuiKey_Enter)) {
            deletePath(deleteTarget_);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ui::button(tr("Cancel"), ui::Icon::None, nullptr, false, 120) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ---- save scene as
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal((std::string(tr("Save scene as")) + " " + ids[4]).c_str(), nullptr, flags)) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        bool enter = ImGui::InputText(tr("Name"), nameBuffer_, sizeof(nameBuffer_), ImGuiInputTextFlags_EnterReturnsTrue);
        fs::path folder = inAssets(contentFolder_) ? contentFolder_ : project_.assetsDir() / "Scenes";
        fs::path file = folder / (pathFromUtf8(nameBuffer_).string() + ".scene");
        ImGui::TextDisabled("%s", pathToUtf8(file.lexically_relative(project_.root).generic_u8string()).c_str());
        std::error_code ec;
        if (fs::exists(file, ec)) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("The file exists and will be overwritten."));
        ImGui::BeginDisabled(nameBuffer_[0] == 0);
        if (ui::button(tr("Save"), ui::Icon::None, nullptr, false, 120) || (enter && nameBuffer_[0])) {
            std::string error;
            if (edit_.saveFile(file, &error)) {
                assets_.ensure(file);
                logInfo("{}", trf("Scene saved: {}", pathToUtf8(file.filename())));
                scenes_.continueAfterSave();
            } else {
                logError("{}", error);
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ui::button(tr("Cancel"), ui::Icon::None, nullptr, false, 120)) {
            scenes_.cancelAfterSave();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // ---- unsaved changes
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal((std::string(tr("Unsaved changes")) + " " + ids[5]).c_str(), nullptr, flags)) {
        ImGui::TextUnformatted(trf("Save changes to scene \"{}\"?", scenes_.displayName()).c_str());
        if (ui::button(tr("Save"), ui::Icon::None, nullptr, false, 120)) {
            ImGui::CloseCurrentPopup();
            // without a file: the "Save scene as" dialog, which then continues with the pending action
            if (scenes_.save()) scenes_.continueAfterSave();
        }
        ImGui::SameLine();
        if (ui::button(tr("Don't save"), ui::Icon::None, nullptr, false, 120)) {
            ImGui::CloseCurrentPopup();
            scenes_.discardChanges();  // nothing is dirty any more
            scenes_.continueAfterSave();
        }
        ImGui::SameLine();
        if (ui::button(tr("Cancel"), ui::Icon::None, nullptr, false, 120) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            scenes_.cancelAfterSave();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // ---- add a package (Package Manager)
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal((std::string(tr("Add package from git")) + " " + ids[7]).c_str(), nullptr, flags)) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(460);
        ImGui::InputTextWithHint(tr("URL"), "https://github.com/user/package.git#v1.0", packageUrl_, sizeof(packageUrl_));
        ui::hint(tr("Optional: #tag or #branch at the end picks a version."));
        ImGui::TextWrapped("%s", tr("Cloned into Packages/ of this project. Its C# (Scripts/Shared, Server, Client) is compiled with the game, its C++ (Native/) is built against the engine's SDK."));
        ImGui::BeginDisabled(packageUrl_[0] == 0 || git_.busy());
        if (ui::button(tr("Add"), ui::Icon::None, nullptr, false, 120)) {
            addPackageFromGit(packageUrl_);
            packageUrl_[0] = 0;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ui::button(tr("Cancel"), ui::Icon::None, nullptr, false, 120) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ---- about
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal((std::string(tr("About Multi Engine")) + " " + ids[8]).c_str(), nullptr, flags)) {
        drawAbout();
        if (ui::button(tr("Close"), ui::Icon::None, nullptr, false, 120) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ---- build tools: the compiler on this computer, the engine's rebuild, C++ of packages (BuildTools.cpp)
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal((std::string(tr("Build Tools")) + " " + ids[10]).c_str(), nullptr, flags)) {
        drawBuildTools();
        if (ui::button(tr("Close"), ui::Icon::None, nullptr, false, 120) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ---- no .NET SDK for the scripts
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal((std::string(tr(".NET SDK needed")) + " " + ids[11]).c_str(), nullptr, flags)) {
        for (const std::string& line : build_.scripts.messages()) ImGui::TextUnformatted(line.c_str());
        ImGui::TextUnformatted(tr("Install the SDK (not only the runtime), then build the scripts again (Ctrl+R)."));
        if (ui::button(tr("Download"), ui::Icon::None, nullptr, false, 160)) openUrl(dotNetSdkUrl());
        ImGui::SameLine();
        if (ui::button(tr("Close"), ui::Icon::None, nullptr, false, 120) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ---- recovery of unsaved changes after a crash
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal((std::string(tr("Recover unsaved changes")) + " " + ids[9]).c_str(), nullptr, flags)) {
        std::error_code ec;
        ImGui::TextUnformatted(tr("The editor did not close normally last time."));
        ImGui::TextUnformatted(trf("A copy of the scene \"{}\" with unsaved changes was kept ({}).", scenes_.displayName(),
                                   formatFileTime(fs::last_write_time(scenes_.recoveryCandidate(), ec)))
                                   .c_str());
        if (ui::button(tr("Restore"), ui::Icon::None, nullptr, false, 160)) {
            scenes_.restoreRecovery();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ui::button(tr("Discard"), ui::Icon::None, nullptr, false, 160)) {
            scenes_.discardRecovery();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

}  // namespace me::editor
