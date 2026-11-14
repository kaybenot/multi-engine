#pragma once
// The common part of an editor window that edits one asset file (Animator, Audio Designer, ...):
//
//   - undo / redo of the document as JSON snapshots (JsonUndo): every edit calls changed(), and an
//     edit step ends when the mouse is released (endFrame()), so a drag is one step;
//   - the unsaved-changes marker (title() adds " *") and Ctrl+S / Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z while
//     the window is focused (handleShortcuts());
//   - a question before unsaved changes are lost (another file opened, the window closed):
//     guard(then) runs `then` at once when there is nothing to lose, else after Save / Don't save.
//
// The window keeps its own data; the document only needs a snapshot of it, a way to load a snapshot
// back and a way to write the file:
//
//   doc_.bind({.snapshot = [this] { return c_.toJson(); },
//              .restore = [this](const json& j) { AnimatorController::fromJson(j, c_); },
//              .save = [this](std::string* e) { return writeAnimatorController(path_, c_, e); }});
//   doc_.opened();                          // after loading a file
//   if (edited) doc_.changed();             // after an edit
//   ImGui::Begin(doc_.title(tr("Animator"), "Animator").c_str(), &open);
//   doc_.handleShortcuts();                 // inside the window
//   doc_.endFrame();  doc_.drawGuard();     // once per frame
#include <functional>
#include <string>

#include <nlohmann/json.hpp>

#include "me/editor/NodeCanvas.h"

namespace me::editor {

class AssetDocument {
public:
    struct Binding {
        std::function<nlohmann::json()> snapshot;            // the document now
        std::function<void(const nlohmann::json&)> restore;  // load a snapshot (undo / redo)
        std::function<bool(std::string* error)> save;        // write the file
    };
    void bind(Binding binding) { binding_ = std::move(binding); }

    // A file was (re)loaded: the history starts here and nothing is unsaved.
    void opened();
    // The document changed (one undo step per edit, ended by endFrame()).
    void changed() { undo_.markChanged(); }
    // Ends the current edit step when no mouse button is held (call once per frame).
    void endFrame();

    bool dirty() const { return dirty_ || undo_.pending(); }
    bool save();  // false (and logged) when writing failed
    bool undo();
    bool redo();
    bool canUndo() const { return undo_.canUndo(); }
    bool canRedo() const { return undo_.canRedo(); }

    // The window's title (translated) with " *" while unsaved, and a stable ImGui id: "Animator *###Animator".
    std::string title(const char* translatedTitle, const char* id) const;
    // Ctrl+S, Ctrl+Z, Ctrl+Y / Ctrl+Shift+Z while the current window (or one of its children) is focused.
    void handleShortcuts();

    // Runs `then` now when nothing is unsaved, else asks first (drawGuard() shows the question).
    void guard(std::function<void()> then);
    void drawGuard();

private:
    Binding binding_;
    JsonUndo undo_;
    bool dirty_ = false;
    std::function<void()> pending_;
    bool ask_ = false;
};

}  // namespace me::editor
