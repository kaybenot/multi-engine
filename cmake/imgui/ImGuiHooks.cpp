// Compiled into imgui.dll. Dear ImGui calls these "test engine" hooks (IMGUI_ENABLE_TEST_ENGINE) for every item
// it adds and for the status of every widget (edited, checked, ...). The editor uses them to notice that a widget
// changed a value, whichever code drew it (the editor, a package, C#): the undo of the window it is in follows
// (editor/include/me/editor/Undo.h). Nothing is done until the editor sets its functions here.
#include "imgui.h"
#include "imgui_internal.h"

using MeImGuiItemAdd = void (*)(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* item);
using MeImGuiItemInfo = void (*)(ImGuiContext* ctx, ImGuiID id, const char* label, ImGuiItemStatusFlags flags);

namespace {
MeImGuiItemAdd s_itemAdd = nullptr;
MeImGuiItemInfo s_itemInfo = nullptr;
}  // namespace

// Sets the functions called for every item (null: none) and turns the hooks on in `ctx`.
IMGUI_API void meImGuiSetItemHooks(ImGuiContext* ctx, MeImGuiItemAdd add, MeImGuiItemInfo info) {
    s_itemAdd = add;
    s_itemInfo = info;
    if (ctx) ctx->TestEngineHookItems = add != nullptr || info != nullptr;
}

void ImGuiTestEngineHook_ItemAdd(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* item) {
    if (s_itemAdd) s_itemAdd(ctx, id, bb, item);
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext* ctx, ImGuiID id, const char* label, ImGuiItemStatusFlags flags) {
    if (s_itemInfo) s_itemInfo(ctx, id, label, flags);
}

void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}

const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return nullptr; }
