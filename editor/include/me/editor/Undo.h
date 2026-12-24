#pragma once
// Undo / redo of the editor: one service (UndoService) and many histories (UndoStack): the scene, every open
// document (a shader graph, an animator, a script in the code editor), the project settings, the preferences, the
// project's files, ... Every step has a name ("Change Position", "Delete Node"), shown by Edit > Undo / Redo and
// the History window.
//
// Ctrl+Z, Ctrl+Y and Ctrl+Shift+Z are handled in one place (the editor calls UndoService::handleShortcuts): they go
// to the stack of the window that has the focus, or to the scene's when that window has none. A text field that is
// being edited keeps its own undo of the text while it is active.
//
// A window that edits data binds its stack while it draws (between ImGui::Begin and ImGui::End, before its
// widgets). Edits of widgets in it (ImGui's or ui::'s, from C++ or C#) are noticed by themselves: the stack's step
// ends when the interaction does (a slider released, a field confirmed). After a click on anything else in the window
// (a button that removes a row, a menu item) a SnapshotUndo compares the data, so those need no call either. The
// simplest stack only needs to know how to capture the window's data and how to restore it:
//
//   SnapshotUndo undo_{tr("Mixer"), [this] { return mixer_.toJson(); }, [this](const json& j) { load(j); save(); }};
//
//   if (ImGui::Begin("Mixer")) {
//       context().undo().bind(undo_);       // edits in this window and Ctrl+Z while it has the focus: undo_
//       ImGui::SliderFloat("Volume", &mixer_.volume, 0, 1);   // one step when the slider is released
//   }
//   ImGui::End();
//
// A window whose widgets change nothing undo should follow (views, filters, actions) says so with bindNone(); a
// single widget like that (a search field) is drawn inside an UndoService::Ignore scope. In Debug builds the
// editor warns (once per window) about a widget edit in a window that did neither, and a test opens every window
// and checks that Ctrl+Z undoes an edit in it.
//
// Large data keeps its own efficient steps (terrain strokes, modeled meshes): derive from UndoStack.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

struct ImGuiWindow;

namespace me::editor {

class UndoService;

// One undo history. Registers itself with the service while it exists.
class UndoStack {
public:
    explicit UndoStack(std::string title);
    virtual ~UndoStack();
    UndoStack(const UndoStack&) = delete;
    UndoStack& operator=(const UndoStack&) = delete;

    // What the history is of ("Scene", "Shader Graph: Water.shadergraph"), translated.
    const std::string& title() const { return title_; }
    void setTitle(std::string title) { title_ = std::move(title); }

    // Steps that can be undone / redone (an edit that has not ended yet counts as one).
    virtual size_t undoCount() const = 0;
    virtual size_t redoCount() const = 0;
    // The name of a step, translated: i = 0 is the one undo() / redo() would take now.
    virtual std::string undoName(size_t i = 0) const = 0;
    virtual std::string redoName(size_t i = 0) const = 0;
    virtual bool undo() = 0;
    virtual bool redo() = 0;

    // A widget in a window bound to this stack changed a value; `what` is its label (the step's name when the step
    // has none yet).
    virtual void edited(const std::string& /*what*/) {}
    // Called by the service once a frame while nothing is being dragged or typed: the time to end a step.
    virtual void idle() {}
    // A window bound this stack (every frame it draws).
    virtual void bound() {}
    // Something that tells the data's states apart (for tests): the same before an edit and after its undo.
    virtual std::string fingerprint() const { return {}; }

    bool canUndo() const { return undoCount() > 0; }
    bool canRedo() const { return redoCount() > 0; }

private:
    std::string title_;
};

// A history of snapshots of a window's data (JSON). capture() returns the data now; restore(state) makes the
// data that state again (and saves / applies it like an edit would). The stack keeps the state after every step.
class SnapshotUndo : public UndoStack {
public:
    using Capture = std::function<nlohmann::json()>;
    using Restore = std::function<void(const nlohmann::json&)>;
    SnapshotUndo(std::string title, Capture capture, Restore restore, size_t limit = 200);

    // The data now is where the history starts (after loading other data): forgets the steps.
    void reset();
    // The data was changed by code (not by a widget): `name` names the step (empty: the widget's label or "Change").
    // The step ends at the next idle frame (or commit()).
    void changed(const std::string& name = {});
    // Ends the current step now (before saving, before an action that must be a step of its own).
    void commit();
    bool pending() const { return pending_; }
    // The history starts on the first bind() / changed() when reset() was not called.
    bool started() const { return started_; }
    // Forgets the history and the data it knew (another project): it starts again on the next bind().
    void forget();
    // Grows when the data changes through the stack: a new step, undo, redo ("unsaved" = not the revision saved).
    uint64_t revision() const { return revision_; }

