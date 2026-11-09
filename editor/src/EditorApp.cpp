// EditorApp: project / scene / script / asset management, play mode, menus and dialogs.
// Panels are in EditorPanels.cpp, EditorViewport.cpp and ContentBrowser.cpp.
#include "EditorApp.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <regex>
#include <sstream>

#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_video.h>
#include <imgui_impl_vulkan.h>
#include <imgui_internal.h>
// clang-format off
#include <ImGuizmo.h>
// clang-format on

#include "LogBuffer.h"
#include "ModelImporter.h"
#include "Platform.h"
#include "me/assets/Mesh.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/world/Builtins.h"

#ifdef ME_WITH_DOTNET
#include "me/scripting/ManagedModule.h"
#endif

namespace me::editor {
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

EditorApp::EditorApp() = default;
EditorApp::~EditorApp() = default;

bool EditorApp::init(render::AppWindow& window, const EditorOptions& options) {
    app_ = &window;
    window_ = window.window();
    ctx_ = &window.context();
    scene_ = &window.scene();
    options_ = options;
    settingsFile_ = options_.userDir / "settings.json";
    if (!settings_.load(settingsFile_)) {  // first start
        settings_.language = systemLanguage();
        saveSettings();
    }
    setLanguage(settings_.language);

    playSettings_.clientCount = 2;
    playSettings_.network = {.latencyMs = 60, .jitterMs = 10, .lossPercent = 2};
    for (int i = 0; i < 3; ++i) dialogRequests_[i] = {this, static_cast<DialogKind>(i)};
    // New projects go next to the last one by default (or next to the engine).
    fs::path location = options_.engineDir.parent_path();
    if (!settings_.recentProjects.empty()) location = pathFromUtf8(settings_.recentProjects.front()).parent_path();
    std::strncpy(newProjectLocation_, pathToUtf8(location.make_preferred()).c_str(), sizeof(newProjectLocation_) - 1);

    scene_->setMeshLoader([this](uint64_t id, MeshData& out) {
        return assets_.isOpen() && readMesh(assets_.importedPath(id, ".mesh"), out);
    });

    // A project from the command line, the last one (if set in preferences), or the hub.
    if (!options_.project.empty()) openProject(options_.project);
    else if (settings_.openLastProject && !settings_.recentProjects.empty()) openProject(pathFromUtf8(settings_.recentProjects.front()));
    return true;
}

void EditorApp::shutdown() {
    if (buildThread_.joinable()) buildThread_.join();
    stopPlay();
    savePrefabIfChanged();
    prefabWorld_.reset();
    if (gameBuildThread_.joinable()) gameBuildThread_.join();
    git_.close();
    saveSettings();
    setActiveAssets(nullptr);
    managedModule_.reset();
}

void EditorApp::saveSettings() { settings_.save(settingsFile_); }

void EditorApp::writeEngineProps() {
    // Machine-specific, so it lives in Library/ (never in git); Scripts/Directory.Build.props imports it.
    std::string engine = pathToUtf8(fs::absolute(options_.engineDir).lexically_normal().make_preferred());
    while (!engine.empty() && (engine.back() == '\\' || engine.back() == '/')) engine.pop_back();
    std::error_code ec;
    fs::create_directories(project_.libraryDir(), ec);
    std::ofstream out(project_.libraryDir() / "Engine.props", std::ios::binary | std::ios::trunc);
    out << "<Project>\n  <!-- Written by the Multi Engine editor: where the engine is on this machine. -->\n"
           "  <PropertyGroup>\n    <MultiEngineDir>"
        << engine << "</MultiEngineDir>\n  </PropertyGroup>\n</Project>\n";
}

void EditorApp::requestQuit() {
    runOrAskToSave([this] { quit_ = true; });
}

void EditorApp::onFocusGained() {
    // Files may have been added/changed outside the editor (Explorer, VS Code, git, ...).
    if (projectOpen_) {
        refreshAssets();
        git_.refresh();
    }
}

std::string EditorApp::title() const {
    if (!projectOpen_) return "Multi Engine";
    return "Multi Engine - " + project_.name + " - " + sceneDisplayName() + (edit_.dirty() ? "*" : "");
}

// ============================================================================ project

bool EditorApp::openProject(const fs::path& folder) {
    Project project;
    std::string error;
    if (!Project::load(folder, project, &error)) {
        logError("{}", trf("Cannot open project: {}", error));
        return false;
    }
    closeProject();
    project_ = project;
    if (project_.engineVersion != kEngineVersion) {
        logInfo("{}", trf("Project upgraded to engine version {}", kEngineVersion));
        project_.save();
    }
    writeEngineProps();
    playSettings_.server.tickRate = project_.tickRate;
    playSettings_.server.interestRadius = project_.interestRadius;
    git_.open(project_.root);
    if (!assets_.open(project_.root, &error)) {
        logError("{}", trf("Cannot open project: {}", error));
        return false;
    }
    setActiveAssets(&assets_);
    scene_->invalidateAllMeshes();
    projectOpen_ = true;
    contentFolder_ = project_.assetsDir();
    refreshAssets();
    settings_.addRecent(project_.root);
    saveSettings();

    loadManagedModule();
    fs::path startup = project_.root / pathFromUtf8(project_.startupScene);
    std::error_code ec;
    if (!project_.startupScene.empty() && fs::exists(startup, ec)) openScene(startup);
    else newScene();

    scriptStamp_ = newestScriptTime();
    if (scriptsOutdated()) {
        logInfo("{}", tr("Scripts changed since the last build - building..."));
        startScriptBuild();
    }
    logInfo("{}", trf("Project opened: {} ({})", project_.name, pathToUtf8(project_.root)));
    return true;
}

void EditorApp::closeProject() {
    stopPlay();
    git_.close();
    if (buildThread_.joinable()) buildThread_.join();
    buildState_ = 0;
    savePrefabIfChanged();
    prefabWorld_.reset();
    prefabFile_.clear();
    edit_.clear();
    selected_ = kInvalidEntity;
    selectedAsset_.clear();
    inspectAsset_ = false;
    setActiveAssets(nullptr);
    assets_.close();
    scene_->invalidateAllMeshes();
    projectOpen_ = false;
}

void EditorApp::loadManagedModule() {
#ifdef ME_WITH_DOTNET
    std::string error;
    managedModule_ = ManagedModule::load(options_.managedDir, project_.managedDir(), &error);
    if (!managedModule_) logError("{}", trf("C# could not be loaded: {}", error));
#endif
    rebuildTypes();
}

void EditorApp::rebuildTypes() {
    savePrefabIfChanged();
    prefabWorld_.reset();
#ifdef ME_WITH_DOTNET
    edit_.rebuildTypes(managedModule_.get());
#else
    edit_.rebuildTypes(nullptr);
#endif
    if (selected_ != kInvalidEntity && !edit_.world().alive(selected_)) selected_ = kInvalidEntity;
    if (!prefabFile_.empty()) loadPrefabForEditing(prefabFile_);
}

// ============================================================================ scenes

std::string EditorApp::sceneDisplayName() const {
    return edit_.file().empty() ? std::string(tr("Untitled")) : pathToUtf8(edit_.file().stem());
}

void EditorApp::newScene() {
    edit_.clear();
    selected_ = kInvalidEntity;
}

bool EditorApp::openScene(const fs::path& file) {
    std::string error;
    if (!edit_.loadFile(file, &error)) {
        logError("{}", trf("Cannot open scene: {}", error));
        return false;
    }
    selected_ = kInvalidEntity;
    logInfo("{}", trf("Scene opened: {} ({} entities)", pathToUtf8(file.filename()), edit_.world().entityCount()));
    return true;
}

bool EditorApp::saveScene() {
    if (!projectOpen_) return false;
    if (edit_.file().empty()) {
        std::strncpy(nameBuffer_, "Main", sizeof(nameBuffer_) - 1);
        openModal(Modal::SaveSceneAs);
        return false;
    }
    std::string error;
    if (!edit_.saveFile(edit_.file(), &error)) {
        logError("{}", trf("Cannot save scene: {}", error));
        return false;
    }
    assets_.ensure(edit_.file());
    logInfo("{}", trf("Scene saved: {}", pathToUtf8(edit_.file().filename())));
    return true;
}

void EditorApp::runOrAskToSave(std::function<void()> action) {
    if (projectOpen_ && edit_.dirty()) {
        afterSave_ = std::move(action);
        openModal(Modal::Unsaved);
    } else {
        action();
    }
}

// ============================================================================ scripts

fs::file_time_type EditorApp::newestScriptTime() const {
    return projectOpen_ ? newestIn(project_.scriptsDir(), true) : fs::file_time_type{};
}

bool EditorApp::scriptsOutdated() const {
    std::error_code ec;
    fs::file_time_type oldestDll = fs::file_time_type::max();
    for (const char* dll : {"Game.Shared.dll", "Game.Server.dll", "Game.Client.dll"}) {
        fs::path p = project_.managedDir() / dll;
        if (!fs::exists(p, ec)) return true;
        oldestDll = std::min(oldestDll, fs::last_write_time(p, ec));
    }
    return newestScriptTime() > oldestDll;
}

void EditorApp::startScriptBuild() {
    if (!projectOpen_ || buildState_ == 1) return;
    if (buildThread_.joinable()) buildThread_.join();
    buildState_ = 1;
    buildErrors_ = 0;
    logInfo("{}", trf("Building scripts: {}", pathToUtf8(project_.solution().filename())));
#ifdef _WIN32
    // vcvars may have set Platform=x64, which breaks "dotnet build" of a .sln (MSB4126)
    std::string cmd = "cmd.exe /d /s /c \"cd /d " + quoted(project_.root) + " && set Platform=&& dotnet build " +
                      quoted(project_.solution()) + " -nologo -v:minimal -clp:NoSummary\"";
#else
    std::string cmd = "cd " + quoted(project_.root) + " && dotnet build " + quoted(project_.solution()) +
                      " -nologo -v:minimal -clp:NoSummary";
#endif
    buildThread_ = std::thread([this, cmd] {
        int rc = runCaptured(cmd, [this](std::string_view line) {
            if (line.empty()) return;
            if (line.find(": error ") != std::string_view::npos) {
                ++buildErrors_;
                logError("{}", line);
            } else if (line.find(": warning ") != std::string_view::npos) {
                logWarn("{}", line);
            } else {
                logInfo("[dotnet] {}", line);
            }
        });
        buildState_ = (rc == 0 && buildErrors_ == 0) ? 2 : 3;
    });
}

void EditorApp::pollScriptChanges(float dt) {
    if (!projectOpen_) return;
    scriptPollTimer_ += dt;
    if (scriptPollTimer_ < 1.0f) return;
    scriptPollTimer_ = 0;
    auto stamp = newestScriptTime();
    if (stamp == scriptStamp_) return;
    scriptStamp_ = stamp;
    if (settings_.autoBuildScripts && buildState_ != 1) startScriptBuild();
}

void EditorApp::onScriptBuildFinished(bool ok) {
    lastBuildFailed_ = !ok;
    if (!ok) {
        logError("{}", trf("Script build failed ({} errors). Double-click an error to open it.", buildErrors_.load()));
        playAfterBuild_ = false;
        if (buildAfterScripts_) logError("{}", tr("Game build cancelled: fix the script errors first."));
        buildAfterScripts_ = false;
        return;
    }
    logInfo("{}", tr("Scripts built."));
#ifdef ME_WITH_DOTNET
    if (!managedModule_) {
        loadManagedModule();
    } else if (session_) {
        managedModule_->reload(false);  // systems only; components can change after Stop
    } else if (managedModule_->reload(true)) {
        rebuildTypes();
    }
#endif
    if (playAfterBuild_) {
        playAfterBuild_ = false;
        startPlay();
    }
    if (buildAfterScripts_) {
        buildAfterScripts_ = false;
        startGameBuild(runAfterBuild_, true);
    }
    git_.refresh();
}

// ============================================================================ assets

bool EditorApp::inAssets(const fs::path& path) const { return projectOpen_ && isUnder(path, project_.assetsDir()); }

void EditorApp::refreshAssets() {
    if (!assets_.isOpen()) return;
    assets_.refresh();
    for (AssetId id : importOutdatedModels(assets_)) scene_->invalidateMesh(id);
    std::error_code ec;
    if (!selectedAsset_.empty() && !fs::exists(selectedAsset_, ec)) {
        selectedAsset_.clear();
        inspectAsset_ = false;
    }
    if (!contentFolder_.empty() && !fs::is_directory(contentFolder_, ec)) contentFolder_ = project_.assetsDir();
}

void EditorApp::importAssetFiles(const std::vector<fs::path>& files, const fs::path& folder) {
    if (!projectOpen_) return;
    fs::path last;
    for (const fs::path& source : files) {
        std::error_code ec;
        fs::path target = folder;
        // C# files only compile inside Scripts/
        if (source.extension() == ".cs" && !isUnder(folder, project_.scriptsDir())) target = project_.scriptsDir() / "Shared";
        if (!inAssets(target) && !isUnder(target, project_.scriptsDir())) target = project_.assetsDir();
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
    if (!projectOpen_ || !path) return;
    importAssetFiles({pathFromUtf8(path)}, contentFolder_.empty() ? project_.assetsDir() : contentFolder_);
}

void EditorApp::selectAsset(const fs::path& path) {
    if (prefabFile_ != path) savePrefabIfChanged();
    selectedAsset_ = path;
    inspectAsset_ = !path.empty();
    if (AssetDatabase::typeFromExtension(path) == AssetType::Prefab) loadPrefabForEditing(path);
    else {
        prefabWorld_.reset();
        prefabFile_.clear();
    }
}

bool EditorApp::createPrefabFromEntity(EntityId e, const fs::path& folder) {
    World& world = edit_.world();
    if (!world.alive(e)) return false;
    json data = edit_.saveEntity(e);
    data.erase("id");
    // A prefab is placed by whoever instantiates it: reset position and heading.
    if (data["components"].contains(kTransformName)) {
        data["components"][kTransformName]["position"] = json::array({0, 0, 0});
        data["components"][kTransformName]["yaw"] = 0;
    }
    std::string name = "Entity";
    if (const Name* n = world.get<Name>(e); n && n->text[0]) name = n->text;
    fs::path file = uniquePath(inAssets(folder) ? folder : project_.assetsDir() / "Prefabs", name, ".prefab");
    std::string error;
    if (!scene::writeJson(file, json{{"version", scene::kVersion}, {"entities", json::array({data})}}, &error)) {
        logError("{}", error);
        return false;
    }
    refreshAssets();
    logInfo("{}", trf("Prefab created: {}", pathToUtf8(file.lexically_relative(project_.root))));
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
    if (session_) return kInvalidEntity;
    const AssetInfo* info = assets_.find(asset);
    if (!info) return kInvalidEntity;
    EntityId e = kInvalidEntity;
    if (info->type == AssetType::Model) {
        e = edit_.createEntity(pathToUtf8(info->path.stem()).c_str());
        edit_.world().add<Model>(e)->mesh = asset;
    } else if (info->type == AssetType::Prefab) {
        json data;
        std::string error;
        if (!scene::readJson(info->path, data, &error)) {
            logError("{}", error);
            return kInvalidEntity;
        }
        const json& entity = data.contains("entities") && !data["entities"].empty() ? data["entities"][0] : data;
        e = edit_.instantiate(entity);
        if (e == kInvalidEntity) return e;
        if (!edit_.world().get<Name>(e)) std::strncpy(edit_.world().add<Name>(e)->text, pathToUtf8(info->path.stem()).c_str(), sizeof(Name::text) - 1);
    } else if (info->type == AssetType::Scene) {
        fs::path file = info->path;
        runOrAskToSave([this, file] { openScene(file); });
        return kInvalidEntity;
    } else {
        return kInvalidEntity;
    }
    Transform* t = edit_.world().add<Transform>(e);
    t->position = position;
    edit_.markChanged();
    selected_ = e;
    inspectAsset_ = false;
    return e;
}

void EditorApp::deletePath(const fs::path& path) {
    std::error_code ec;
    std::string error;
    if (!moveToTrash(path, &error)) {
        logError("{}", trf("Cannot delete {}: {}", pathToUtf8(path.filename()), error));
        return;
    }
    fs::path meta = path;
    meta += ".meta";
    if (fs::exists(meta, ec)) moveToTrash(meta);
    logInfo("{}", trf("Moved to the recycle bin: {}", pathToUtf8(path.filename())));
    if (!edit_.file().empty() && (edit_.file() == path || isUnder(edit_.file(), path))) edit_.setFile({});
    if (selectedAsset_ == path || isUnder(selectedAsset_, path)) selectAsset({});
    if (contentFolder_ == path || isUnder(contentFolder_, path)) contentFolder_ = path.parent_path();
    refreshAssets();
}

bool EditorApp::movePath(const fs::path& from, const fs::path& toFolder) {
    if (from == toFolder || isUnder(toFolder, from) || from.parent_path() == toFolder) return false;
    const bool fromAssets = inAssets(from), toAssets = inAssets(toFolder) || toFolder == project_.assetsDir();
    if (fromAssets != toAssets) {
        logWarn("{}", tr("Files can only be moved within Assets or within Scripts."));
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
    if (selectedAsset_ == from) selectedAsset_ = target;
    if (prefabFile_ == from) prefabFile_ = target;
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
    if (inAssets(from)) {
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
    if (selectedAsset_ == from) selectedAsset_ = target;
    if (prefabFile_ == from) prefabFile_ = target;
    if (contentFolder_ == from) contentFolder_ = target;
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
    refreshAssets();
    selectAsset(target);
}

void EditorApp::openPath(const fs::path& path) {
    std::error_code ec;
    if (fs::is_directory(path, ec)) {
        contentFolder_ = path;
        return;
    }
    switch (AssetDatabase::typeFromExtension(path)) {
        case AssetType::Scene: {
            if (session_) stopPlay();
            runOrAskToSave([this, path] { openScene(path); });
            return;
        }
        case AssetType::Prefab:
        case AssetType::Model: selectAsset(path); return;
        default: break;
    }
    if (isTextLike(path)) openInScriptEditor(settings_.scriptEditor, project_.root, path);
    else openWithDefaultApp(path);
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
                runOrAskToSave([this, folder] { openProject(folder); });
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
        }
    }
}

// ============================================================================ prefab inspector

void EditorApp::loadPrefabForEditing(const fs::path& file) {
    prefabWorld_ = std::make_unique<World>(edit_.registry());
    prefabEntity_ = kInvalidEntity;
    prefabMissing_ = json::object();
    prefabFile_ = file;
    prefabChanged_ = false;
    json data;
    std::string error;
    if (!scene::readJson(file, data, &error)) {
        logError("{}", error);
        return;
    }
    json entity = data.contains("entities") && data["entities"].is_array() && !data["entities"].empty() ? data["entities"][0] : data;
    if (entity.contains("components") && entity["components"].is_object()) {
        for (const auto& [name, fields] : entity["components"].items())
            if (!edit_.registry().find(name)) prefabMissing_[name] = fields;
        for (const auto& [name, fields] : prefabMissing_.items()) entity["components"].erase(name);
    }
    prefabEntity_ = scene::loadEntity(*prefabWorld_, entity);
}

void EditorApp::savePrefabIfChanged() {
    if (!prefabChanged_ || !prefabWorld_ || prefabEntity_ == kInvalidEntity || prefabFile_.empty()) return;
    prefabChanged_ = false;
    json entity = scene::saveEntity(*prefabWorld_, prefabEntity_);
    for (const auto& [name, fields] : prefabMissing_.items()) entity["components"][name] = fields;
    std::string error;
    if (!scene::writeJson(prefabFile_, json{{"version", scene::kVersion}, {"entities", json::array({entity})}}, &error))
        logError("{}", error);
}

// ============================================================================ play mode

void EditorApp::startPlay() {
    if (session_ || !projectOpen_) return;
    if (buildState_ == 1) {
        playAfterBuild_ = true;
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
    playSettings_.sceneJson = edit_.save().dump();
    session_ = std::make_unique<PlaySession>(*managedModule_, playSettings_);
    if (!session_->start()) {
        session_.reset();
        return;
    }
    paused_ = false;
    inputClient_ = nullptr;
    // Like a real game: you start as the first client's player (the server world is one click away).
    viewedPlayWorld_ = session_->clientCount() > 0 ? 1 : 0;
    lastReliable_ = lastUnreliable_ = 0;
    std::fill(std::begin(reliableKBs_), std::end(reliableKBs_), 0.0f);
    std::fill(std::begin(unreliableKBs_), std::end(unreliableKBs_), 0.0f);
    logInfo("{}", trf("Play: server + {} client(s)", playSettings_.clientCount));
#else
    logError("{}", tr("This editor was built without .NET - C# gameplay is not available."));
#endif
}

void EditorApp::stopPlay() {
    if (!session_) return;
    inputClient_ = nullptr;
    session_.reset();
    if (selected_ != kInvalidEntity && !edit_.world().alive(selected_)) selected_ = kInvalidEntity;
    logInfo("{}", tr("Stop"));
}

int EditorApp::playWorldCount() const { return session_ ? 1 + session_->clientCount() : 0; }

World* EditorApp::playWorld(int index) {
    if (!session_) return nullptr;
    if (index == 0) return &session_->server().world();
    if (index - 1 < session_->clientCount()) return &session_->client(index - 1).world();
    return nullptr;
}

ClientHost* EditorApp::playClient(int index) {
    if (!session_ || index <= 0 || index - 1 >= session_->clientCount()) return nullptr;
    return &session_->client(index - 1);
}

std::string EditorApp::playWorldName(int index) const {
    if (index == 0) return tr("Server");
    ClientHost* c = const_cast<EditorApp*>(this)->playClient(index);
    return c ? trf("Client {} (player {})", index - 1, c->id()) : std::string("?");
}

World* EditorApp::viewedWorld() {
    if (session_) return playWorld(viewedPlayWorld_);
    return projectOpen_ ? &edit_.world() : nullptr;
}

void EditorApp::update(float dt) {
    processDialogResults();
    int state = buildState_.load();
    if (state == 2 || state == 3) {
        buildState_ = 0;
        if (buildThread_.joinable()) buildThread_.join();
        onScriptBuildFinished(state == 2);
    }
    pollScriptChanges(dt);

    // git: results of finished commands; a light refresh now and then (files change outside too)
    git_.update();
    gitTimer_ += dt;
    if (projectOpen_ && gitTimer_ > 10.0f) {
        gitTimer_ = 0;
        git_.refresh();
    }
    // game build + processes started from the editor
    int gameState = gameBuildState_.load();
    if (gameState == 2 || gameState == 3) {
        gameBuildState_ = 0;
        if (gameBuildThread_.joinable()) gameBuildThread_.join();
        onGameBuildFinished(gameState == 2);
    }
    for (auto it = running_.begin(); it != running_.end();) {
        if (it->process->running()) {
            ++it;
            continue;
        }
        logInfo("{}", trf("{} exited (code {})", it->label, it->process->exitCode()));
        it = running_.erase(it);
    }

    fps_ = fps_ * 0.95f + (dt > 0 ? 1.0f / dt : 0) * 0.05f;
    if (!session_) return;
    updatePlayInput(viewportActive_);
    if (!paused_ || stepOnce_) {
        float step = stepOnce_ ? 1.0f / 60.0f : dt * timeScale_;
        session_->update(std::min(step, 0.1f));
        stepOnce_ = false;
    }
    playInput_.endFrame();
    // camera behind the controlled player
    if (ClientHost* client = controllingPlayer() ? playClient(viewedPlayWorld_) : nullptr) {
        EntityId own = render::findOwnEntity(client->world(), *client);
        Transform t;
        if (own != kInvalidEntity && client->sampleTransform(own, t)) followCamera_.follow(t.position, dt);
    }
    sampleStats(dt);
}

void EditorApp::sampleStats(float dt) {
    statsTimer_ += dt;
    if (statsTimer_ < 1.0f) return;
    statsTimer_ -= 1.0f;
    const auto& s = session_->server().stats();
    reliableKBs_[statsOffset_] = static_cast<float>(s.reliableBytes - lastReliable_) / 1024.0f;
    unreliableKBs_[statsOffset_] = static_cast<float>(s.unreliableBytes - lastUnreliable_) / 1024.0f;
    statsOffset_ = (statsOffset_ + 1) % kHistory;
    lastReliable_ = s.reliableBytes;
    lastUnreliable_ = s.unreliableBytes;
}

// ============================================================================ frame + menus

void EditorApp::beginUiFrame() {
    ImGuizmo::BeginFrame();
    // The scene target follows the size the viewport panel asked for last frame.
    uint32_t w = static_cast<uint32_t>(std::max(1.0f, requestedViewportSize_.x));
    uint32_t h = static_cast<uint32_t>(std::max(1.0f, requestedViewportSize_.y));
    viewportTexture_ = app_->sceneTexture(w, h);
    viewportSize_ = {static_cast<float>(w), static_cast<float>(h)};
}

void EditorApp::drawUi() {
    drawMainMenu();
    if (projectOpen_) {
        drawDockLayout();
        drawPlaySettings();
        drawHierarchy();
        drawInspector();
        drawViewport();
        drawContentBrowser();
        drawNetworkPanel();
        drawConsole();
        if (showVersionControl_) drawVersionControl();
        if (showBuild_) drawBuildWindow();
    } else {
        drawHub();
    }
    if (showPreferences_) drawPreferences();
    if (showDemo_) ImGui::ShowDemoWindow(&showDemo_);
    drawModals();
    handleShortcuts();

    // One undo step per finished interaction (not per frame of a drag).
    if (!session_ && !ImGui::IsAnyItemActive() && !ImGuizmo::IsUsing()) edit_.commit();
    if (!ImGui::IsAnyItemActive()) savePrefabIfChanged();
}

void EditorApp::handleShortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || !projectOpen_) return;
    const bool ctrl = io.KeyCtrl;
    if (ImGui::IsKeyPressed(ImGuiKey_F5, false)) session_ ? stopPlay() : startPlay();
    if (ImGui::IsKeyPressed(ImGuiKey_F6, false) && session_) paused_ = !paused_;
    if (ctrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_B, false)) startScriptBuild();
    if (ctrl && io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_B, false) && gameBuildState_ != 1) startGameBuild(false);
    if (ImGui::IsKeyPressed(ImGuiKey_F7, false) && gameBuildState_ != 1) startGameBuild(true);
    if (session_) return;
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) saveScene();
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_N, false)) runOrAskToSave([this] { newScene(); });
    if (ctrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z)) {
        if (edit_.undo() && selected_ != kInvalidEntity && !edit_.world().alive(selected_)) selected_ = kInvalidEntity;
    }
    if ((ctrl && ImGui::IsKeyPressed(ImGuiKey_Y)) || (ctrl && io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z))) {
        if (edit_.redo() && selected_ != kInvalidEntity && !edit_.world().alive(selected_)) selected_ = kInvalidEntity;
    }
}

