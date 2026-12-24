#include "ProjectLayoutPanel.h"

#include <algorithm>
#include <chrono>

#include <imgui.h>

#include "EditorHelpers.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"
#include "me/editor/Widgets.h"

namespace me::editor {

namespace fs = std::filesystem;

void ProjectLayoutPanel::check() {
    issues_ = checkProjectLayout(context_.editor.project());
    checkedAt_ = ImGui::GetTime();
}

void ProjectLayoutPanel::projectClosed() {
    if (running_.valid()) running_.wait();  // of this project: dropped
    running_ = {};
    issues_.clear();
}

size_t ProjectLayoutPanel::misplaced() {
    if (context_.project() && !running_.valid() && ImGui::GetTime() - checkedAt_ > 3.0) {
        checkedAt_ = ImGui::GetTime();
        running_ = std::async(std::launch::async, [project = context_.editor.project()] { return checkProjectLayout(project); });
    }
    if (running_.valid() && running_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) issues_ = running_.get();
    return static_cast<size_t>(std::count_if(issues_.begin(), issues_.end(), [](const LayoutIssue& i) { return i.error; }));
}

void ProjectLayoutPanel::draw() {
    const Project& project = context_.editor.project();
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 44, ImGui::GetFontSize() * 26), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Project Layout", "ProjectLayout").c_str(), &context_.editor.windowOpen("ProjectLayout"))) {
        ImGui::End();
        return;
    }
    undoService().bindNone();  // a check with buttons that fix what it finds
    using ui::Icon;
    ui::hint(tr("Assets/ holds content (scenes, prefabs, models, textures, materials, sounds), never C#. C# goes into Scripts/Shared (components, messages, events), Scripts/Server (server systems), Scripts/Client (client systems) or Scripts/Editor (editor extensions, never in the game). Packages keep the same areas in Packages/<id>/Scripts/."));
    if (ui::button(tr("Check again"), Icon::Refresh)) check();
    auto fix = [&](const LayoutIssue& issue) {
        std::error_code ec;
        if (fs::exists(issue.suggested, ec)) {
            logError("{}", trf("Cannot move {}: {} exists", projectRelativePath(project, issue.file), projectRelativePath(project, issue.suggested)));
            return;
        }
        fs::create_directories(issue.suggested.parent_path(), ec);
        if (inProjectContent(project, issue.file) && inProjectContent(project, issue.suggested)) {
            std::string error;
            if (!context_.editor.assets().move(issue.file, issue.suggested, &error)) logError("{}", error);
        } else {
            fs::rename(issue.file, issue.suggested, ec);  // into / out of Assets/: the .meta follows on the next refresh
            if (ec) logError("{}", trf("Cannot move {}: {}", projectRelativePath(project, issue.file), ec.message()));
            fs::remove(fs::path(issue.file).concat(".meta"), ec);
        }
        logInfo("{}", trf("Moved {} to {}", projectRelativePath(project, issue.file), projectRelativePath(project, issue.suggested)));
    };
    std::vector<LayoutIssue> toFix;
    if (issues_.empty()) ui::emptyState(tr("Everything is in its place"), nullptr, Icon::Check);
    else if (ImGui::BeginTable("issues", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                               ImVec2(0, -ImGui::GetFrameHeightWithSpacing()))) {
        ImGui::TableSetupColumn(tr("File"), ImGuiTableColumnFlags_WidthStretch, 0.35f);
        ImGui::TableSetupColumn(tr("Belongs in"), ImGuiTableColumnFlags_WidthStretch, 0.35f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 5);
        ImGui::TableHeadersRow();
        for (const LayoutIssue& issue : issues_) {
            ImGui::PushID(pathToUtf8(issue.file).c_str());
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ui::icon(issue.error ? Icon::Warning : Icon::Info, issue.error ? ui::color(ui::Role::Warn) : ui::accentColor(), ImGui::GetFontSize() * 0.9f);
            ImGui::SameLine();
            ImGui::TextUnformatted(projectRelativePath(project, issue.file).c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", issue.reason.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(projectRelativePath(project, issue.suggested).c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", issue.reason.c_str());
            ImGui::TableSetColumnIndex(2);
            if (ui::smallButton(tr("Move"))) toFix.push_back(issue);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    const size_t errors = std::count_if(issues_.begin(), issues_.end(), [](const LayoutIssue& i) { return i.error; });
    ImGui::BeginDisabled(errors == 0);
    if (ui::button(trf("Move the {} misplaced files", errors).c_str(), Icon::Check))
        for (const LayoutIssue& issue : issues_)
            if (issue.error) toFix.push_back(issue);
    ImGui::EndDisabled();
    ImGui::SameLine();
    const size_t tips = issues_.size() - errors;
    ImGui::BeginDisabled(tips == 0);
    if (ui::button(trf("Sort {} files of Assets/ into folders", tips).c_str(), Icon::Folder))
        for (const LayoutIssue& issue : issues_)
            if (!issue.error) toFix.push_back(issue);
    ImGui::EndDisabled();
    if (!toFix.empty()) {
        for (const LayoutIssue& issue : toFix) fix(issue);
        context_.editor.refreshAssets();
        check();
    }
    ImGui::End();
}

}  // namespace me::editor
