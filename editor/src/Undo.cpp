#include "me/editor/Undo.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cstring>

#include "me/core/Log.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"

// imgui.dll: cmake/imgui/ImGuiHooks.cpp
using MeImGuiItemAdd = void (*)(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* item);
using MeImGuiItemInfo = void (*)(ImGuiContext* ctx, ImGuiID id, const char* label, ImGuiItemStatusFlags flags);
IMGUI_API void meImGuiSetItemHooks(ImGuiContext* ctx, MeImGuiItemAdd add, MeImGuiItemInfo info);

namespace me::editor {

using nlohmann::json;

namespace {

void hookItemInfo(ImGuiContext* ctx, ImGuiID id, const char* label, ImGuiItemStatusFlags flags) {
    if (ctx && ctx->CurrentWindow) undoService().itemInfo(ctx->CurrentWindow, id, label, flags);
}

// The window whose undo an item belongs to: across child windows and popups (a combo's list, a color picker) to
// the window they are in.
ImGuiWindow* ownerOf(ImGuiWindow* window) {
    ImGuiWindow* w = window->RootWindowPopupTree ? window->RootWindowPopupTree : window;
    return w->RootWindow ? w->RootWindow : w;
}

bool startsWith(const char* s, const char* prefix) { return s && std::strncmp(s, prefix, std::strlen(prefix)) == 0; }

// The window Ctrl+Z should go to is not a menu bar, a menu or the dock space behind the windows.
bool focusable(const ImGuiWindow* w) {
    if (!w) return false;
    if (w->Flags & (ImGuiWindowFlags_Popup | ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_ChildMenu)) return false;
    return !startsWith(w->Name, "##MainMenuBar") && !startsWith(w->Name, "WindowOverViewport");
}

// The item that was active at the end of the frame before (any item: a button, a menu item, a canvas), and the label
// ImGui knows of the active one.
struct LastActive {
    ImGuiID id = 0;
    ImGuiWindow* window = nullptr;
    std::string label;
};
LastActive lastActive;
std::string activeLabel;

std::string rowLabel;  // ui::propertyRow's label: names edits of widgets with a hidden label ("##value")

}  // namespace

// ============================================================================ UndoStack

UndoStack::UndoStack(std::string title) : title_(std::move(title)) { undoService().registerStack(this); }

UndoStack::~UndoStack() { undoService().unregisterStack(this); }

// ============================================================================ SnapshotUndo

SnapshotUndo::SnapshotUndo(std::string title, Capture capture, Restore restore, size_t limit)
    : UndoStack(std::move(title)), capture_(std::move(capture)), restore_(std::move(restore)), limit_(std::max<size_t>(limit, 1)) {}

void SnapshotUndo::reset() {
    undo_.clear();
    redo_.clear();
    name_.clear();
    pending_ = false;
    committed_ = capture_ ? capture_() : json();
    started_ = true;
}

void SnapshotUndo::forget() {
    undo_.clear();
    redo_.clear();
    name_.clear();
    pending_ = false;
    committed_ = nullptr;
    started_ = false;
}

void SnapshotUndo::bound() {
    if (!started_) reset();
}

void SnapshotUndo::changed(const std::string& name) {
    if (!started_) {
        // the data before the change is gone: the history starts after it
        reset();
        return;
    }
    pending_ = true;
    if (!name.empty()) name_ = name;  // code names it: wins over a widget's label
}

void SnapshotUndo::edited(const std::string& what) {
    if (!started_) {
        reset();
        return;
    }
    pending_ = true;
    if (name_.empty()) name_ = what;
}

void SnapshotUndo::commit() {
    if (!pending_) return;
    pending_ = false;
    std::string name = std::move(name_);
    name_.clear();
    json now = capture_ ? capture_() : json();
    if (now == committed_) return;  // an edit that changed nothing (or changed it back)
    undo_.push_back({name.empty() ? std::string(tr("Change")) : std::move(name), std::move(committed_)});
    if (undo_.size() > limit_) undo_.erase(undo_.begin());
    redo_.clear();
    committed_ = std::move(now);
    ++revision_;
}

std::string SnapshotUndo::undoName(size_t i) const {
    if (pending_) {
        if (i == 0) return name_.empty() ? std::string(tr("Change")) : name_;
        --i;
    }
    return i < undo_.size() ? undo_[undo_.size() - 1 - i].name : std::string();
}

std::string SnapshotUndo::redoName(size_t i) const { return i < redo_.size() ? redo_[redo_.size() - 1 - i].name : std::string(); }

bool SnapshotUndo::undo() {
    commit();
    if (undo_.empty()) return false;
    Step step = std::move(undo_.back());
    undo_.pop_back();
    redo_.push_back({step.name, std::move(committed_)});
    committed_ = std::move(step.state);
    if (restore_) restore_(committed_);
    pending_ = false;  // what restore() reported is the state itself
    ++revision_;
    return true;
}

bool SnapshotUndo::redo() {
    commit();
    if (redo_.empty()) return false;
    Step step = std::move(redo_.back());
    redo_.pop_back();
    undo_.push_back({step.name, std::move(committed_)});
    committed_ = std::move(step.state);
    if (restore_) restore_(committed_);
    pending_ = false;
    ++revision_;
    return true;
}

std::string SnapshotUndo::fingerprint() const { return capture_ ? capture_().dump() : std::string(); }

// ============================================================================ UndoService

UndoService& undoService() {
    static UndoService* service = new UndoService();  // never destroyed: stacks of packages may outlive the editor
    return *service;
}

std::string undoStepName(const char* label) {
    std::string text = label ? ui::visibleLabel(label) : std::string();
    if (text.empty()) text = rowLabel;
    return text.empty() ? std::string(tr("Change")) : trf("Change “{}”", text);
}

UndoService::Ignore::Ignore() { undoService().pushIgnore(); }
UndoService::Ignore::~Ignore() { undoService().popIgnore(); }

void UndoService::registerStack(UndoStack* stack) { stacks_.push_back(stack); }

void UndoService::unregisterStack(UndoStack* stack) {
    stacks_.erase(std::remove(stacks_.begin(), stacks_.end(), stack), stacks_.end());
    for (auto& w : windows_)
        if (w->stack == stack) w->stack = nullptr;
    if (scene_ == stack) scene_ = nullptr;
    for (auto& [name, s] : shared_)
        if (s == stack) s = nullptr;
}

UndoService::WindowInfo& UndoService::info(ImGuiWindow* window) {
    for (auto& w : windows_)
        if (w->id == window->ID) return *w;
    auto w = std::make_unique<WindowInfo>();
    w->id = window->ID;
    w->name = window->Name;
    windows_.push_back(std::move(w));
    return *windows_.back();
}

const UndoService::WindowInfo* UndoService::window(uint32_t id) const {
    for (auto& w : windows_)
        if (w->id == id) return w.get();
    return nullptr;
}

const UndoService::WindowInfo* UndoService::windowNamed(const std::string& stableId) const {
    for (auto& w : windows_) {
        const size_t hash = w->name.find("###");
        const std::string id = hash == std::string::npos ? w->name : w->name.substr(hash + 3);
        if (id == stableId) return w.get();
    }
    return nullptr;
}

std::vector<const UndoService::WindowInfo*> UndoService::windows() const {
    std::vector<const WindowInfo*> out;
    for (auto& w : windows_) out.push_back(w.get());
    return out;
}

void UndoService::bind(UndoStack& stack) {
    ImGuiWindow* current = ImGui::GetCurrentWindowRead();
    if (!current) return;
    WindowInfo& w = info(ownerOf(current));
    w.stack = &stack;
    w.none = false;
    w.passFocus = false;
    w.boundFrame = frame_;
    stack.bound();
}

void UndoService::bindNone() {
    ImGuiWindow* current = ImGui::GetCurrentWindowRead();
    if (!current) return;
    WindowInfo& w = info(ownerOf(current));
    w.stack = nullptr;
    w.none = true;
    w.passFocus = false;
    w.boundFrame = frame_;
}

void UndoService::setShared(const std::string& id, UndoStack* stack) {
    for (auto& [name, s] : shared_)
        if (name == id) {
            s = stack;
            return;
        }
    shared_.emplace_back(id, stack);
}

UndoStack* UndoService::shared(const std::string& id) const {
    if (id == "scene") return scene_;
    for (const auto& [name, s] : shared_)
        if (name == id) return s;
    return nullptr;
}

bool UndoService::bindShared(const std::string& id) {
    UndoStack* stack = shared(id);
    if (!stack) return false;
    bind(*stack);
    return true;
}

void UndoService::passFocus() {
    bindNone();
    if (ImGuiWindow* current = ImGui::GetCurrentWindowRead()) info(ownerOf(current)).passFocus = true;
}

UndoStack* UndoService::current() const {
    if (const WindowInfo* w = window(focused_); w && w->stack && w->boundFrame >= frame_ - 2) return w->stack;
    return scene_;
}

bool UndoService::undo() {
    UndoStack* stack = current();
    return stack && stack->undo();
}

bool UndoService::redo() {
    UndoStack* stack = current();
    return stack && stack->redo();
}

void UndoService::handleShortcuts() {
    ImGuiContext& g = *GImGui;
    if (g.ActiveId != 0 && ImGui::GetInputTextState(g.ActiveId)) return;  // a text field: its own undo of the text
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z)) undo();
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Y) || ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z)) redo();
}

