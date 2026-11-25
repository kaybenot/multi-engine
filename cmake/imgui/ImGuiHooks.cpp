// Compiled into imgui.dll. Dear ImGui calls these "test engine" hooks (IMGUI_ENABLE_TEST_ENGINE) for every item
// it adds and for the status of every widget (edited, checked, ...). The editor uses them to notice that a widget
// changed a value, whichever code drew it (the editor, a package, C#): the undo of the window it is in follows
// (editor/include/me/editor/Undo.h). Nothing is done until the editor sets its functions here.
//
// A second pair, the observer, is set only while the editor records its UI for an AI assistant (the widget tree of
// editor_ui_tree, docs/design/agent-mode.md): one frame at a time, independent of undo. Our own code, not the Dear
// ImGui Test Engine library (which has a licence of its own).
#include "imgui.h"
#include "imgui_internal.h"

using MeImGuiItemAdd = void (*)(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* item);
using MeImGuiItemInfo = void (*)(ImGuiContext* ctx, ImGuiID id, const char* label, ImGuiItemStatusFlags flags);

namespace {
MeImGuiItemAdd s_itemAdd = nullptr;
MeImGuiItemInfo s_itemInfo = nullptr;
MeImGuiItemAdd s_observerAdd = nullptr;
MeImGuiItemInfo s_observerInfo = nullptr;
}  // namespace

// Sets the functions called for every item (null: none) and turns the hooks on in `ctx`.
IMGUI_API void meImGuiSetItemHooks(ImGuiContext* ctx, MeImGuiItemAdd add, MeImGuiItemInfo info) {
    s_itemAdd = add;
    s_itemInfo = info;
    if (ctx) ctx->TestEngineHookItems = add != nullptr || info != nullptr || s_observerAdd != nullptr || s_observerInfo != nullptr;
}

// The observer: called after the hooks above, for every item (null: none). Turns the hooks on in `ctx` while set.
IMGUI_API void meImGuiSetItemObserver(ImGuiContext* ctx, MeImGuiItemAdd add, MeImGuiItemInfo info) {
    s_observerAdd = add;
    s_observerInfo = info;
    if (ctx) ctx->TestEngineHookItems = add != nullptr || info != nullptr || s_itemAdd != nullptr || s_itemInfo != nullptr;
}

void ImGuiTestEngineHook_ItemAdd(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* item) {
    if (s_itemAdd) s_itemAdd(ctx, id, bb, item);
    if (s_observerAdd) s_observerAdd(ctx, id, bb, item);
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext* ctx, ImGuiID id, const char* label, ImGuiItemStatusFlags flags) {
    if (s_itemInfo) s_itemInfo(ctx, id, label, flags);
    if (s_observerInfo) s_observerInfo(ctx, id, label, flags);
}

void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}

const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return nullptr; }
