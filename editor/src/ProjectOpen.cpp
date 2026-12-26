// Opening a project: an EditorTask (me/editor/EditorTask.h) with a progress screen. Work that only
// touches files (scanning the assets, importers that allow it, reading the scene, starting .NET)
// runs on a worker; the rest runs on the main thread in slices that fit a frame, so the window keeps
// handling events and drawing the whole time. The time of every step goes to the log ("Project
// opened in ..."); measurements: docs/design/editor-fixes-2026-11.md.
#include <algorithm>
#include <format>
#include <fstream>

#include <imgui.h>

#include "EditorApp.h"
#include "DotNetSdk.h"
#include "mcp/McpServer.h"
#include "EditorHelpers.h"
#include "LogBuffer.h"
#include "me/core/EngineVersion.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/assets/GeneratedAssets.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/core/Version.h"
#include "me/render/GameFrame.h"
#include "me/render/SceneRenderer.h"

#ifdef ME_WITH_DOTNET
#include "me/scripting/ManagedModule.h"
#endif

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;
using Step = EditorTask::Result;

namespace {
constexpr auto kFrameBudget = std::chrono::milliseconds(12);  // main-thread work per frame while loading
}

// What the steps hand to each other (a worker fills it, the main thread reads it after the step).
struct EditorApp::ProjectLoad {
    std::vector<std::string> packageIds;
    size_t packageIndex = 0;
    bool packagesBegun = false;
    // importers: per package (index into editorPackages_) the ids its worker part changed; packages that
    // threw on the worker are switched off on the main thread
    std::vector<std::vector<AssetId>> imported;
    std::vector<std::string> importErrors;  // "<package>: <what>"
    size_t importIndex = 0;
    std::vector<AssetId> changed;
#ifdef ME_WITH_DOTNET
    std::unique_ptr<ManagedModule> managed;
    std::string managedError;
#endif
    fs::path scene;  // the startup scene ("" = a new one)
    json sceneData;
    std::string sceneError;
    int liveFrames = 0;
    std::chrono::steady_clock::time_point liveSince{};
};

