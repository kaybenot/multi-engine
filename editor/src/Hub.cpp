// Project hub: the start screen (no project open). Pick, create, add or clone a project.
#include <algorithm>
#include <chrono>
#include <cstring>

#include "EditorApp.h"
#include "me/editor/EditorUi.h"
#include "LogBuffer.h"
#include "me/core/Log.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

struct HubEntry {
    std::string path;
    std::string name;
    bool exists = false;
    bool git = false;
    std::string engineVersion;
    std::string modified;
};

std::vector<HubEntry> scanProjects(const std::vector<std::string>& paths) {
    std::vector<HubEntry> out;
    for (const auto& p : paths) {
        HubEntry e;
        e.path = p;
        fs::path folder = pathFromUtf8(p);
        Project project;
        std::error_code ec;
        e.exists = Project::load(folder, project);
        e.name = e.exists ? project.name : pathToUtf8(folder.filename());
        e.engineVersion = project.engineVersion;
        e.git = fs::exists(folder / ".git", ec);
        if (e.exists) {
            e.modified = formatFileTime(fs::last_write_time(project.file(), ec));
        }
        out.push_back(std::move(e));
    }
    return out;
}

}  // namespace

void EditorApp::drawHub() {
    static std::vector<HubEntry> entries;
    static std::vector<std::string> scannedFor;
    static double scannedAt = -100;
    if (scannedFor != settings_.recentProjects || ImGui::GetTime() - scannedAt > 3.0) {
        entries = scanProjects(settings_.recentProjects);
        scannedFor = settings_.recentProjects;
        scannedAt = ImGui::GetTime();
    }

    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("###Hub", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoDocking);
    const float margin = std::max(24.0f, vp->WorkSize.x * 0.08f);
    ImGui::SetCursorPos(ImVec2(margin, 28));
    ImGui::BeginGroup();
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.8f);
    ImGui::TextUnformatted("Multi Engine");
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::TextDisabled("%s", kEngineVersion);
    ui::hint(tr("Choose the game project to work on. The engine and every project are separate folders (and git repositories)."));
    ImGui::Spacing();

    if (ImGui::Button(tr("New project..."), ImVec2(180, 0))) openModal(Modal::NewProject);
    ImGui::SameLine();
    if (ImGui::Button(tr("Add existing project..."), ImVec2(200, 0))) showOpenDialog(DialogKind::OpenProject);
    ImGui::SameLine();
    if (ImGui::Button(tr("Clone from git..."), ImVec2(180, 0))) openModal(Modal::CloneProject);
    ImGui::SameLine();
    if (ImGui::Button(tr("Tutorials"), ImVec2(140, 0))) openDocumentation("tutorials/start.html");
    ImGui::SetItemTooltip("%s", tr("New to the engine? A small multiplayer game, step by step (opens the documentation)."));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##filter", tr("search"), hubFilter_, sizeof(hubFilter_));
    ImGui::Spacing();

    const float listWidth = vp->WorkSize.x - margin * 2;
    const float listHeight = vp->WorkSize.y - ImGui::GetCursorPosY() - 150;
    std::string removePath;
    if (ImGui::BeginTable("projects", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY | ImGuiTableFlags_PadOuterX,
                          ImVec2(listWidth, std::max(160.0f, listHeight)))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(tr("Project"), ImGuiTableColumnFlags_WidthStretch, 0.25f);
        ImGui::TableSetupColumn(tr("Folder"), ImGuiTableColumnFlags_WidthStretch, 0.5f);
        ImGui::TableSetupColumn(tr("Version control"), ImGuiTableColumnFlags_WidthStretch, 0.1f);
        ImGui::TableSetupColumn(tr("Modified"), ImGuiTableColumnFlags_WidthStretch, 0.15f);
        ImGui::TableHeadersRow();
        std::string filter = hubFilter_;
        std::transform(filter.begin(), filter.end(), filter.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        for (const HubEntry& e : entries) {
            std::string hay = e.name + " " + e.path;
            std::transform(hay.begin(), hay.end(), hay.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (!filter.empty() && hay.find(filter) == std::string::npos) continue;
            ImGui::TableNextRow(ImGuiTableRowFlags_None, ImGui::GetTextLineHeight() * 2.2f);
            ImGui::TableNextColumn();
            ImGui::PushID(e.path.c_str());
            if (!e.exists) ImGui::BeginDisabled();
            if (ImGui::Selectable(e.name.c_str(), false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick,
                                  ImVec2(0, ImGui::GetTextLineHeight() * 2.0f)) &&
                e.exists)
                openProject(pathFromUtf8(e.path));
            if (!e.exists) ImGui::EndDisabled();
            if (ImGui::BeginPopupContextItem("ctx")) {
                if (ImGui::MenuItem(tr("Open"), nullptr, false, e.exists)) openProject(pathFromUtf8(e.path));
                if (ImGui::MenuItem(tr("Show in Explorer"), nullptr, false, e.exists)) revealInFileManager(pathFromUtf8(e.path));
                if (ImGui::MenuItem(tr("Remove from list"))) removePath = e.path;
                ImGui::EndPopup();
            }
            ImGui::PopID();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", e.path.c_str());
            if (!e.exists) {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", tr("(missing)"));
            }
            ImGui::TableNextColumn();
            if (e.git) ImGui::TextColored(ImVec4(0.45f, 0.9f, 0.45f, 1), "git");
            else ImGui::TextDisabled("-");
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", e.modified.c_str());
            if (e.exists && !e.engineVersion.empty() && e.engineVersion != kEngineVersion) {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "v%s", e.engineVersion.c_str());
            }
        }
        ImGui::EndTable();
    }
    if (entries.empty()) ui::hint(tr("No projects yet: create one, add an existing folder or clone a repository."));
    if (!removePath.empty()) {
        settings_.removeRecent(removePath);
        saveSettings();
    }

    // footer: options + the latest problems (there is no console window here)
    ImGui::Spacing();
    if (ImGui::Checkbox(tr("Open the last project at start"), &settings_.openLastProject)) saveSettings();
    ImGui::SameLine(0, 30);
    // language (also in Edit > Preferences); the label is in the current language
    ImGui::TextUnformatted(tr("Language"));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160);
    const LanguageInfo* current = &languages().front();
    for (const LanguageInfo& l : languages())
        if (l.code == language()) current = &l;
    if (ImGui::BeginCombo("##language", current->name.c_str())) {
        for (const LanguageInfo& l : languages())
            if (ImGui::Selectable(l.name.c_str(), l.code == language())) {
                setLanguage(l.code);
                settings_.language = l.code;
                saveSettings();
            }
        ImGui::EndCombo();
    }
    std::vector<std::string> problems;
    LogBuffer::instance().forEach([&](const LogBuffer::Line& line) {
        if (line.level >= LogLevel::Warn) problems.push_back(line.text);
    });
    if (git_.busy()) ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "git %s...", git_.currentLabel().c_str());
    for (size_t i = problems.size() > 3 ? problems.size() - 3 : 0; i < problems.size(); ++i)
        ImGui::TextColored(ImVec4(1, 0.6f, 0.45f, 1), "%s", problems[i].c_str());
    ImGui::EndGroup();
    ImGui::End();
}

}  // namespace me::editor
