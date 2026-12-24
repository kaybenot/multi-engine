// The editor's undo stacks (me/editor/Undo.h): the scene, the project's files, the settings windows, the
// Inspector of a file; Edit > Undo / Redo and the History window.
#include <imgui.h>

#include <algorithm>
#include <fstream>

#include "EditorApp.h"
#include "me/core/Log.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/maps/Maps.h"
#ifdef ME_WITH_DOTNET
#include "me/scripting/ManagedModule.h"
#endif

namespace me::editor {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

// A small text file as it is now (null: missing or too big to keep in the history).
json fileState(const fs::path& file) {
    std::error_code ec;
    const auto size = fs::file_size(file, ec);
    if (ec || size > 1024 * 1024) return nullptr;
    std::ifstream in(file, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.find('\0') != std::string::npos) return nullptr;  // binary (an image, a model): its importer settings are in the .meta
    return text;
}

void writeFileState(const fs::path& file, const json& state) {
    if (!state.is_string()) return;
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    const std::string& text = state.get_ref<const std::string&>();
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

}  // namespace

// ============================================================================ the scene

SceneUndo::SceneUndo(EditorApp& app) : UndoStack(tr("Scene")), app_(app) {}

size_t SceneUndo::undoCount() const { return app_.play_.running() || !app_.projectOpen_ ? 0 : app_.edit_.undoCount(); }
size_t SceneUndo::redoCount() const { return app_.play_.running() || !app_.projectOpen_ ? 0 : app_.edit_.redoCount(); }
std::string SceneUndo::undoName(size_t i) const { return app_.edit_.undoName(i); }
std::string SceneUndo::redoName(size_t i) const { return app_.edit_.redoName(i); }
bool SceneUndo::undo() { return app_.undoScene(); }
bool SceneUndo::redo() { return app_.redoScene(); }
void SceneUndo::edited(const std::string& what) { app_.edit_.nameStep(what); }
std::string SceneUndo::fingerprint() const { return app_.edit_.save().dump(); }

bool EditorApp::undoScene() {
    if (play_.running() || !projectOpen_ || !edit_.undo()) return false;
    selection_.dropDead(edit_.world());
    return true;
}

bool EditorApp::redoScene() {
    if (play_.running() || !projectOpen_ || !edit_.redo()) return false;
    selection_.dropDead(edit_.world());
    return true;
}

// ============================================================================ the project's files

FilesUndo::FilesUndo(EditorApp& app) : UndoStack(tr("Project files")), app_(app) {}

void FilesUndo::record(Op op) {
    if (replaying_) return;
    undo_.push_back(std::move(op));
    if (undo_.size() > 200) undo_.erase(undo_.begin());
    redo_.clear();  // files of undone creations stay in the trash until the project closes
}

void FilesUndo::clear() {
    undo_.clear();
    redo_.clear();
}

bool FilesUndo::apply(Op& op, bool forward) {
    replaying_ = true;
    bool ok = false;
    std::error_code ec;
    switch (op.kind) {
        case Op::Kind::Move: {
            const fs::path& from = forward ? op.path : op.other;
            const fs::path& to = forward ? op.other : op.path;
            if (from.parent_path() == to.parent_path()) {
                const bool dir = fs::is_directory(from, ec);
                ok = app_.renamePath(from, pathToUtf8(dir ? to.filename() : to.stem()));
            } else {
                ok = app_.movePath(from, to.parent_path());
            }
            break;
        }
        case Op::Kind::Create:  // forward: back from the trash; backward: into it
            ok = forward ? app_.untrashPath(op.other, op.path) : app_.trashPath(op.path, &op.other);
            break;
        case Op::Kind::Delete:
            ok = forward ? app_.trashPath(op.path, &op.other) : app_.untrashPath(op.other, op.path);
            break;
        case Op::Kind::Write: {
            std::ofstream out(op.path, std::ios::binary | std::ios::trunc);
            const std::string& text = forward ? op.after : op.before;
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            ok = static_cast<bool>(out);
            out.close();
            if (!ok) logError("{}", trf("Cannot write {}", pathToUtf8(op.path.filename())));
            app_.refreshAssets();
            if (const AssetInfo* info = app_.assets_.findByPath(op.path)) app_.assetChanged(info->id);
            break;
        }
    }
    replaying_ = false;
    return ok;
}

bool FilesUndo::undo() {
    if (undo_.empty()) return false;
    Op op = std::move(undo_.back());
    undo_.pop_back();
    if (!apply(op, false)) return false;  // logged; the step is dropped (the files changed outside)
    redo_.push_back(std::move(op));
    return true;
}

bool FilesUndo::redo() {
    if (redo_.empty()) return false;
    Op op = std::move(redo_.back());
    redo_.pop_back();
    if (!apply(op, true)) return false;
    undo_.push_back(std::move(op));
    return true;
}

std::string FilesUndo::fingerprint() const {
    std::string out;
    std::error_code ec;
    for (const Op& op : undo_) out += pathToUtf8(op.path) + (fs::exists(op.path, ec) ? "+" : "-") + "\n";
    for (const Op& op : redo_) out += pathToUtf8(op.path) + (fs::exists(op.path, ec) ? "+" : "-") + "\n";
    return out;
}

void EditorApp::recordFileCreated(const fs::path& file) {
    if (!filesUndo_) return;
    filesUndo_->record({FilesUndo::Op::Kind::Create, trf("Create {}", pathToUtf8(file.filename())), file, {}});
}

void EditorApp::recordFileWritten(const fs::path& file, std::string before, std::string after) {
    if (!filesUndo_ || before == after || before.size() + after.size() > 8 * 1024 * 1024) return;
    FilesUndo::Op op{FilesUndo::Op::Kind::Write, trf("Edit {}", pathToUtf8(file.filename())), file, {}};
    op.before = std::move(before);
    op.after = std::move(after);
    filesUndo_->record(std::move(op));
}

void EditorApp::recordFilesCreatedIn(const fs::path& folder, const std::vector<fs::path>& before) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(folder, ec)) {
        const fs::path& p = entry.path();
        if (p.extension() == ".meta" || std::find(before.begin(), before.end(), p) != before.end()) continue;
        recordFileCreated(p);
    }
}