bool EditorApp::openProject(const fs::path& folder, std::function<void(bool ok)> then) {
    if (loadTask_ && !loadTask_->finished()) {
        logWarn("{}", tr("A project is being opened already."));
        if (then) then(false);
        return false;
    }
    Project project;
    std::string error;
    lastOpenError_.clear();
    if (!Project::load(folder, project, &error)) {
        lastOpenError_ = error;
        logError("{}", trf("Cannot open project: {}", error));
        if (then) then(false);
        return false;
    }
    // one editor per project (docs/design/agent-mode.md): the lock is taken before anything of the project is touched
    auto lock = std::make_shared<FileLock>();
    std::error_code sameEc;
    const bool reopening = projectOpen_ && fs::equivalent(project.root, project_.root, sameEc);
    const std::string who = json{{"pid", currentProcessId()},
                                 {"background", options_.background},
                                 {"userDir", pathToUtf8(options_.userDir)},
                                 {"mcp", aiAssistants_.server() && aiAssistants_.server()->running() ? aiAssistants_.server()->url() : std::string()}}
                                .dump();
    if (!reopening) {
        std::string holder;
        if (!lock->acquire(project.libraryDir() / "editor.lock", who, &holder)) {
            const json other = json::parse(holder, nullptr, false);
            std::string by = tr("another editor");
            if (other.is_object()) {
                by = trf("another editor (process {}{})", other.value("pid", 0),
                         other.value("background", false) ? std::string(", ") + tr("in the background for an AI assistant") : std::string());
                if (!other.value("mcp", std::string()).empty()) by += ", MCP " + other.value("mcp", std::string());
            }
            lastOpenError_ = trf("The project {} is already open in {}: close it there first (File > Exit, or the tool editor_quit).", project.name, by);
            logError("{}", lastOpenError_);
            if (then) then(false);
            return false;
        }
    }
    loadTask_ = std::make_unique<EditorTask>(project.name);
    loadState_ = std::make_shared<ProjectLoad>();
    loadThen_ = std::move(then);
    loadLogStart_ = LogBuffer::instance().lastSeq();
    loadEditorLive_ = false;
    EditorTask& task = *loadTask_;
    ProjectLoad& load = *loadState_;
    using Where = EditorTask::Where;

    // 1. the previous project closes, the new one's files are checked
    task.add(
        tr("Closing the previous project"), Where::Main,
        [this, project, lock, reopening, who](EditorTask& t) {
            closeProject();  // (releases the previous project's lock)
            // the same project again: its lock is taken again at once
            if (reopening && !lock->acquire(project.libraryDir() / "editor.lock", who)) {
                t.fail(tr("Another editor opened the project meanwhile."));
                return Step::Failed;
            }
            projectLock_.swap(*lock);  // ours from now on
            project_ = project;
            if (project_.engineVersion != kEngineVersion) {
                logInfo("{}", trf("Project upgraded to engine version {}", kEngineVersion));
                project_.save();
            }
            ensureSavedIgnored();
            if (!fs::exists(project_.settingsDir())) project_.saveSettings();  // projects from engine 0.2: settings move out of the .meproject
            return Step::Done;
        },
        0.2f, false);

    // 2. every file under Assets/ and Audio/ (.meta files are made for new ones)
    task.add(
        tr("Scanning assets"), Where::Worker,
        [this](EditorTask& t) {
            std::string error;
            if (!assets_.open(project_.root, &error)) {
                t.fail(trf("Cannot open project: {}", error));
                return Step::Failed;
            }
            return Step::Done;
        },
        2.0f);

    // 3. the project's packages: runtime objects, then one editor library per slice
    task.add(
        tr("Loading packages"), Where::Main,
        [this, &load](EditorTask& t) {
            if (!load.packagesBegun) {
                load.packagesBegun = true;
                setActiveAssets(&assets_);
                GeneratedAssets::instance().setFolder(assets_.libraryDir() / "Generated");
                scene_->invalidateAllAssets();
                if (thumbnails_) thumbnails_->setAssets(&assets_);
                projectOpen_ = true;
                play_.defaultsFor(project_.settings.player.gameType);  // a singleplayer game: one client, no simulated lag
                content_.showFolder(project_.assetsDir());
                swapInRebuiltPackages();  // libraries rebuilt while a previous editor had them loaded
                load.packageIds = beginLoadPackages();
                return Step::More;
            }
            if (load.packageIndex < load.packageIds.size()) {
                const std::string& id = load.packageIds[load.packageIndex++];
                t.setStepProgress(static_cast<float>(load.packageIndex) / static_cast<float>(load.packageIds.size() + 1));
                loadEditorPackage(id);
                return Step::More;
            }
            endLoadPackages();
            packageManager_.checkRevokedKeys();
            writeEngineProps();  // after the packages: their C# assemblies are referenced there
            {
                std::string from, error;  // a project from an engine with an older .NET (its scripts are built again)
                if (updateScriptsFramework(project_.scriptsDir() / "Directory.Build.props", kDotNetSdkMajor, &from, &error))
                    logInfo("{}", trf("Scripts/Directory.Build.props: the scripts are now built for .NET {} (was {}).", kDotNetSdkMajor, from));
                else if (!error.empty())
                    logError("{}", error);
            }
            refreshAiFiles();    // Library/AI/api-overview.md for AI assistants (also after an engine update)
            {
                // editor extensions in Scripts/Editor or a package's Scripts/Editor: Game.Editor builds them
                // (projects made before it existed get the project file now)
                bool editorCode = false;
                std::error_code ec;
                for (fs::recursive_directory_iterator it(project_.scriptsDir() / "Editor", ec), end; !editorCode && !ec && it != end; it.increment(ec))
                    editorCode = it->path().extension() == ".cs";
                for (const auto& package : fs::directory_iterator(project_.packagesDir(), ec))
                    editorCode |= fs::is_directory(package.path() / "Scripts" / "Editor", ec);
                std::string error;
                if (editorCode && !ensureEditorScriptsProject(options_.engineDir, project_, &error)) logError("{}", error);
            }
            buildOutdatedPackages();  // project packages with C++ code: built in the background, then loaded
            load.imported.assign(editorPackages_.size(), {});
            return Step::Done;
        },
        1.0f, false);

    // 4. importers: what changed since the last time (first open: everything) - on the worker for the
    // packages that allow it (nothing else of theirs runs meanwhile)
    task.add(
        tr("Importing assets"), Where::Worker,
        [this, &load](EditorTask& t) {
            assets_.refresh();
            size_t workers = 0, done = 0;
            for (const ActivePackage& p : editorPackages_) workers += !p.faulted && p.module && p.module->importsOnWorker();
            for (size_t i = 0; i < editorPackages_.size(); ++i) {
                ActivePackage& p = editorPackages_[i];
                if (p.faulted || !p.module || !p.module->importsOnWorker()) continue;
                if (t.cancelRequested()) break;
                try {
                    load.imported[i] = p.module->importAssetsWork(assets_, false);
                } catch (const std::exception& e) {
                    load.importErrors.push_back(p.id + ": " + e.what());
                } catch (...) {
                    load.importErrors.push_back(p.id + ": unknown error");
                }
                t.setStepProgress(static_cast<float>(++done) / static_cast<float>(std::max<size_t>(workers, 1)));
            }
            return Step::Done;
        },
        6.0f);

    // 5. the main-thread part of the import: one package per slice
    task.add(
        tr("Updating imported assets"), Where::Main,
        [this, &load](EditorTask& t) {
            for (const std::string& e : load.importErrors) logError("{}", trf("Importing failed: {}", e));
            load.importErrors.clear();
            if (load.importIndex < editorPackages_.size()) {
                const size_t i = load.importIndex++;
                ActivePackage& p = editorPackages_[i];
                t.setStepProgress(static_cast<float>(load.importIndex) / static_cast<float>(editorPackages_.size() + 1));
                if (p.faulted || !p.module) return Step::More;
                const bool ok = guard("importAssets", [&] {
                    if (p.module->importsOnWorker()) {
                        p.module->assetsImported(load.imported[i]);
                        load.changed.insert(load.changed.end(), load.imported[i].begin(), load.imported[i].end());
                    } else {
                        for (AssetId id : p.module->importAssets(assets_, false)) load.changed.push_back(id);
                    }
                });
                if (!ok) {
                    p.faulted = true;
                    logError("{}", trf("Package {} was switched off after an error in {}. It comes back when the project is opened again.", p.id, "importAssets"));
                }
                return Step::More;
            }
            for (AssetId id : load.changed) assetChanged(id);
            invalidateFolderListings();
            maps_.invalidate();
            settings_.addRecent(project_.root);
            saveSettings();
            const std::string startupScene = maps_.startupScene();  // the default map's first scene
            const fs::path startup = project_.root / pathFromUtf8(startupScene);
            std::error_code ec;
            if (!startupScene.empty() && fs::exists(startup, ec)) load.scene = startup;
            return Step::Done;
        },
        1.0f, false);

    // 6. C#: .NET starts (first project of this editor) and loads the game's assemblies on the worker;
    // its types, tools and editor extensions are registered on the main thread
    task.add(
        tr("Loading C#"), Where::Worker,
        [this, &load](EditorTask&) {
#ifdef ME_WITH_DOTNET
            load.managed = ManagedModule::load(options_.managedDir, project_.managedDir(), &load.managedError,
                                               ManagedModule::packageAssemblies(packages_, options_.managedDir));
#else
            (void)load;
#endif
            // the startup scene's file is read here too: parsed only, not upgraded (the packages' scene upgraders are
            // registered with their types on the main thread, in the next step); upgraded and applied on the main thread
            if (!load.scene.empty()) {
                std::ifstream in(load.scene, std::ios::binary);
                load.sceneData = in ? json::parse(in, nullptr, false) : json();
                if (load.sceneData.is_discarded() || !in) {
                    load.sceneError = "cannot read " + pathToUtf8(load.scene);
                    load.sceneData = nullptr;
                }
            }
            return Step::Done;
        },
        2.0f);
    task.add(
        tr("Registering C# types"), Where::Main,
        [this, &load, part = 0](EditorTask& t) mutable {
            t.setStepProgress(static_cast<float>(part) / 3.0f);
            switch (part++) {  // three slices: types, tools, editor extensions
                case 0:
#ifdef ME_WITH_DOTNET
                {
                    std::lock_guard lock(managedMutex_);
                    managedModule_ = std::move(load.managed);
                }
                    if (!managedModule_) logError("{}", trf("C# could not be loaded: {}", load.managedError));
                    configureManaged();
#endif
                    rebuildTypes();
                    return Step::More;
                case 1: registerManagedTools(); return Step::More;
                default: refreshManagedEditor(); return Step::Done;  // C# windows, menu items, inspectors
            }
        },
        0.5f, false);

    // 7. the startup scene (its file was read on the worker)
    task.add(
        tr("Opening the scene"), Where::Main,
        [this, &load, sceneDone = false](EditorTask&) mutable {
            if (!sceneDone) {  // first slice: the scene's entities
                sceneDone = true;
                if (load.scene.empty()) {
                    scenes_.newScene();
                    return Step::More;
                }
                std::string error = load.sceneError;
                if (!load.sceneData.is_null()) scene::upgradeScene(load.sceneData);  // older versions (needs the registered types)
                if (load.sceneData.is_null() || !edit_.loadData(load.sceneData, load.scene, &error)) {
                    logError("{}", trf("Cannot open scene: {}", error));
                    scenes_.newScene();
                } else {
                    selection_.dropPrimary();
                    logInfo("{}", trf("Scene opened: {} ({} entities)", pathToUtf8(load.scene.filename()), edit_.world().entityCount()));
                    forEachPackage("onEvent", [](EditorPackage& m) { m.onEvent(EditorEvent::SceneOpened); });
                }
                load.sceneData = nullptr;
                return Step::More;
            }
            // the C# language server loads the scripts in the background: completion is ready when a file is opened
            codeEditor_.openProject(project_.root, options_.engineDir, language());
            build_.scripts.stamp = newestScriptTime();
            if (scriptsOutdated()) {
                logInfo("{}", tr("Scripts changed since the last build - building..."));
                startScriptBuild();
            }
            return Step::Done;
        },
        0.5f, false);

    // 8. the shader warm-up (docs/design/pipeline-cache.md): the project's pipeline cache (Library/ShaderCache)
    // and the engine's pipelines for the editor's quality level, compiled side by side on the pipeline threads
    task.add(
        tr("Preparing shaders"), Where::Main,
        [this, started = false, since = std::chrono::steady_clock::time_point{}, total = uint32_t{0}](EditorTask& t) mutable {
            rhi::Device& device = scene_->device();
            if (!started) {
                started = true;
                since = std::chrono::steady_clock::now();
                device.setPipelineCacheDirectory(pathToUtf8(project_.libraryDir() / "ShaderCache"), "editor");
                device.setPipelinePhase(rhi::PipelinePhase::Editing);
                const RenderingSettings& rs = project_.settings.get<RenderingSettings>();
                scene_->setQuality(rs.quality(rs.defaultQuality));
                render::applyTextureStreaming(*scene_, rs);
                scene_->setShadowSettings(rs.shadows);
                scene_->prewarmEngine();
                total = std::max(device.pendingPipelines(), 1u);
                return Step::Wait;
            }
            const uint32_t pending = device.pendingPipelines();
            t.setStepProgress(1.0f - static_cast<float>(pending) / static_cast<float>(total));
            if (pending == 0 || std::chrono::steady_clock::now() - since > std::chrono::seconds(60)) {
                device.savePipelineCache();
                return Step::Done;
            }
            return Step::Wait;
        },
        1.0f);

    // 9. the editor is drawn under the progress screen until the scene view has its first pictures
    // (meshes, textures and materials load in the background: SceneRenderer::loadingAssets())
    task.add(
        tr("Preparing the scene view"), Where::Main,
        [this, &load](EditorTask& t) {
            if (!loadEditorLive_) {
                loadEditorLive_ = true;
                load.liveSince = std::chrono::steady_clock::now();
                return Step::Wait;
            }
            ++load.liveFrames;
            const size_t loading = scene_->loadingAssets();
            const bool timedOut = std::chrono::steady_clock::now() - load.liveSince > std::chrono::seconds(20);
            t.setStepProgress(loading == 0 ? 1.0f : std::min(0.95f, static_cast<float>(load.liveFrames) / 30.0f));
            if ((load.liveFrames >= 3 && loading == 0) || timedOut) return Step::Done;
            return Step::Wait;
        },
        1.0f);
    return true;
}