void UndoService::beginFrame() {
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (ctx && !ctx->TestEngineHookItems) meImGuiSetItemHooks(ctx, nullptr, hookItemInfo);
    ++frame_;
    ignore_ = 0;
    rowLabel.clear();
    // the window Ctrl+Z goes to: the focused one; while a menu or popup has the focus, the one before it
    if (ctx && ctx->NavWindow) {
        ImGuiWindow* owner = ownerOf(ctx->NavWindow);
        const WindowInfo* known = window(owner->ID);
        if (focusable(owner) && !(known && known->passFocus)) focused_ = owner->ID;
    }
}

void UndoService::endFrame(bool idle) {
    // Edits ImGui marks after the widget reported its status (a number typed into InputScalar / InputFloat, the
    // fields of ui::sliderFloat): the active widget was edited this frame.
    // A field confirmed with Enter is marked edited after it let go of the active id: then it is the widget that was
    // active in the frame before.
    ImGuiContext& g = *GImGui;
    if (g.ActiveIdHasBeenEditedThisFrame) {
        const bool stillActive = g.ActiveId != 0;
        const Tracked& t = stillActive ? active_ : previous_;
        ImGuiWindow* window = stillActive ? g.ActiveIdWindow : t.window;
        const uint32_t id = stillActive ? g.ActiveId : g.ActiveIdPreviousFrame;
        if (window && id != 0 && t.id == id && t.value && !t.ignored && !t.reported) valueEdited(window, t.stepName);
    }
    // A click that ended may have changed the window's data without a widget that edits a value: a button that adds or
    // removes a list's row, a menu item. The stack compares its data and makes a step only when it differs.
    if (lastActive.id != 0 && lastActive.id != g.ActiveId && lastActive.window && lastActive.id != lastActive.window->MoveId &&
        !(previous_.id == lastActive.id && previous_.ignored)) {
        const WindowInfo* w = window(ownerOf(lastActive.window)->ID);
        if (w && w->stack && w->boundFrame >= frame_ - 1)
            if (auto* snapshots = dynamic_cast<SnapshotUndo*>(w->stack)) snapshots->edited(lastActive.label);
    }
    lastActive = {g.ActiveId, g.ActiveId ? g.ActiveIdWindow : nullptr, g.ActiveId ? std::move(activeLabel) : std::string()};
    activeLabel.clear();
    previous_ = active_.id == g.ActiveId && g.ActiveId != 0 ? active_ : Tracked{};
    active_ = Tracked{};
    if (!idle) return;
    for (UndoStack* stack : std::vector<UndoStack*>(stacks_)) stack->idle();
}

