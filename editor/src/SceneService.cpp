#include "SceneService.h"

#include <algorithm>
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

namespace {
constexpr const char* kUnanswered = "scene.unanswered.json";

// Of a scene, or of the newest cell of a streaming map.
fs::file_time_type lastWritten(const fs::path& scene) {
    std::error_code ec;
    if (!fs::is_directory(scene, ec)) return fs::last_write_time(scene, ec);
    fs::file_time_type newest = fs::file_time_type::min();
    for (const auto& e : fs::directory_iterator(scene, ec)) newest = std::max(newest, e.last_write_time(ec));
    return newest;
}
}  // namespace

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

bool SceneService::writeRecoveryCopy(bool unused) noexcept {
    try {
        if (!project() || !edit_.dirty()) return true;
        setRecoveryAside();
        std::error_code ec;
        fs::create_directories(recoveryFile().parent_path(), ec);
        json data{{"file", pathToUtf8(edit_.file())}, {"scene", edit_.save()}};
        if (unused) data["unused"] = true;
        if (edit_.editingCells()) {  // of a streaming map: which ones, so that saving puts them back into their files
            data["cells"] = {{"size", edit_.cellSize()}};
            if (const CellRegion* r = edit_.cellRegion()) data["cells"]["region"] = {r->min.x, r->min.z, r->max.x, r->max.z};
        }
        return scene::writeJson(recoveryFile(), data);
    } catch (...) {
        return false;  // best effort (this also runs from the crash handler)
    }
}

// The question about an older copy was not answered yet (an AI assistant went on without it): it stays, under another name.
void SceneService::setRecoveryAside() {
    if (recoveryCandidate_.empty() || recoveryCandidate_ != recoveryFile()) return;
    const fs::path aside = recoveryFile().parent_path() / kUnanswered;
    std::error_code ec;
    fs::rename(recoveryCandidate_, aside, ec);
    if (!ec) recoveryCandidate_ = aside;
}

void SceneService::removeRecoveryCopy() {
    if (!project()) return;
    setRecoveryAside();
    std::error_code ec;
    fs::remove(recoveryFile(), ec);
}

bool SceneService::checkRecovery(bool takeBack) {
    std::error_code ec;
    recoveryCandidate_.clear();
    recoveryUnused_ = false;
    fs::path file = recoveryFile();
    if (file.empty()) return false;
    if (!fs::exists(file, ec)) file = file.parent_path() / kUnanswered;
    if (!fs::exists(file, ec)) return false;
    json data;
    if (!scene::readJson(file, data) || !data.contains("scene")) {
        fs::remove(file, ec);
        return false;
    }
    // Only offer it for the scene that is open now (the startup scene, usually).
    fs::path scene = pathFromUtf8(data.value("file", std::string()));
    if (scene != edit_.file() || data.contains("cells")) {
        if (!scene.empty() && fs::exists(scene, ec)) {
            if (!data.contains("cells")) open(scene);
        } else if (!scene.empty()) {
            return false;
        }
    }
    recoveryCandidate_ = file;
    recoveryUnused_ = data.value("unused", false);
    if (takeBack && recoveryUnused_ && (scene.empty() || lastWritten(scene) <= fs::last_write_time(file, ec)) && restoreRecovery()) return true;
    if (host_.ask) host_.ask(Prompt::Recovery);
    return false;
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
    if (const auto cells = data.find("cells"); cells != data.end()) {  // of a streaming map: opened as such, then what was unsaved
        const json at = cells->value("region", json());
        std::optional<CellRegion> region;
        if (at.is_array() && at.size() == 4) region = CellRegion{{at[0].get<int32_t>(), at[1].get<int32_t>()}, {at[2].get<int32_t>(), at[3].get<int32_t>()}};
        if (!edit_.loadCells(file, cells->value("size", 256.0f), region ? &*region : nullptr, &error)) {
            logError("{}", error);
            recoveryCandidate_ = copy;
            return false;
        }
        selection_.dropPrimary();
    }
    edit_.load(data["scene"]);
    edit_.setFile(file);
    edit_.markChanged();  // restored but not saved yet
    std::error_code ec;
    if (copy != recoveryFile()) fs::rename(copy, recoveryFile(), ec);  // asked again only while it is not saved
    logInfo("{}", tr("Unsaved changes restored. Save the scene to keep them."));
    return true;
}

void SceneService::discardRecovery() {
    std::error_code ec;
    fs::remove(std::exchange(recoveryCandidate_, fs::path()), ec);
}

}  // namespace me::editor