void EditorApp::pumpProjectLoad() {
    if (!loadTask_ || loadTask_->finished()) return;
    loadTask_->pump(kFrameBudget);
    if (!loadTask_->finished()) return;
    // a summary of where the time went (docs/design/editor-fixes-2026-11.md)
    std::string steps;
    for (const EditorTask::StepTiming& s : loadTask_->timings())
        steps += std::format("\n  {}: {:.0f} ms ({}, longest slice {:.1f} ms)", s.name, s.totalMs,
                             s.where == EditorTask::Where::Worker ? "worker" : "main thread", s.longestSliceMs);
    logInfo("{}", trf("Project opened in {:.0f} ms (longest main-thread slice {:.1f} ms):{}", loadTask_->elapsedMs(), loadTask_->longestPumpMs(), steps));

    auto then = std::move(loadThen_);
    loadThen_ = nullptr;
    loadState_.reset();
    loadEditorLive_ = false;
    if (loadTask_->succeeded()) {
        logInfo("{}", trf("Project opened: {} ({})", project_.name, pathToUtf8(project_.root)));
        loadTask_.reset();
        aiAssistants_.updateDiscovery();  // assistants find this editor by its project
        scenes_.checkRecovery();
        if (!recovery_.check().empty()) openModal(Modal::Recovery);  // one question about the scene and the windows
        if (then) then(true);
        return;
    }
    // failed or cancelled: back to the start screen (failed: the screen shows why until it is dismissed)
    const bool cancelled = loadTask_->cancelled();
    if (!cancelled) logError("{}", trf("Cannot open project: {}", loadTask_->error()));
    closeProject();
    projectLock_.release();
    project_ = Project{};
    aiAssistants_.updateDiscovery();
    if (!cancelled) lastOpenError_ = loadTask_->error();
    if (cancelled) loadTask_.reset();
    if (then) then(false);
}

