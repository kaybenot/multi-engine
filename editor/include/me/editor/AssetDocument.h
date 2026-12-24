#pragma once
// The common part of an editor window that edits one asset file (Animator, Audio Designer, ...):
//
//   - undo / redo of the document as JSON snapshots (a SnapshotUndo stack, me/editor/Undo.h): edits of widgets in the
//     window are noticed by themselves and every edit ends when the interaction does (a drag is one step); code that
//     changes the document calls changed();
//   - the unsaved-changes marker (title() adds " *") and Ctrl+S while the window is focused (handleShortcuts(), which
//     also binds the document's undo stack to the window: Ctrl+Z / Ctrl+Y reach it through the editor's undo service);
//   - a question before unsaved changes are lost (another file opened, the window closed):
//     guard(then) runs `then` at once when there is nothing to lose, else after Save / Don't save. The editor asks the
//     same about every document (all()) before it closes or opens another project.
//
// The window keeps its own data; the document only needs a snapshot of it, a way to load a snapshot
// back and a way to write the file:
//
//   doc_.bind({.snapshot = [this] { return c_.toJson(); },
//              .restore = [this](const json& j) { AnimatorController::fromJson(j, c_); },
//              .save = [this](std::string* e) { return writeAnimatorController(path_, c_, e); }});
//   doc_.recoverable("Animator", [this] { return path_; });  // unsaved changes survive a crash of the editor
//   doc_.opened();                          // after loading a file
//   if (edited) doc_.changed();             // after an edit made by code (widgets are noticed by themselves)
//   ImGui::Begin(doc_.title(tr("Animator"), "Animator").c_str(), &open);
//   doc_.handleShortcuts();                 // inside the window, before its widgets
//   doc_.endFrame();  doc_.drawGuard();     // once per frame
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/editor/Undo.h"

namespace me::editor {

class AssetDocument {
public:
    AssetDocument();
    ~AssetDocument();
    AssetDocument(const AssetDocument&) = delete;
    AssetDocument& operator=(const AssetDocument&) = delete;

    // Every document of the editor and its packages, in creation order.
    static const std::vector<AssetDocument*>& all();
    // Those with changes that would be lost now.
    static std::vector<AssetDocument*> allUnsaved();

    struct Binding {
        std::function<nlohmann::json()> snapshot;            // the document now
        std::function<void(const nlohmann::json&)> restore;  // load a snapshot (undo / redo)
        std::function<bool(std::string* error)> save;        // write the file
    };
    void bind(Binding binding) { binding_ = std::move(binding); }

    // Unsaved changes are kept in recovery copies and offered back after a crash. `kind` tells the kinds of documents
    // apart (not translated); `file`: the file shown now (empty: none). After a crash the file is opened as a double-click
    // would, or by `open` (with the snapshot that comes back next) for a window a double-click may not lead to.
    void recoverable(std::string kind, std::function<std::filesystem::path()> file,
                     std::function<void(const std::filesystem::path& file, const nlohmann::json& snapshot)> open = {});
    // For the recovery copies: the document's kind and file (empty: takes no part), what it shows, putting a copy back as
    // an unsaved step.
    const std::string& recoveryKind() const;
    std::filesystem::path recoveryFile() const;
    nlohmann::json copy() const { return binding_.snapshot ? binding_.snapshot() : nlohmann::json(); }
    bool openForRecovery(const std::filesystem::path& file, const nlohmann::json& snapshot);  // false: it has no `open`
    void restoreCopy(const nlohmann::json& snapshot, const std::string& step);

    // A file was (re)loaded: the history starts here and nothing is unsaved.
    void opened();
    // The document changed by code (one undo step per edit, ended when the interaction ends). `step` names it.
    void changed(const std::string& step = {}) { undo_.changed(step); }
    // Once per frame (kept for the windows that call it; the undo service ends the steps).
    void endFrame() {}

    bool dirty() const { return dirty_ || undo_.pending() || undo_.revision() != savedRevision_; }
    // dirty() after the edit in progress ended: a widget that was used but changed nothing (another file chosen in a list)
    // leaves nothing unsaved.
    bool unsaved();
    // What the document is called in questions and lists: its window's title.
    const std::string& name() const { return undo_.title(); }
    bool save();  // false (and logged) when writing failed
    bool undo() { return undo_.undo(); }
    bool redo() { return undo_.redo(); }
    bool canUndo() const { return undo_.canUndo(); }
    bool canRedo() const { return undo_.canRedo(); }
    SnapshotUndo& undoStack() { return undo_; }

    // The window's title (translated) with " *" while unsaved, and a stable ImGui id: "Animator *###Animator".
    std::string title(const char* translatedTitle, const char* id) const;
    // Inside the window, before its widgets: binds the document's undo stack to the window (Ctrl+Z / Ctrl+Y while it or
    // one of its children has the focus) and handles Ctrl+S.
    void handleShortcuts();

    // Runs `then` now when nothing is unsaved, else asks first (drawGuard() shows the question).
    void guard(std::function<void()> then);
    void drawGuard();

private:
    Binding binding_;
    SnapshotUndo undo_{"", [this] { return binding_.snapshot ? binding_.snapshot() : nlohmann::json(); },
                       [this](const nlohmann::json& state) {
                           if (binding_.restore) binding_.restore(state);
                       }};
    uint64_t savedRevision_ = 0;
    bool dirty_ = false;
    std::function<void()> pending_;
    bool ask_ = false;
};

}  // namespace me::editor
