#include "HistoryPanel.h"

#include <imgui.h>

#include "me/editor/EditorUi.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"

namespace me::editor {

void HistoryPanel::draw() {
    ImGui::SetNextWindowSize(ImVec2(320, 420), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("History", "UndoHistory").c_str(), &context_.editor.windowOpen("UndoHistory"))) {
        ImGui::End();
        return;
    }
    undoService().passFocus();  // shows the steps of the window focused before; Ctrl+Z goes there
    UndoStack* stack = undoService().current();
    if (!stack) {
        ui::emptyState(tr("Nothing to undo"), nullptr, ui::Icon::Info);
        ImGui::End();
        return;
    }
    ImGui::TextDisabled("%s", stack->title().c_str());
    ImGui::Separator();
    const size_t undos = stack->undoCount(), redos = stack->redoCount();
    int jump = 0;  // < 0: undo that many steps, > 0: redo
    if (ImGui::BeginChild("steps")) {
        if (ImGui::Selectable(tr("(start)"), undos == 0)) jump = -static_cast<int>(undos);
        for (size_t k = undos; k-- > 0;) {  // the oldest first
            ImGui::PushID(static_cast<int>(k));
            if (ImGui::Selectable(stack->undoName(k).c_str(), k == 0)) jump = -static_cast<int>(k);
            ImGui::PopID();
        }
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        for (size_t i = 0; i < redos; ++i) {
            ImGui::PushID(static_cast<int>(100000 + i));
            if (ImGui::Selectable(stack->redoName(i).c_str(), false)) jump = static_cast<int>(i) + 1;
            ImGui::PopID();
        }
        ImGui::PopStyleColor();
        if (undos == 0 && redos == 0) ImGui::TextDisabled("%s", tr("No steps yet."));
    }
    ImGui::EndChild();
    for (; jump < 0; ++jump)
        if (!stack->undo()) break;
    for (; jump > 0; --jump)
        if (!stack->redo()) break;
    ImGui::End();
}

}  // namespace me::editor