void EditorApp::drawLoadingScreen() {
    if (!loadTask_) return;
    EditorTask& task = *loadTask_;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    // A modal that covers the whole window: nothing behind it takes clicks or keys.
    static constexpr const char* kId = "##projectLoading";
    if (!ImGui::IsPopupOpen(kId)) ImGui::OpenPopup(kId);
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav;
    if (ImGui::BeginPopupModal(kId, nullptr, flags)) {
        const float width = std::min(560.0f * preferences_.dpiScale(), vp->WorkSize.x - 32.0f * preferences_.dpiScale());
        const float x = (ImGui::GetWindowWidth() - width) * 0.5f;
        ImGui::SetCursorPosY(ImGui::GetWindowHeight() * 0.3f);
        auto line = [&] { ImGui::SetCursorPosX(x); };
        line();
        ImGui::TextDisabled("%s", tr("Opening project"));
        line();
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.6f);
        ImGui::TextUnformatted(task.title().c_str());
        ImGui::PopFont();
        ImGui::Spacing();
        if (task.failed()) {
            line();
            ImGui::PushTextWrapPos(x + width);
            ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", trf("The project could not be opened: {}", task.error()).c_str());
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
            line();
            if (ui::button(tr("Back"), ui::Icon::None, nullptr, false, width * 0.4f)) {
                loadTask_.reset();
                ImGui::CloseCurrentPopup();
            }
        } else {
            line();
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ui::accentColor());
            ImGui::ProgressBar(task.progress(), ImVec2(width, 0), "");
            ImGui::PopStyleColor();
            line();
            ImGui::TextUnformatted(task.currentStep().c_str());
            ImGui::SameLine(x + width - ImGui::CalcTextSize("000%").x);
            ImGui::Text("%3d%%", static_cast<int>(task.progress() * 100.0f + 0.5f));
            ImGui::Spacing();
            // the last lines of the log (imports, C#, packages)
            std::vector<std::string> recent;
            LogBuffer::instance().forEach([&](const LogBuffer::Line& l) {
                if (l.seq > loadLogStart_) recent.push_back(l.text.substr(0, l.text.find('\n')));
            });
            const size_t first = recent.size() > 6 ? recent.size() - 6 : 0;
            for (size_t i = first; i < recent.size(); ++i) {
                line();
                ImGui::PushClipRect(ImVec2(ImGui::GetWindowPos().x + x, 0), ImVec2(ImGui::GetWindowPos().x + x + width, 1e6f), true);
                ImGui::TextDisabled("%s", recent[i].c_str());
                ImGui::PopClipRect();
            }
            ImGui::Spacing();
            line();
            ImGui::BeginDisabled(!task.canCancel() || task.cancelRequested());
            if (ui::button(task.cancelRequested() ? tr("Cancelling...") : tr("Cancel"), ui::Icon::None, nullptr, false, width * 0.25f)) task.requestCancel();
            ImGui::EndDisabled();
            if (!task.canCancel() && !task.cancelRequested()) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", tr("(this step cannot be interrupted)"));
            }
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

}  // namespace me::editor