void EditorApp::drawMainMenu() {
    if (!ImGui::BeginMainMenuBar()) return;
    const bool editing = projectOpen_ && !session_;

    if (ImGui::BeginMenu(tr("File"))) {
        if (ImGui::MenuItem(tr("Projects (hub)..."), nullptr, false, projectOpen_)) runOrAskToSave([this] { closeProject(); });
        if (ImGui::MenuItem(tr("New project..."))) runOrAskToSave([this] { openModal(Modal::NewProject); });
        if (ImGui::MenuItem(tr("Open project..."))) showOpenDialog(DialogKind::OpenProject);
        if (ImGui::MenuItem(tr("Clone project from git..."))) runOrAskToSave([this] { openModal(Modal::CloneProject); });
        if (ImGui::BeginMenu(tr("Recent projects"), !settings_.recentProjects.empty())) {
            for (const auto& p : settings_.recentProjects) {
                if (ImGui::MenuItem(p.c_str())) {
                    fs::path folder = pathFromUtf8(p);
                    runOrAskToSave([this, folder] { openProject(folder); });
                }
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("New scene"), "Ctrl+N", false, editing)) runOrAskToSave([this] { newScene(); });
        if (ImGui::MenuItem(tr("Save scene"), "Ctrl+S", false, editing)) saveScene();
        if (ImGui::MenuItem(tr("Save scene as..."), nullptr, false, editing)) {
            std::strncpy(nameBuffer_, sceneDisplayName().c_str(), sizeof(nameBuffer_) - 1);
            openModal(Modal::SaveSceneAs);
        }
        if (ImGui::MenuItem(tr("Set as startup scene"), nullptr, false, editing && !edit_.file().empty())) {
            project_.startupScene = pathToUtf8(edit_.file().lexically_relative(project_.root).generic_u8string());
            std::string error;
            if (!project_.save(&error)) logError("{}", error);
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Open scripts in code editor"), nullptr, false, projectOpen_))
            openInScriptEditor(settings_.scriptEditor, project_.root, project_.solution());
        if (ImGui::MenuItem(tr("Show project folder"), nullptr, false, projectOpen_)) revealInFileManager(project_.root);
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Exit"), "Alt+F4")) requestQuit();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Build"), projectOpen_)) {
        const bool idle = gameBuildState_ != 1;
        if (ImGui::MenuItem(tr("Build scripts"), "Ctrl+B", false, buildState_ != 1)) startScriptBuild();
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Build game"), "Ctrl+Shift+B", false, idle)) startGameBuild(false);
        if (ImGui::MenuItem(tr("Build and run"), "F7", false, idle)) startGameBuild(true);
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Run server"), nullptr, false, idle)) runServer();
        if (ImGui::MenuItem(tr("Run client"), nullptr, false, idle)) runClient();
        if (ImGui::MenuItem(tr("Stop game"), nullptr, false, !running_.empty())) stopGame();
        ImGui::Separator();
        ImGui::MenuItem(tr("Build & run window"), nullptr, &showBuild_);
        if (ImGui::MenuItem(tr("Show builds folder"))) {
            std::error_code ec;
            fs::create_directories(project_.buildsDir(), ec);
            revealInFileManager(project_.buildsDir());
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Engine"))) {
        if (ImGui::MenuItem(tr("Rebuild editor from source"))) runOrAskToSave([this] { rebuildEditorFromSource(); });
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Closes the editor, compiles the engine and the editor (build.bat) and starts it again."));
        if (ImGui::MenuItem(tr("Show engine folder"))) revealInFileManager(options_.engineDir);
        ImGui::Separator();
        ImGui::TextDisabled("Multi Engine %s", kEngineVersion);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Edit"))) {
        if (ImGui::MenuItem(tr("Undo"), "Ctrl+Z", false, editing && edit_.canUndo())) edit_.undo();
        if (ImGui::MenuItem(tr("Redo"), "Ctrl+Y", false, editing && edit_.canRedo())) edit_.redo();
        ImGui::Separator();
        const bool hasEntity = editing && selected_ != kInvalidEntity && !inspectAsset_;
        if (ImGui::MenuItem(tr("Duplicate"), "Ctrl+D", false, hasEntity)) selected_ = edit_.duplicate(selected_);
        if (ImGui::MenuItem(tr("Delete"), "Del", false, hasEntity)) {
            edit_.destroy(selected_);
            selected_ = kInvalidEntity;
        }
        ImGui::Separator();
        if (ImGui::BeginMenu("Language / Język")) {
            for (int i = 0; i < kLanguageCount; ++i) {
                Language l = static_cast<Language>(i);
                if (ImGui::MenuItem(languageNativeName(l), nullptr, language() == l)) {
                    setLanguage(l);
                    settings_.language = l;
                    saveSettings();
                }
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(tr("Preferences..."))) showPreferences_ = true;
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Entity"), editing)) {
        Vec3 at = placementPoint();
        if (ImGui::MenuItem(tr("Empty entity"))) {
            selected_ = edit_.createEntity("Entity");
            edit_.world().get<Transform>(selected_)->position = at;
            inspectAsset_ = false;
        }
        if (ImGui::MenuItem(tr("3D object (cube)"))) {
            selected_ = edit_.createEntity("Object");
            edit_.world().get<Transform>(selected_)->position = at;
            edit_.world().add<Model>(selected_);
            inspectAsset_ = false;
        }
        if (ImGui::MenuItem(tr("Server-only marker (spawner, start point, ...)"))) {
            selected_ = edit_.createEntity("Marker");
            edit_.world().get<Transform>(selected_)->position = at;
            edit_.world().add(edit_.registry().idOf(kServerOnlyName), selected_);
            inspectAsset_ = false;
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("View"))) {
        if (ImGui::MenuItem(tr("Reset window layout"))) {
            layoutBuilt_ = false;
            forceLayout_ = true;
        }
        if (ImGui::MenuItem(tr("Show server-only markers"), nullptr, &settings_.showServerMarkers)) saveSettings();
        if (ImGui::MenuItem(tr("Show all colliders"), nullptr, &settings_.showColliders)) saveSettings();
        ImGui::MenuItem(tr("Version control"), nullptr, &showVersionControl_);
        ImGui::MenuItem(tr("Build & run window"), nullptr, &showBuild_);
        ImGui::MenuItem(tr("ImGui demo"), nullptr, &showDemo_);
        ImGui::EndMenu();
    }

    // Play controls, centered
    float width = 330.0f;
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + 20.0f, (ImGui::GetWindowWidth() - width) * 0.5f));
    ImGui::BeginDisabled(!projectOpen_);
    if (!session_) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.95f, 0.45f, 1));
        if (ImGui::MenuItem(playAfterBuild_ ? tr("> Play (waiting for build)") : tr("> Play (F5)"))) startPlay();
        ImGui::PopStyleColor();
    } else {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.45f, 0.4f, 1));
        if (ImGui::MenuItem(tr("[] Stop (F5)"))) stopPlay();
        ImGui::PopStyleColor();
        if (ImGui::MenuItem(paused_ ? tr("|> Resume (F6)") : tr("|| Pause (F6)"))) paused_ = !paused_;
        if (paused_ && ImGui::MenuItem(tr(">| Step"))) stepOnce_ = true;
    }
    ImGui::EndDisabled();

    std::string status = !projectOpen_ ? std::string() : session_ ? (paused_ ? tr("paused") : tr("playing")) : tr("editing");
    std::string build;
    ImVec4 buildColor(0.6f, 0.6f, 0.6f, 1);
    if (buildState_ == 1) {
        build = tr("C#: building...");
        buildColor = ImVec4(1.0f, 0.8f, 0.35f, 1);
    } else if (lastBuildFailed_) {
        build = tr("C#: errors");
        buildColor = ImVec4(1.0f, 0.45f, 0.4f, 1);
    }
    if (gameBuildState_ == 1) {
        build = tr("building game...");
        buildColor = ImVec4(1.0f, 0.8f, 0.35f, 1);
    }
    std::string right = std::format("{} | {:.0f} FPS | {}", status, fps_, ctx_->gpuName());
    if (projectOpen_ && git_.state().isRepo) {
        const GitState& g = git_.state();
        std::string branch = "git: " + g.branch;
        if (!g.changes.empty()) branch += std::format(" *{}", g.changes.size());
        if (g.ahead) branch += std::format(" ^{}", g.ahead);
        if (g.behind) branch += std::format(" v{}", g.behind);
        right = branch + " | " + right;
    }
    float buildWidth = build.empty() ? 0.0f : ImGui::CalcTextSize(build.c_str()).x + 16.0f;
    float textWidth = ImGui::CalcTextSize(right.c_str()).x;
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - textWidth - buildWidth - 16.0f);
    if (!build.empty()) {
        ImGui::TextColored(buildColor, "%s", build.c_str());
        if (ImGui::IsItemClicked()) ImGui::SetWindowFocus("###Console");
        ImGui::SameLine(0, 16.0f);
    }
    ImGui::TextDisabled("%s", right.c_str());
    ImGui::EndMainMenuBar();
}

