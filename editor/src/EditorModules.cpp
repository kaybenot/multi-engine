// Hosting engine modules in the editor (runtime + editor parts), error containment, the
// EditorContext services modules use, and recovery copies of unsaved scenes.
#include <algorithm>
#include <cstring>

#include <imgui_internal.h>

#include "CrashHandler.h"
#include "EditorApp.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/render/SceneRenderer.h"

#ifdef ME_WITH_DOTNET
#include "me/scripting/ManagedModule.h"
#endif

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

EditorModuleCatalog& EditorModuleCatalog::instance() {
    static EditorModuleCatalog catalog;
    static const bool registered = [] {
        registerEditorModules(catalog);
        return true;
    }();
    (void)registered;
    return catalog;
}

// ============================================================================ errors

bool EditorApp::guard(const char* what, const std::function<void()>& fn) {
    ImGuiContext* g = ImGui::GetCurrentContext();
    const bool inFrame = g && g->WithinFrameScope;
    ImGuiErrorRecoveryState state;
    if (inFrame) ImGui::ErrorRecoveryStoreState(&state);
    try {
        // Hardware faults (Windows) end here too, with a crash report; C++ exceptions below.
        std::string fault;
        auto call = [](void* f) { (*static_cast<const std::function<void()>*>(f))(); };
        if (runProtected(call, const_cast<std::function<void()>*>(&fn), fault)) return true;
        if (inFrame) ImGui::ErrorRecoveryTryToRecoverState(&state);
        logError("{}", trf("{} crashed: {}. Report: {}", tr(what), fault, pathToUtf8(lastFaultReport())));
        logError("{}", tr("The editor kept running, but memory may be damaged: save your work and restart it."));
    } catch (const std::exception& e) {
        if (inFrame) ImGui::ErrorRecoveryTryToRecoverState(&state);  // close what the failed code left open
        logError("{}", trf("{} failed: {}", tr(what), e.what()));
    } catch (...) {
        if (inFrame) ImGui::ErrorRecoveryTryToRecoverState(&state);
        logError("{}", trf("{} failed: unknown error", tr(what)));
    }
    return false;
}

void EditorApp::forEachModule(const char* what, const std::function<void(EditorModule&)>& fn) {
    for (ActiveModule& m : editorModules_) {
        if (m.faulted || !m.module) continue;
        if (!guard(what, [&] { fn(*m.module); })) {
            m.faulted = true;
            logError("{}", trf("Module {} was switched off after an error in {}. It comes back when the project is opened again.", m.id, what));
        }
    }
}

// ============================================================================ loading

void EditorApp::loadModules() {
    unloadModules();
    moduleWarnings_.clear();
    modules_.load(project_.settings, kModuleServer | kModuleClient, &moduleWarnings_);
    for (const auto& w : moduleWarnings_) logWarn("{}", trf("Packages: {}", w));
    const EditorModuleCatalog& catalog = EditorModuleCatalog::instance();
    for (const std::string& id : modules_.enabledIds()) {
        const EditorModuleCatalog::Entry* entry = catalog.find(id);
        if (!entry || !entry->create) continue;
        ActiveModule active;
        active.id = id;
        if (!guard("Module", [&] {
                active.module = entry->create();
                if (active.module) active.module->attach(*this);
            }))
            continue;
        if (active.module) editorModules_.push_back(std::move(active));
    }
}

void EditorApp::unloadModules() {
    for (auto it = editorModules_.rbegin(); it != editorModules_.rend(); ++it)
        if (it->module) guard("Module", [&] { it->module->detach(); });
    editorModules_.clear();
    modules_.clear();
}

void EditorApp::reloadModules() {
    if (!projectOpen_) return;
    stopPlay();
    savePrefabIfChanged();
    loadModules();
    configureManaged();  // C# knows which modules are on (the database)
    rebuildTypes();  // module components come and go (their data stays in the scene as "missing")
    refreshAssets();
}