// ============================================================================ settings windows

SnapshotUndo& EditorApp::assetUndo(const fs::path& file) {
    auto it = assetUndo_.find(file);
    if (it != assetUndo_.end()) return *it->second;
    if (assetUndo_.size() >= 32) assetUndo_.erase(assetUndo_.begin());  // the history of files looked at long ago
    fs::path meta = file;
    meta += ".meta";
    auto stack = std::make_unique<SnapshotUndo>(
        trf("Inspector: {}", pathToUtf8(file.filename())),
        [file, meta] { return json{{"file", fileState(file)}, {"meta", fileState(meta)}}; },
        [this, file, meta](const json& state) {
            writeFileState(file, state["file"]);
            writeFileState(meta, state["meta"]);
            refreshAssets();  // reimports what changed; the Inspector reads the file again
        });
    SnapshotUndo& ref = *stack;
    assetUndo_[file] = std::move(stack);
    return ref;
}

void EditorApp::setupUndo() {
    sceneUndo_ = std::make_unique<SceneUndo>(*this);
    undoService().setScene(sceneUndo_.get());
    filesUndo_ = std::make_unique<FilesUndo>(*this);
    undoService().setShared("files", filesUndo_.get());
    // the titles translated now (the panels are made before the language is known)
    projectSettings_.undo().setTitle(tr("Project Settings"));
    preferences_.undo().setTitle(tr("Preferences"));
    playSettings_.undo().setTitle(tr("Play settings"));
    buildSettings_.undo().setTitle(tr("Build Settings"));
    undoService().setShared("projectSettings", &projectSettings_.undo());
    undoService().setShared("preferences", &preferences_.undo());
}

SnapshotUndo& EditorApp::managedUndo(const std::string& window) {
    auto& slot = managedUndo_[window];
    if (!slot) {
        // the state is whatever text the window returns (C#: EditorWindow.CaptureUndoState / RestoreUndoState)
        auto ask = [this, window](json request) -> json {
#ifndef ME_WITH_DOTNET
            (void)this;
            return nullptr;
#else
            if (!managedModule_) return nullptr;
            request["window"] = window;
            const json answer = json::parse(managedModule_->packageRequest("me.editor.ui", request.dump()), nullptr, false);
            if (!answer.is_object() || !answer.value("ok", false)) {
                logWarn("undo of {}: {}", window, answer.is_object() ? answer.value("error", std::string()) : std::string("no answer"));
                return nullptr;
            }
            return answer.value("state", json());
#endif
        };
        const size_t dot = window.rfind('.');
        slot = std::make_unique<SnapshotUndo>(
            dot == std::string::npos ? window : window.substr(dot + 1), [ask] { return ask(json{{"op", "undoCapture"}}); },
            [ask](const json& state) { ask(json{{"op", "undoRestore"}, {"state", state}}); });
    }
    return *slot;
}

// ============================================================================ menu and history

void EditorApp::drawUndoMenuItems() {
    UndoStack* stack = undoService().current();
    const bool canUndo = stack && stack->canUndo(), canRedo = stack && stack->canRedo();
    const std::string undoLabel = (canUndo ? trf("Undo {}", stack->undoName()) : std::string(tr("Undo"))) + "###undo";
    const std::string redoLabel = (canRedo ? trf("Redo {}", stack->redoName()) : std::string(tr("Redo"))) + "###redo";
    if (ImGui::MenuItem(undoLabel.c_str(), "Ctrl+Z", false, canUndo)) undoService().undo();
    if (ImGui::MenuItem(redoLabel.c_str(), "Ctrl+Y", false, canRedo)) undoService().redo();
    if (ImGui::MenuItem(tr("History"), nullptr, windowOpen("UndoHistory"))) {
        bool& open = windowOpen("UndoHistory");
        open = !open;
        if (open) focusWindow("UndoHistory");
    }
}

}  // namespace me::editor