    size_t undoCount() const override { return undo_.size() + (pending_ ? 1 : 0); }
    size_t redoCount() const override { return redo_.size(); }
    std::string undoName(size_t i = 0) const override;
    std::string redoName(size_t i = 0) const override;
    bool undo() override;
    bool redo() override;
    void edited(const std::string& what) override;
    void idle() override { commit(); }
    void bound() override;
    std::string fingerprint() const override;

private:
    struct Step {
        std::string name;
        nlohmann::json state;  // the data before the step (undo_) / after it (redo_)
    };
    Capture capture_;
    Restore restore_;
    size_t limit_;
    std::vector<Step> undo_, redo_;
    nlohmann::json committed_;  // the data after the last step
    std::string name_;          // of the pending step
    bool pending_ = false;
    bool started_ = false;
    uint64_t revision_ = 0;
};

// The editor's undo: which stack every window uses, the shortcuts, the steps' ends. One per editor
// (EditorContext::undo(), or undoService()).
class UndoService {
public:
    // ---- windows: call between ImGui::Begin and ImGui::End, before the window's widgets (every frame it draws)
    // Edits and Ctrl+Z in this window (its child windows and popups too) go to `stack`.
    void bind(UndoStack& stack);
    // This window edits nothing undo should follow (views, searches, actions). Ctrl+Z in it goes to the scene.
    void bindNone();
    // The editor's own stacks, for windows of packages that edit the same data: "scene" (with addUndoParticipant
    // data), "projectSettings" (ProjectSettings/), "preferences" (the editor's preferences), "files" (created, renamed, moved
    // and deleted files of the project). False: no such stack.
    bool bindShared(const std::string& id);
    void setShared(const std::string& id, UndoStack* stack);
    UndoStack* shared(const std::string& id) const;
    // This window shows undo but takes no Ctrl+Z itself (the History window): the window focused before it keeps
    // receiving it. Implies bindNone().
    void passFocus();

    // Widgets drawn while one of these exists change nothing undo follows (a search field, a filter, a zoom).
    struct Ignore {
        Ignore();
        ~Ignore();
        Ignore(const Ignore&) = delete;
        Ignore& operator=(const Ignore&) = delete;
    };
    void pushIgnore() { ++ignore_; }
    void popIgnore() {
        if (ignore_ > 0) --ignore_;
    }

    // ---- undo / redo
    // The stack Ctrl+Z goes to now: the focused window's (the last focused one while a menu is open), else the
    // scene's. Null when there is none (no project open).
    UndoStack* current() const;
    bool undo();
    bool redo();
    // Ctrl+Z, Ctrl+Y, Ctrl+Shift+Z (the editor calls it once a frame). Not while an ImGui text field is active:
    // it has its own undo of the text.
    void handleShortcuts();

    // The scene's history (the fallback of windows without a stack).
    void setScene(UndoStack* scene) { scene_ = scene; }
    UndoStack* scene() const { return scene_; }
    // Every stack that exists, in creation order.
    const std::vector<UndoStack*>& stacks() const { return stacks_; }

    // ---- the editor's frame
    void beginFrame();  // after ImGui::NewFrame
    // Before ImGui::Render. `idle`: nothing is being dragged or typed (the editor adds its own: gizmos, tools), so
    // stacks may end their steps.
    void endFrame(bool idle);

    // ---- what the service knows about windows (checks, tests)
    struct Editable {  // a widget that can change a value (check box, field, slider, combo)
        uint32_t id = 0;
        std::string label;
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // in screen pixels
        bool checkable = false, checked = false, inputable = false;
    };
    struct WindowInfo {
        uint32_t id = 0;     // the ImGui window's id
        std::string name;    // its ImGui name ("Inspector###Inspector")
        UndoStack* stack = nullptr;
        bool none = false;   // bindNone()
        bool passFocus = false;
        int boundFrame = -100;
        int drawnFrame = -100;
        bool warned = false;           // the Debug warning was given
        uint32_t unboundEdits = 0;     // widget edits with no stack and no bindNone()
        std::vector<Editable> editables;  // from the last frame it was drawn
    };
    const WindowInfo* window(uint32_t id) const;
    const WindowInfo* windowNamed(const std::string& stableId) const;  // by the part after "###" (or the whole name)
    std::vector<const WindowInfo*> windows() const;
    // The window Ctrl+Z goes to (0: none focused).
    uint32_t focusedWindow() const { return focused_; }
    // Warnings about windows that edit without undo (also logged once per window in Debug builds).
    void setWarnings(bool on) { warnings_ = on; }

    // ---- for the editor's internals
    void registerStack(UndoStack* stack);
    void unregisterStack(UndoStack* stack);
    void itemInfo(ImGuiWindow* window, uint32_t id, const char* label, int flags);

private:
    WindowInfo& info(ImGuiWindow* window);
    void valueEdited(ImGuiWindow* window, const std::string& stepName);
    std::vector<UndoStack*> stacks_;
    std::vector<std::unique_ptr<WindowInfo>> windows_;
    UndoStack* scene_ = nullptr;
    std::vector<std::pair<std::string, UndoStack*>> shared_;
    uint32_t focused_ = 0;
    int ignore_ = 0;
    // the active widget of this frame and of the frame before: the step name of an edit of it, whether it edits a value
    // (a field, not a list's selectable), was drawn inside an Ignore scope, already reported its edit
    struct Tracked {
        uint32_t id = 0;
        std::string stepName;
        ImGuiWindow* window = nullptr;
        bool value = false, ignored = false, reported = false;
    };
    Tracked active_, previous_;
    int frame_ = 0;
    bool warnings_ = true;
};

// The editor's undo service (the same as EditorContext::undo()).
UndoService& undoService();

// The step name for an edit of the widget labelled `label` ("Change “Position”"), translated.
std::string undoStepName(const char* label);

namespace ui {
// The property the next widgets edit, for the names of undo steps when their own labels are hidden ("##value"):
// ui::propertyRow calls it; a grid of your own calls it with the name it shows.
void undoRowLabel(const char* label);
// The label of the property row being drawn now ("" outside one): the UI recorder names hidden-label widgets with it.
const std::string& undoRowLabelNow();
}  // namespace ui

}  // namespace me::editor