void EditorApp::drawDockLayout() {
    ImGuiID dockspace = ImGui::DockSpaceOverViewport(ImGui::GetID("MainDock"), ImGui::GetMainViewport());
    if (layoutBuilt_) return;
    layoutBuilt_ = true;
    // Default layout only when there is no saved one (editor_layout.ini), or on "reset layout".
    ImGuiDockNode* node = ImGui::DockBuilderGetNode(dockspace);
    if (!forceLayout_ && node && node->IsSplitNode()) return;
    forceLayout_ = false;

    ImGui::DockBuilderRemoveNode(dockspace);
    ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace, ImGui::GetMainViewport()->WorkSize);
    ImGuiID center = dockspace;
    ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.19f, nullptr, &center);
    ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.27f, nullptr, &center);
    ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.32f, nullptr, &center);
    ImGuiID leftBottom = ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 0.42f, nullptr, &left);
    ImGui::DockBuilderDockWindow("###Hierarchy", left);
    ImGui::DockBuilderDockWindow("###PlaySettings", leftBottom);
    ImGui::DockBuilderDockWindow("###Build", leftBottom);
    ImGui::DockBuilderDockWindow("###Inspector", right);
    ImGui::DockBuilderDockWindow("###Git", right);
    ImGui::DockBuilderDockWindow("###Viewport", center);
    ImGui::DockBuilderDockWindow("###Content", bottom);
    ImGui::DockBuilderDockWindow("###Console", bottom);
    ImGui::DockBuilderDockWindow("###Network", bottom);
    ImGui::DockBuilderFinish(dockspace);
}