void EditorApp::setModuleEnabled(const std::string& id, bool enabled) {
    const ModuleCatalog::Entry* entry = ModuleCatalog::instance().find(id);
    if (!entry || entry->info.required) return;
    project_.settings.packages.modules[id] = enabled;  // explicit: the file says what the project uses
    std::string error;
    if (!project_.saveSettings(&error)) logError("{}", error);
    logInfo("{}", trf(enabled ? "Package enabled: {}" : "Package disabled: {}", entry->info.name));
    modulesDirty_ = true;  // applied at the start of the next frame (we are inside the UI now)
}

// ============================================================================ EditorContext

void EditorApp::saveProjectSettings() {
    std::string error;
    if (!project_.saveSettings(&error)) logError("{}", error);
    modules_.configure(project_.settings);
    configureManaged();
    forEachModule("onProjectSettingsChanged", [](EditorModule& m) { m.onProjectSettingsChanged(); });
}

json& EditorApp::moduleSettings(const std::string& moduleId) {
    json& all = settings_.modules;
    if (!all.is_object()) all = json::object();
    json& s = all[moduleId];
    if (!s.is_object()) s = json::object();
    return s;
}

void EditorApp::selectEntity(EntityId entity) {
    selected_ = entity;
    inspectAsset_ = false;
}

EntityId EditorApp::createEntity(const char* name) {
    if (session_ || !projectOpen_) return kInvalidEntity;
    EntityId e = edit_.createEntity(name);
    edit_.world().get<Transform>(e)->position = placementPoint();
    edit_.markChanged();
    selectEntity(e);
    return e;
}

const std::string& EditorApp::gpuName() const { return ctx_->gpuName(); }

bool& EditorApp::windowOpen(const std::string& id, bool openByDefault) {
    auto it = settings_.windows.find(id);
    if (it == settings_.windows.end()) it = settings_.windows.emplace(id, openByDefault).first;
    return it->second;
}

void EditorApp::focusWindow(const std::string& id) {
    windowOpen(id) = true;
    ImGui::SetWindowFocus(("###" + id).c_str());
}

// ============================================================================ recovery

fs::path EditorApp::recoveryFile() const { return project_.libraryDir() / "Recovery" / "scene.recovery.json"; }

void EditorApp::autosave(float dt) {
    // An unsaved scene is copied to Library/Recovery now and then: after a crash (or a power cut)
    // the editor offers it back. Saving the scene removes the copy.
    if (!projectOpen_ || settings_.autosaveSeconds <= 0 || session_ || !edit_.dirty()) {
        autosaveTimer_ = 0;
        return;
    }
    autosaveTimer_ += dt;
    if (autosaveTimer_ < static_cast<float>(settings_.autosaveSeconds)) return;
    autosaveTimer_ = 0;
    writeRecoveryCopy();
}

void EditorApp::writeRecoveryCopy() noexcept {
    try {
        if (!projectOpen_ || !edit_.dirty()) return;
        std::error_code ec;
        fs::create_directories(recoveryFile().parent_path(), ec);
        json data{{"file", pathToUtf8(edit_.file())}, {"scene", edit_.save()}};
        scene::writeJson(recoveryFile(), data);
    } catch (...) {
        // best effort (this also runs from the crash handler)
    }
}

void EditorApp::checkRecovery() {
    std::error_code ec;
    const fs::path file = recoveryFile();
    if (!fs::exists(file, ec)) return;
    json data;
    if (!scene::readJson(file, data) || !data.contains("scene")) {
        fs::remove(file, ec);
        return;
    }
    // Only offer it for the scene that is open now (the startup scene, usually).
    fs::path scene = pathFromUtf8(data.value("file", std::string()));
    if (scene != edit_.file()) {
        if (!scene.empty() && fs::exists(scene, ec)) openScene(scene);
        else if (!scene.empty()) return;
    }
    recoveryCandidate_ = file;
    openModal(Modal::Recovery);
}

}  // namespace me::editor
