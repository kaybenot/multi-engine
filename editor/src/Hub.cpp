// Project hub: the start screen (no project open). Pick, create, add or clone a project.
#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>

#include "EditorApp.h"
#include "me/core/EngineVersion.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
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

// "Modified" walks the project's content, so it is read again only every half minute (the list itself every 3 s).
std::string lastChangeText(const Project& project) {
    struct Cached {
        double at = -1e9;
        std::string text;
    };
    static std::map<std::string, Cached> cache;
    const double now = ImGui::GetTime();
    Cached& c = cache[pathToUtf8(project.file())];
    if (now - c.at > 30.0) {
        c.text = formatFileTime(projectLastChange(project.file()));
        c.at = now;
    }
    return c.text;
}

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
            e.modified = lastChangeText(project);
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
    undoService().bindNone();  // picking, creating and cloning projects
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

    if (ui::button(tr("New project..."), ui::Icon::None, nullptr, false, 180)) openModal(Modal::NewProject);
    ImGui::SameLine();
    if (ui::button(tr("Add existing project..."), ui::Icon::None, nullptr, false, 200)) showOpenDialog(DialogKind::OpenProject);
    ImGui::SameLine();
    if (ui::button(tr("Clone from git..."), ui::Icon::None, nullptr, false, 180)) openModal(Modal::CloneProject);
    ImGui::SameLine();
    if (ui::button(tr("Tutorials"), ui::Icon::None, nullptr, false, 140)) openDocumentation("tutorials/start.html");
    ImGui::SetItemTooltip("%s", tr("New to the engine? A small multiplayer game, step by step (opens the documentation)."));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##filter", tr("search"), hubFilter_, sizeof(hubFilter_));
    ImGui::Spacing();

    const float listWidth = vp->WorkSize.x - margin * 2;
    const float listHeight = vp->WorkSize.y - ImGui::GetCursorPosY() - 150;
    std::string removePath;
    bool openDelete = false;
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
            // a missing project stays clickable (only dimmed): a disabled item gets no context menu
            if (!e.exists) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            // AllowOverlap: the "Remove from list" button drawn over the row gets its own clicks
            if (ImGui::Selectable(e.name.c_str(), false,
                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_AllowOverlap,
                                  ImVec2(0, ImGui::GetTextLineHeight() * 2.0f)) &&
                e.exists)
                openProject(pathFromUtf8(e.path));
            if (!e.exists) ImGui::PopStyleColor();
            if (ImGui::BeginPopupContextItem("ctx")) {
                if (ImGui::MenuItem(tr("Open"), nullptr, false, e.exists)) openProject(pathFromUtf8(e.path));
                if (ImGui::MenuItem(tr("Show in Explorer"), nullptr, false, e.exists)) revealInFileManager(pathFromUtf8(e.path));
                ImGui::Separator();
                if (ImGui::MenuItem(tr("Remove from list"))) removePath = e.path;
                if (ImGui::MenuItem(tr("Delete project with files..."), nullptr, false, e.exists)) {
                    hubDeletePath_ = e.path;
                    hubDeleteName_ = e.name;
                    hubDeleteConfirm_[0] = 0;
                    openDelete = true;
                }
                ImGui::EndPopup();
            }
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", e.path.c_str());
            if (!e.exists) {
                ImGui::SameLine();
                ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", tr("(missing)"));
                ImGui::SameLine();
                if (ui::smallButton(tr("Remove from list"))) removePath = e.path;
            }
            ImGui::PopID();
            ImGui::TableNextColumn();
            if (e.git) ImGui::TextColored(ui::colorVec(ui::Role::Good), "git");
            else ImGui::TextDisabled("-");
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", e.modified.c_str());
            if (e.exists && !e.engineVersion.empty() && e.engineVersion != kEngineVersion) {
                ImGui::SameLine();
                ImGui::TextColored(ui::colorVec(ui::Role::Warn), "v%s", e.engineVersion.c_str());
            }
        }
        ImGui::EndTable();
    }
    if (entries.empty()) ui::hint(tr("No projects yet: create one, add an existing folder or clone a repository."));
    if (!removePath.empty()) {
        settings_.removeRecent(removePath);
        saveSettings();
    }
    drawDeleteProjectDialog(openDelete);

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
    if (git_.busy()) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "git %s...", git_.currentLabel().c_str());
    for (size_t i = problems.size() > 3 ? problems.size() - 3 : 0; i < problems.size(); ++i)
        ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", problems[i].c_str());
    ImGui::EndGroup();
    ImGui::End();
}

// "Delete project with files": the whole folder goes to the recycle bin (on Linux / macOS it is
// removed for good). The name has to be typed to confirm.
void EditorApp::drawDeleteProjectDialog(bool open) {
    const char* id = "###mDeleteProject";
    if (open) ImGui::OpenPopup(id);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal((std::string(tr("Delete project")) + " " + id).c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;
    const fs::path folder = pathFromUtf8(hubDeletePath_);
    ImGui::TextUnformatted(trf("Delete the project \"{}\" with all its files?", hubDeleteName_).c_str());
    ImGui::TextDisabled("%s", hubDeletePath_.c_str());
#ifdef _WIN32
    ImGui::TextDisabled("%s", tr("The whole folder will be moved to the recycle bin."));
#else
    ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", tr("The whole folder will be deleted for good."));
#endif
    // never the engine itself (a project inside the engine folder is fine, the other way round not)
    std::error_code ec;
    const fs::path absFolder = fs::weakly_canonical(folder, ec);
    const fs::path absEngine = fs::weakly_canonical(options_.engineDir, ec);
    const auto rel = absEngine.lexically_relative(absFolder);
    const bool holdsEngine = !absFolder.empty() && !rel.empty() && *rel.begin() != "..";
    if (holdsEngine) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", tr("The engine is inside this folder: it cannot be deleted from here."));

    ImGui::Spacing();
    ImGui::TextUnformatted(tr("Type the project name to confirm:"));
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(320);
    const bool enter = ImGui::InputText("##confirm", hubDeleteConfirm_, sizeof(hubDeleteConfirm_), ImGuiInputTextFlags_EnterReturnsTrue);
    const bool valid = !holdsEngine && !hubDeleteName_.empty() && hubDeleteName_ == hubDeleteConfirm_;
    ImGui::BeginDisabled(!valid);
    ImGui::PushStyleColor(ImGuiCol_Button, ui::hueFill(ui::Hue::Red));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::color(ui::Role::Bad, 0.85f));
    ImGui::PushStyleColor(ImGuiCol_Text, ui::color(ui::Role::OnFill));
    if (ui::button(tr("Delete"), ui::Icon::None, nullptr, false, 120) || (enter && valid)) {
        Project project;
        std::string error;
        if (!Project::load(folder, project)) {
            logError("{}", trf("Not deleted: {} is not a Multi Engine project (no .meproject).", hubDeletePath_));
        } else if (moveToTrash(folder, &error)) {
            logInfo("{}", trf("Project deleted: {}", hubDeletePath_));
            settings_.removeRecent(hubDeletePath_);
            saveSettings();
        } else {
            logError("{}", trf("Cannot delete the project: {}", error));
        }
        ImGui::CloseCurrentPopup();
    }
    ImGui::PopStyleColor(3);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ui::button(tr("Cancel"), ui::Icon::None, nullptr, false, 120) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

}  // namespace me::editor