void EditorApp::drawPreferences() {
    ImGui::SetNextWindowSize(ImVec2(520, 0), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Preferences", "Preferences").c_str(), &showPreferences_, ImGuiWindowFlags_NoDocking)) {
        ImGui::End();
        return;
    }
    bool changed = false;
    int lang = static_cast<int>(language());
    const char* names[kLanguageCount];
    for (int i = 0; i < kLanguageCount; ++i) names[i] = languageNativeName(static_cast<Language>(i));
    if (ImGui::Combo(tr("Language"), &lang, names, kLanguageCount)) {
        settings_.language = static_cast<Language>(lang);
        setLanguage(settings_.language);
        changed = true;
    }

    ImGui::SeparatorText(tr("Scripts"));
    const char* presets[] = {"code", "cursor", "rider", ""};
    const char* presetNames[] = {"Visual Studio Code", "Cursor", "JetBrains Rider", tr("System default app")};
    int preset = -1;
    for (int i = 0; i < 4; ++i)
        if (settings_.scriptEditor == presets[i]) preset = i;
    if (ImGui::BeginCombo(tr("Code editor"), preset >= 0 ? presetNames[preset] : settings_.scriptEditor.c_str())) {
        for (int i = 0; i < 4; ++i)
            if (ImGui::Selectable(presetNames[i], preset == i)) {
                settings_.scriptEditor = presets[i];
                changed = true;
            }
        ImGui::EndCombo();
    }
    char command[256];
    std::strncpy(command, settings_.scriptEditor.c_str(), sizeof(command) - 1);
    command[sizeof(command) - 1] = 0;
    if (ImGui::InputText(tr("Command"), command, sizeof(command))) {
        settings_.scriptEditor = command;
        changed = true;
    }
    ImGui::TextDisabled("%s", tr("Opened as: <command> <project folder> -g <file>:<line>"));
    changed |= ImGui::Checkbox(tr("Build scripts automatically when they change"), &settings_.autoBuildScripts);

    ImGui::SeparatorText(tr("Scene view"));
    changed |= ImGui::Checkbox(tr("Show server-only markers"), &settings_.showServerMarkers);
    changed |= ImGui::Checkbox(tr("Show all colliders"), &settings_.showColliders);
    if (changed) saveSettings();
    ImGui::End();
}