void UndoService::itemInfo(ImGuiWindow* window, uint32_t id, const char* label, int flags) {
    if (id == window->ID) {  // the window itself (at Begin): a new frame of its items
        rowLabel.clear();
        if (!(window->Flags & (ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_Popup | ImGuiWindowFlags_Tooltip))) {
            WindowInfo& w = info(window);
            w.drawnFrame = frame_;
            w.editables.clear();
        }
        return;
    }
    const bool checkable = (flags & ImGuiItemStatusFlags_Checkable) != 0;
    const bool inputable = (flags & ImGuiItemStatusFlags_Inputable) != 0;
    const bool edited = (flags & ImGuiItemStatusFlags_Edited) != 0;
    // Which edits change a value: check boxes and fields (drag, slider, input, color); in a popup only a combo's
    // choice and fields (menus and context menus run commands; modal dialogs ask before an action, which makes its
    // own step). Selectables in windows select (lists, trees), they do not edit.
    ImGuiWindow* top = window->RootWindow ? window->RootWindow : window;
    const bool popup = (top->Flags & (ImGuiWindowFlags_Popup | ImGuiWindowFlags_ChildMenu)) != 0;
    const bool combo = popup && startsWith(top->Name, "##Combo_");
    const bool modal = (top->Flags & ImGuiWindowFlags_Modal) != 0;
    bool value = popup ? (combo || inputable) && !modal : (checkable || inputable);
    if (top->Flags & ImGuiWindowFlags_ChildMenu || startsWith(top->Name, "##Menu_")) value = false;
    ImGuiContext& g = *GImGui;
    const bool disabled = (g.LastItemData.ItemFlags & ImGuiItemFlags_Disabled) != 0;

    ImGuiWindow* owner = ownerOf(window);
    if (!popup && ignore_ == 0 && !disabled && (checkable || inputable) && g.LastItemData.ID == id &&
        (g.LastItemData.StatusFlags & ImGuiItemStatusFlags_Visible)) {
        WindowInfo& w = info(owner);
        if (w.editables.size() < 256) {
            Editable e;
            e.id = id;
            e.label = label ? label : "";
            e.x0 = g.LastItemData.Rect.Min.x;
            e.y0 = g.LastItemData.Rect.Min.y;
            e.x1 = g.LastItemData.Rect.Max.x;
            e.y1 = g.LastItemData.Rect.Max.y;
            e.checkable = checkable;
            e.checked = (flags & ImGuiItemStatusFlags_Checked) != 0;
            e.inputable = inputable;
            w.editables.push_back(std::move(e));
        }
    }
    if (id == g.ActiveId && id != 0) {
        activeLabel = label ? ui::visibleLabel(label) : std::string();
        if (activeLabel.ends_with("...")) activeLabel.resize(activeLabel.size() - 3);
        // for endFrame(): the active widget's name, kind and scope
        if (active_.id != id) active_ = Tracked{id, undoStepName(label), window};
        active_.value = active_.value || value;
        active_.ignored = active_.ignored || ignore_ > 0;
    }
    if (!edited || !value || ignore_ > 0) return;
    if (id == active_.id) active_.reported = true;
    if (id == previous_.id) previous_.reported = true;
    valueEdited(window, undoStepName(label));
}

void UndoService::valueEdited(ImGuiWindow* window, const std::string& stepName) {
    WindowInfo& w = info(ownerOf(window));
    if (w.boundFrame >= frame_ - 1) {
        if (w.stack) w.stack->edited(stepName);
        return;  // bindNone(): nothing to follow
    }
    ++w.unboundEdits;
    if (!w.warned && warnings_) {
        w.warned = true;
#ifndef NDEBUG
        logWarn("undo: a widget ({}) changed a value in the window \"{}\", which has no undo stack (UndoService::bind) "
                "and does not say it edits nothing undo follows (bindNone, UndoService::Ignore). See docs: Extending the editor.",
                stepName, w.name);
#endif
    }
}

}  // namespace me::editor

namespace me::editor::ui {
// ui::propertyRow tells which property the next widget edits (its label is often hidden: "##value").
void undoRowLabel(const char* label) { rowLabel = label ? visibleLabel(label) : std::string(); }

const std::string& undoRowLabelNow() { return rowLabel; }
}  // namespace me::editor::ui
