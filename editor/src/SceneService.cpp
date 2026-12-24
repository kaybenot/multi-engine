#include "SceneService.h"

#include <optional>
#include <utility>

#include "SelectionService.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/runtime/Project.h"

namespace fs = std::filesystem;
using nlohmann::json;

namespace me::editor {

std::string SceneService::displayName() const {
    if (edit_.editingCells()) return trf("{} (cells)", pathToUtf8(edit_.file().stem()));
    return edit_.file().empty() ? std::string(tr("Untitled")) : pathToUtf8(edit_.file().stem());
}

void SceneService::newScene() {
    edit_.clear();
    selection_.dropPrimary();
}

bool SceneService::open(const fs::path& file) {
    std::string error;
    if (!edit_.loadFile(file, &error)) {
        logError("{}", trf("Cannot open scene: {}", error));
        return false;
    }
    selection_.dropPrimary();
    logInfo("{}", trf("Scene opened: {} ({} entities)", pathToUtf8(file.filename()), edit_.world().entityCount()));
    if (host_.opened) host_.opened();
    return true;
}

bool SceneService::reload() {
    if (playing() || edit_.file().empty()) return false;
    std::error_code ec;
    if (!fs::exists(edit_.file(), ec)) return false;
    const EntityId keep = selection_.primary();
    if (edit_.editingCells()) {  // the same cells again
        const CellRegion* region = edit_.cellRegion();
        const std::optional<CellRegion> copy = region ? std::optional<CellRegion>(*region) : std::nullopt;
        std::string error;
        if (!edit_.loadCells(edit_.file(), edit_.cellSize(), copy ? &*copy : nullptr, &error)) return false;
        if (edit_.world().alive(keep)) selection_.setPrimary(keep);
        return true;
    }
    if (!open(edit_.file())) return false;
    if (edit_.world().alive(keep)) selection_.setPrimary(keep);
    return true;
}

bool SceneService::save() {
    if (!project()) return false;
    if (edit_.file().empty()) {
        if (host_.ask) host_.ask(Prompt::SaveAs);
        return false;
    }
    std::string error;
    if (!edit_.saveFile(edit_.file(), &error)) {
        logError("{}", trf("Cannot save scene: {}", error));
        return false;
    }
    logInfo("{}", trf("Scene saved: {}", pathToUtf8(edit_.file().filename())));
    removeRecoveryCopy();
    if (host_.saved) host_.saved();
    return true;
}

void SceneService::runOrAskToSave(std::function<void()> action) {
    if (project() && edit_.dirty()) {
        afterSave_ = std::move(action);
        if (host_.ask) host_.ask(Prompt::Unsaved);
    } else {
        action();
    }
}

void SceneService::continueAfterSave() {
    if (!afterSave_) return;
    auto action = std::move(afterSave_);
    afterSave_ = nullptr;
    action();
}

void SceneService::cancelAfterSave() { afterSave_ = nullptr; }

void SceneService::discardChanges() { edit_.resetHistory(); }

// ============================================================================ recovery

fs::path SceneService::recoveryFile() const {
    const Project* p = project();
    return p ? p->libraryDir() / "Recovery" / "scene.recovery.json" : fs::path();
}

void SceneService::autosave(float dt) {
    // An unsaved scene is copied to Library/Recovery now and then: after a crash (or a power cut)
    // the editor offers it back. Saving the scene removes the copy.
    const int seconds = host_.autosaveSeconds ? host_.autosaveSeconds() : 0;
    if (!project() || seconds <= 0 || playing() || !edit_.dirty()) {
        autosaveTimer_ = 0;
        return;
    }
    autosaveTimer_ += dt;
    if (autosaveTimer_ < static_cast<float>(seconds)) return;
    autosaveTimer_ = 0;
    writeRecoveryCopy();
}

void SceneService::writeRecoveryCopy() noexcept {
    try {
        if (!project() || !edit_.dirty()) return;
        std::error_code ec;
        fs::create_directories(recoveryFile().parent_path(), ec);
        json data{{"file", pathToUtf8(edit_.file())}, {"scene", edit_.save()}};
        scene::writeJson(recoveryFile(), data);
    } catch (...) {
        // best effort (this also runs from the crash handler)
    }
}

void SceneService::removeRecoveryCopy() {
    if (!project()) return;
    std::error_code ec;
    fs::remove(recoveryFile(), ec);
}

void SceneService::checkRecovery() {
    std::error_code ec;
    recoveryCandidate_.clear();
    const fs::path file = recoveryFile();
    if (file.empty() || !fs::exists(file, ec)) return;
    json data;
    if (!scene::readJson(file, data) || !data.contains("scene")) {
        fs::remove(file, ec);
        return;
    }
    // Only offer it for the scene that is open now (the startup scene, usually).
    fs::path scene = pathFromUtf8(data.value("file", std::string()));
    if (scene != edit_.file()) {
        if (!scene.empty() && fs::exists(scene, ec)) open(scene);
        else if (!scene.empty()) return;
    }
    recoveryCandidate_ = file;
    if (host_.ask) host_.ask(Prompt::Recovery);
}

bool SceneService::restoreRecovery() {
    json data;
    std::string error;
    const fs::path copy = std::exchange(recoveryCandidate_, fs::path());
    if (!scene::readJson(copy, data, &error) || !data.contains("scene")) {
        logError("{}", error);
        return false;
    }
    const fs::path file = pathFromUtf8(data.value("file", std::string()));
    edit_.load(data["scene"]);
    edit_.setFile(file);
    edit_.markChanged();  // restored but not saved yet
    logInfo("{}", tr("Unsaved changes restored. Save the scene to keep them."));
    return true;
}

void SceneService::discardRecovery() {
    std::error_code ec;
    fs::remove(std::exchange(recoveryCandidate_, fs::path()), ec);
}

}  // namespace me::editor