// ============================================================================ modals

void EditorApp::drawModals() {
    static const char* ids[] = {"", "###mNewProject", "###mCreate", "###mDelete", "###mSaveAs", "###mUnsaved", "###mClone"};
    if (requestedModal_ != Modal::None) {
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
        if (ImGui::Button(tr("Browse..."))) showOpenDialog(DialogKind::ProjectLocation);
        ImGui::SameLine();
        ImGui::TextUnformatted(tr("Location"));
        fs::path target = pathFromUtf8(newProjectLocation_) / pathFromUtf8(newProjectName_);
        ImGui::TextDisabled("%s", pathToUtf8(target).c_str());
        ImGui::TextDisabled("%s", trf("C# namespace: {}", toIdentifier(newProjectName_)).c_str());
        ImGui::Checkbox(tr("Create a git repository (version control)"), &newProjectGit_);
        bool valid = newProjectName_[0] != 0 && newProjectLocation_[0] != 0;
        ImGui::BeginDisabled(!valid);
        if (ImGui::Button(tr("Create"), ImVec2(120, 0))) {
            Project created;
            std::string error;
            if (createProject(options_.engineDir, pathFromUtf8(newProjectLocation_), newProjectName_, created, &error)) {
                logInfo("{}", trf("Project created: {}", pathToUtf8(created.root)));
                if (openProject(created.root) && newProjectGit_) initRepository(created.root, true);
                ImGui::CloseCurrentPopup();
            } else {
                logError("{}", trf("Cannot create project: {}", error));
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"), ImVec2(120, 0))) ImGui::CloseCurrentPopup();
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
        if (ImGui::Button(tr("Browse..."))) showOpenDialog(DialogKind::ProjectLocation);
        ImGui::SameLine();
        ImGui::TextUnformatted(tr("Location"));
        const std::string name = repositoryName(cloneUrl_);
        fs::path target = pathFromUtf8(newProjectLocation_) / pathFromUtf8(name);
        if (!name.empty()) ImGui::TextDisabled("%s", pathToUtf8(target).c_str());
        std::error_code ec;
        const bool exists = !name.empty() && fs::exists(target, ec);
        if (exists) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", tr("The folder already exists."));
        ImGui::BeginDisabled(name.empty() || exists || git_.busy());
        if (ImGui::Button(tr("Clone"), ImVec2(120, 0))) {
            fs::path location = pathFromUtf8(newProjectLocation_);
            fs::create_directories(location, ec);
            git_.runIn(location, {"clone", cloneUrl_, name}, "clone", [this, target](bool ok, const std::string&) {
                if (!ok) return;
                Project p;
                if (Project::load(target, p)) runOrAskToSave([this, target] { openProject(target); });
                else logWarn("{}", tr("Cloned, but the repository has no .meproject: it is not a Multi Engine project."));
            });
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"), ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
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
            if (!valid && nameBuffer_[0]) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", tr("Use letters, digits and _ (a C# type name)."));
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
            }
        }
        ImGui::TextDisabled("%s", trf("In: {}", pathToUtf8(folder.lexically_relative(project_.root).generic_u8string())).c_str());
        ImGui::BeginDisabled(!valid);
        if (ImGui::Button(tr("Create"), ImVec2(120, 0)) || (enter && valid)) {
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
                    if (createScript(options_.engineDir, project_, createScriptKind_, folder, nameBuffer_, &created, &error)) {
                        openInScriptEditor(settings_.scriptEditor, project_.root, created, 1);
                        if (settings_.autoBuildScripts) scriptStamp_ = {};  // build on the next poll
                    }
                    break;
            }
            if (ec) error = ec.message();
            if (!error.empty()) {
                logError("{}", error);
            } else {
                refreshAssets();
                if (createKind_ == CreateKind::Folder) contentFolder_ = created;
                else selectAsset(created);
                logInfo("{}", trf("Created {}", pathToUtf8(created.lexically_relative(project_.root).generic_u8string())));
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"), ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ---- delete
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal((std::string(tr("Delete")) + " " + ids[3]).c_str(), nullptr, flags)) {
        ImGui::TextUnformatted(trf("Delete \"{}\"?", pathToUtf8(deleteTarget_.filename())).c_str());
        ImGui::TextDisabled("%s", tr("It will be moved to the recycle bin."));
        if (deleteTarget_.extension() == ".cs")
            ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "%s", tr("Components of this script stay in scenes as missing data until you remove them."));
        if (ImGui::Button(tr("Delete"), ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Enter)) {
            deletePath(deleteTarget_);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"), ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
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
        if (fs::exists(file, ec)) ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "%s", tr("The file exists and will be overwritten."));
        ImGui::BeginDisabled(nameBuffer_[0] == 0);
        if (ImGui::Button(tr("Save"), ImVec2(120, 0)) || (enter && nameBuffer_[0])) {
            std::string error;
            if (edit_.saveFile(file, &error)) {
                assets_.ensure(file);
                logInfo("{}", trf("Scene saved: {}", pathToUtf8(file.filename())));
                if (afterSave_) {
                    auto action = std::move(afterSave_);
                    afterSave_ = nullptr;
                    action();
                }
            } else {
                logError("{}", error);
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"), ImVec2(120, 0))) {
            afterSave_ = nullptr;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // ---- unsaved changes
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal((std::string(tr("Unsaved changes")) + " " + ids[5]).c_str(), nullptr, flags)) {
        ImGui::TextUnformatted(trf("Save changes to scene \"{}\"?", sceneDisplayName()).c_str());
        if (ImGui::Button(tr("Save"), ImVec2(120, 0))) {
            ImGui::CloseCurrentPopup();
            if (edit_.file().empty()) {
                std::strncpy(nameBuffer_, "Main", sizeof(nameBuffer_) - 1);
                openModal(Modal::SaveSceneAs);  // continues with afterSave_
            } else if (saveScene() && afterSave_) {
                auto action = std::move(afterSave_);
                afterSave_ = nullptr;
                action();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Don't save"), ImVec2(120, 0))) {
            ImGui::CloseCurrentPopup();
            edit_.resetHistory();  // discard: nothing is dirty any more
            if (afterSave_) {
                auto action = std::move(afterSave_);
                afterSave_ = nullptr;
                action();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"), ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            afterSave_ = nullptr;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

}  // namespace me::editor
