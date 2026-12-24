// The start screen: the editor runs with no project open. Projects and engine versions are managed by Multi Engine
// Hub (a separate application, https://github.com/kaybenot/multi-engine-hub), which starts the editor with
// --project; this screen only opens or creates a project for an editor started on its own (e.g. a source build).
#include <algorithm>

#include "EditorApp.h"
#include "me/core/EngineVersion.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "LogBuffer.h"
#include "me/core/Log.h"

namespace me::editor {
namespace fs = std::filesystem;

void EditorApp::drawStartScreen() {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("###Start", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                          ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoDocking);
    undoService().bindNone();  // opening and creating projects
    const float margin = std::max(24.0f, vp->WorkSize.x * 0.08f);
    ImGui::SetCursorPos(ImVec2(margin, 28));
    ImGui::BeginGroup();
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.8f);
    ImGui::TextUnformatted("Multi Engine");
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::TextDisabled("%s", kEngineVersion);
    if (const EngineRelease* update = engineUpdateNews()) {
        ImGui::SameLine();
        if (ui::smallButton(trf("Engine {} available", update->version.toString()).c_str(), tr("A newer version of the engine: what changed and how to update.")))
            openModal(Modal::EngineUpdate);
    }
    ImGui::PushTextWrapPos(vp->WorkSize.x - margin);
    ImGui::TextUnformatted(tr("No project is open."));
    ui::hint(tr("Multi Engine Hub keeps the list of your projects, installs engine versions and opens every project with its own version. "
                "Open your projects from the hub."));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();

    if (ui::button(tr("Get Multi Engine Hub"), ui::Icon::None, nullptr, false, 220)) openUrl(kHubUrl);
    ImGui::SameLine();
    if (ui::button(tr("Open project..."), ui::Icon::None, nullptr, false, 180)) showOpenDialog(DialogKind::OpenProject);
    ImGui::SameLine();
    if (ui::button(tr("New project..."), ui::Icon::None, nullptr, false, 180)) openModal(Modal::NewProject);
    ImGui::Spacing();

    // the projects this editor opened last (the hub's list is the full one)
    if (!settings_.recentProjects.empty()) {
        ImGui::SeparatorText(tr("Recent projects"));
        for (const std::string& p : settings_.recentProjects) {
            std::error_code ec;
            const bool exists = fs::exists(pathFromUtf8(p), ec);
            ImGui::BeginDisabled(!exists);
            if (ImGui::Selectable(p.c_str())) openProject(pathFromUtf8(p));
            ImGui::EndDisabled();
        }
        ImGui::Spacing();
        if (ImGui::Checkbox(tr("Open the last project at start"), &settings_.openLastProject)) saveSettings();
    }

    // the latest problems (there is no console window here)
    std::vector<std::string> problems;
    LogBuffer::instance().forEach([&](const LogBuffer::Line& line) {
        if (line.level >= LogLevel::Warn) problems.push_back(line.text);
    });
    ImGui::Spacing();
    if (git_.busy()) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "git %s...", git_.currentLabel().c_str());
    for (size_t i = problems.size() > 3 ? problems.size() - 3 : 0; i < problems.size(); ++i)
        ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", problems[i].c_str());
    ImGui::EndGroup();
    ImGui::End();
}

}  // namespace me::editor
