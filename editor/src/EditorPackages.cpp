// Hosting packages in the editor (runtime objects + editor libraries), error containment, the
// EditorContext services packages use, and recovery copies of unsaved scenes.
#include <algorithm>
#include <cstring>

#include <imgui_internal.h>

#include "CrashHandler.h"
#include "EditorApp.h"
#include "SplineEditor.h"
#include "me/assets/Scene.h"
#include "me/core/EngineVersion.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/render/SceneRenderer.h"

#ifdef ME_WITH_DOTNET
#include "me/scripting/ManagedModule.h"
#endif

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

// ============================================================================ errors

bool EditorApp::guard(const char* what, const std::function<void()>& fn, const char* zone) {
    const profiling::Scope profileZone(zone ? zone : what);  // every panel / package hook is its own zone in the profiler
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

void EditorApp::forEachPackage(const char* what, const std::function<void(EditorPackage&)>& fn) {
    for (ActivePackage& m : editorPackages_) {
        if (m.faulted || !m.module) continue;
        // which package costs what (named only while the profiler records)
        const char* zone = profiling::sink() ? profiling::intern(m.id + ": " + what) : what;
        if (!guard(what, [&] { fn(*m.module); }, zone)) {
            m.faulted = true;
            palette_.removeOwner(m.id, false);  // no more calls into it
            logError("{}", trf("Package {} was switched off after an error in {}. It comes back when the project is opened again.", m.id, what));
        }
    }
}

// ============================================================================ loading

void EditorApp::loadPackages() {
    for (const std::string& id : beginLoadPackages()) loadEditorPackage(id);
    endLoadPackages();
}

std::vector<std::string> EditorApp::beginLoadPackages() {
    unloadPackages();
    packageWarnings_.clear();
    PackageCatalog::instance().scanProject(project_.root);
    packageManager_.useRevokedKeys();
    packages_.load(project_.settings, kContextServer | kContextClient, &packageWarnings_);
    for (std::string& w : packageManager_.revokedPackageWarnings()) packageWarnings_.push_back(std::move(w));
    addEditorPackage("core", [this] {  // the editor's own, always there
        return std::make_unique<SplineEditor>(
            [this](Vec3 origin, Vec3 direction, float& along) {
                EntityId hit = kInvalidEntity;
                return sceneView_.packageRaycast(origin, direction, along, hit);
            },
            [this](EntityId e) {
                bool stays = false;
                forEachPackage("splineOnGround", [&](EditorPackage& m) { stays = stays || m.splineOnGround(edit_.world(), e); });
                return stays;
            });
    });
    return packages_.enabledIds();
}

void EditorApp::loadEditorPackage(const std::string& id) {
    PackageCatalog& catalog = PackageCatalog::instance();
    const PackageManifest* m = catalog.find(id);
    if (!m || !m->nativeEditor) return;
    std::string error;
    void* library = catalog.loadEditorLibrary(*m, &error);
    auto entryFn = library ? reinterpret_cast<EditorPackageEntryFunction>(native::symbol(library, "mePackageEditorEntry")) : nullptr;
    const EditorPackageEntry* entry = entryFn ? entryFn() : nullptr;
    if (!entry) {
        packageWarnings_.push_back("package " + id + ": " + (error.empty() ? "the editor library has no mePackageEditorEntry" : error));
        return;
    }
    if (entry->abiVersion != kPackageAbiVersion) {
        packageWarnings_.push_back("package " + id + ": the editor library was built for another engine version: rebuild it");
        return;
    }
    if (!entry->create) return;
    addEditorPackage(id, entry->create);
}

void EditorApp::addEditorPackage(const std::string& id, const std::function<std::unique_ptr<EditorPackage>()>& create) {
    ActivePackage active;
    active.id = id;
    if (!guard("Package", [&] {
            active.module = create();
            if (active.module) active.module->attach(*this);
        }))
        return;
    if (!active.module) return;
    // the package's tools for AI assistants (removed again when it is switched off)
    tools_.setOwner(id);
    if (!guard("Package tools", [&] { active.module->registerTools(tools_); })) tools_.removeOwner(id);
    tools_.setOwner("editor");
    // its tools in the Scene view's palette (removed with it too)
    palette_.setOwner(id);
    if (!guard("Package scene tools", [&] { active.module->registerPaletteTools(palette_); })) palette_.removeOwner(id, false);
    palette_.setOwner("editor");
    editorPackages_.push_back(std::move(active));
}

void EditorApp::endLoadPackages() {
    for (const auto& w : packageWarnings_) logWarn("{}", trf("Packages: {}", w));
}

void EditorApp::unloadPackages() {
    for (auto it = editorPackages_.rbegin(); it != editorPackages_.rend(); ++it) {
        tools_.removeOwner(it->id);  // before detach: no call may run into a detached package
        palette_.removeOwner(it->id, !it->faulted);
        if (it->module) guard("Module", [&] { it->module->detach(); });
    }
    editorPackages_.clear();
    packages_.clear();
}

void EditorApp::reloadPackages() {
    if (!projectOpen_) return;
    stopPlay();
    inspector_.savePrefabFile();
    loadPackages();
    writeEngineProps();  // the game's C# projects reference the C# assemblies of the enabled packages
    refreshAiFiles();    // the API overview for AI assistants: only the packages the project uses
#ifdef ME_WITH_DOTNET
    // C# assemblies of packages come and go with them: C# starts over for this project
    if (managedModule_) {
        loadManagedModule();  // also configures C# and rebuilds the types
        refreshAssets();
        return;
    }
#endif
    configureManaged();
    rebuildTypes();  // package components come and go (their data stays in the scene as "missing")
    refreshAssets();
}

void EditorApp::setPackageEnabled(const std::string& id, bool enabled) {
    const PackageManifest* m = PackageCatalog::instance().find(id);
    if (!m || m->required) return;
    project_.settings.packages.enabled[id] = enabled;  // explicit: the file says what the project uses
    std::string error;
    if (!project_.saveSettings(&error)) logError("{}", error);
    logInfo("{}", trf(enabled ? "Package enabled: {}" : "Package disabled: {}", m->displayName));
    packagesDirty_ = true;  // applied at the start of the next frame (we are inside the UI now)
}

// ============================================================================ EditorContext

void EditorApp::saveProjectSettings() {
    std::string error;
    if (!project_.saveSettings(&error)) logError("{}", error);
    if (projectSettings_.undo().started()) projectSettings_.undo().changed();  // a step also when a tool or a package's window changed them
    maps_.invalidate();  // Project Settings > Maps may have changed
    packages_.configure(project_.settings);
    configureManaged();
    forEachPackage("onProjectSettingsChanged", [](EditorPackage& m) { m.onProjectSettingsChanged(); });
}

json& EditorApp::packageSettings(const std::string& packageId) {
    json& all = settings_.modules;
    if (!all.is_object()) all = json::object();
    json& s = all[packageId];
    if (!s.is_object()) s = json::object();
    return s;
}

void EditorApp::selectEntity(EntityId entity) {
    selection_.select(entity);
}

EntityId EditorApp::createEntity(const char* name) {
    if (play_.running() || !projectOpen_) return kInvalidEntity;
    EntityId e = edit_.createEntity(name);
    edit_.world().get<Transform>(e)->position = sceneView_.placementPoint();
    editing_.putInCurrentFolder(e);  // the folder selected in the Hierarchy
    edit_.markChanged();
    selectEntity(e);
    return e;
}

EntityId EditorApp::createCamera() {
    if (play_.running() || !projectOpen_) return kInvalidEntity;
    World& world = edit_.world();
    const ComponentId cameraId = edit_.registry().idOf(kCameraName);
    const bool first = cameraId == kInvalidComponent || world.entitiesWith(cameraId).empty();
    EntityId e = edit_.createEntity(first ? "Main Camera" : "Camera");
    // where the Scene view looks from: the new camera sees what you see
    Transform* t = world.get<Transform>(e);
    t->position = sceneView_.camera().position;
    t->rotation = quatFromYawPitchRoll(sceneView_.camera().yaw, sceneView_.camera().pitch);
    world.add<Camera>(e);
    world.add(edit_.registry().idOf(kClientOnlyName), e);  // every client gets its own copy; the server none
    editing_.putInCurrentFolder(e);
    edit_.markChanged();
    selectEntity(e);
    return e;
}

const std::string& EditorApp::gpuName() const { return ctx_->caps().adapterName; }

bool& EditorApp::windowOpen(const std::string& id, bool openByDefault) {
    auto it = settings_.windows.find(id);
    if (it == settings_.windows.end()) it = settings_.windows.emplace(id, openByDefault).first;
    return it->second;
}

void EditorApp::focusWindow(const std::string& id) {
    windowOpen(id) = true;
    ImGui::SetWindowFocus(("###" + id).c_str());
}

}  // namespace me::editor
