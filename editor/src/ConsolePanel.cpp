#include "ConsolePanel.h"

#include <regex>
#include <string>

#include <imgui.h>

#include "LogBuffer.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"

namespace me::editor {

void ConsolePanel::draw() {
    if (!ImGui::Begin(windowTitle("Console", "Console").c_str())) {
        ImGui::End();
        return;
    }
    undoService().bindNone();  // the log and its filters
    if (ui::button(tr("Clear"))) LogBuffer::instance().clear();
    ImGui::SameLine();
    ImGui::Checkbox(tr("Auto-scroll"), &autoScroll_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    const char* levels[] = {"debug", "info", "warn", "error"};
    ImGui::Combo("##level", &minLevel_, levels, 4);
    ImGui::SameLine();
    bool debug = logLevel() == LogLevel::Debug;
    if (ImGui::Checkbox(tr("collect debug"), &debug)) setLogLevel(debug ? LogLevel::Debug : LogLevel::Info);

    // "path\File.cs(12,5): error CS1002: ..." -> double-click opens the file at that line
    static const std::regex location(R"(^\s*(.+?\.cs)\((\d+),(\d+)\))");
    const bool canOpen = context_.project && context_.project() && context_.openScript;
    if (ImGui::BeginChild("log", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar)) {
        int index = 0;
        std::string openFile, copyText;  // acted on after forEach (it holds the log lock)
        int openLine = 0, openColumn = 0;
        LogBuffer::instance().forEach([&](const LogBuffer::Line& line) {
            ++index;
            if (static_cast<int>(line.level) < minLevel_) return;
            ImVec4 color = line.level == LogLevel::Error  ? ui::colorVec(ui::Role::Bad)
                           : line.level == LogLevel::Warn ? ui::colorVec(ui::Role::Warn)
                           : line.level == LogLevel::Debug ? ui::colorVec(ui::Role::TextDim)
                                                           : ui::colorVec(ui::Role::Text);
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            ImGui::PushID(index);
            ImGui::Selectable(line.text.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick);
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && canOpen) {
                std::smatch m;
                if (std::regex_search(line.text, m, location)) {
                    openFile = m[1].str();
                    openLine = std::stoi(m[2].str());
                    openColumn = std::stoi(m[3].str());
                }
            }
            if (ImGui::BeginPopupContextItem()) {
                if (ImGui::MenuItem(tr("Copy"))) copyText = line.text;
                ImGui::EndPopup();
            }
            ImGui::PopID();
            ImGui::PopStyleColor();
        });
        if (autoScroll_ && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 20) ImGui::SetScrollHereY(1.0f);
        if (!copyText.empty()) ImGui::SetClipboardText(copyText.c_str());
        if (!openFile.empty()) context_.openScript(pathFromUtf8(openFile), openLine, openColumn);
    }
    ImGui::EndChild();
    ImGui::End();
}

}  // namespace me::editor
