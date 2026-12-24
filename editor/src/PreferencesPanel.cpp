#include "PreferencesPanel.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <format>
#include <iterator>

#include <imgui.h>

#include "AiAssistantsPanel.h"
#include "EditorOptions.h"
#include "code/CodeEditor.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/render/SceneRenderer.h"

namespace me::editor {

namespace fs = std::filesystem;
using nlohmann::json;

fs::path PreferencesPanel::themesFolder() const { return context_.options.userDir / "Themes"; }

json PreferencesPanel::state() {
    EditorSettings& settings = context_.settings;
    json j;
    j["language"] = settings.language;
    j["scriptEditor"] = settings.scriptEditor;
    j["builtinCodeEditor"] = settings.builtinCodeEditor;
    j["autoBuildScripts"] = settings.autoBuildScripts;
    j["showServerMarkers"] = settings.showServerMarkers;
    j["showEntityIcons"] = settings.showEntityIcons;
    j["openLastProject"] = settings.openLastProject;
    j["checkEngineUpdates"] = settings.checkEngineUpdates;
    j["autosaveSeconds"] = settings.autosaveSeconds;
    j["compatPreview"] = settings.compatPreview;
    j["sortImportedFiles"] = settings.sortImportedFiles;
    j["codeEditor"] = settings.modules.is_object() ? settings.modules.value("codeEditor", json()) : json();
    j["mcp"] = mcpSettings(settings);
    j["theme"] = settings.theme;
    j["interfaceFont"] = settings.interfaceFont.toJson();
    j["codeFont"] = settings.codeFont.toJson();
    j["themeDraft"] = ui::themeToJson(themeDraft_);
    j["themeEdited"] = themeEdited_;
    return j;
}

void PreferencesPanel::restore(const json& j) {
    EditorSettings& settings = context_.settings;
    if (j.value("language", settings.language) != settings.language) {
        settings.language = j.value("language", settings.language);
        setLanguage(settings.language);
    }
    settings.scriptEditor = j.value("scriptEditor", settings.scriptEditor);
    settings.builtinCodeEditor = j.value("builtinCodeEditor", settings.builtinCodeEditor);
    settings.autoBuildScripts = j.value("autoBuildScripts", settings.autoBuildScripts);
    settings.showServerMarkers = j.value("showServerMarkers", settings.showServerMarkers);
    settings.showEntityIcons = j.value("showEntityIcons", settings.showEntityIcons);
    settings.openLastProject = j.value("openLastProject", settings.openLastProject);
    settings.checkEngineUpdates = j.value("checkEngineUpdates", settings.checkEngineUpdates);
    settings.autosaveSeconds = j.value("autosaveSeconds", settings.autosaveSeconds);
    settings.compatPreview = j.value("compatPreview", settings.compatPreview);
    settings.sortImportedFiles = j.value("sortImportedFiles", settings.sortImportedFiles);
    if (const json& code = j["codeEditor"]; code.is_object() && code != settings.modules.value("codeEditor", json())) {
        settings.modules["codeEditor"] = code;
        codeEditor_.applySettings(code);
    }
    if (const json& mcp = j["mcp"]; mcp.is_object() && mcp != mcpSettings(settings)) {
        const json before = mcpSettings(settings);
        mcpSettings(settings) = mcp;
        // the server restarts only when what it listens on changed (assistants stay connected otherwise)
        host_.mcpChanged(before.value("enabled", true) != mcp.value("enabled", true) || before.value("port", 0) != mcp.value("port", 0));
    }
    settings.theme = j.value("theme", settings.theme);
    settings.interfaceFont = FontChoice::fromJson(j.value("interfaceFont", json()));  // applied by applyFonts()
    settings.codeFont = FontChoice::fromJson(j.value("codeFont", json()));
    if (j.contains("themeDraft")) ui::themeFromJson(j["themeDraft"], themeDraft_);
    themeEdited_ = j.value("themeEdited", false);
    ui::applyTheme(themeDraft_, dpiScale_);
    context_.editor.saveEditorSettings();
}

void PreferencesPanel::draw() {
    EditorSettings& settings = context_.settings;
    ImGui::SetNextWindowSize(ImVec2(620, 680), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Preferences", "Preferences").c_str(), &context_.editor.windowOpen("Preferences"), ImGuiWindowFlags_NoDocking)) {
        ImGui::End();
        return;
    }
    undoService().bind(undo_);
    const rhi::Caps& caps = context_.editor.renderer().device().caps();
    bool changed = false;

    drawAppearance();

    ImGui::SeparatorText(tr("Language"));
    const auto& langs = languages();
    const LanguageInfo* current = &langs.front();
    for (const LanguageInfo& l : langs)
        if (l.code == language()) current = &l;
    if (ImGui::BeginCombo(tr("Language"), current->name.c_str())) {
        for (const LanguageInfo& l : langs) {
            std::string label = l.code == "en" ? l.name : std::format("{} ({})", l.name, l.englishName);
            if (ImGui::Selectable(label.c_str(), l.code == language())) {
                setLanguage(l.code);
                settings.language = l.code;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    // Adding a language: write a file with every text of the editor (translations kept).
    if (ImGui::TreeNode(tr("Add or complete a translation"))) {
        ImGui::TextWrapped("%s", tr("Creates <code>.json with every text in editor/locales and, for each package, in packages/<id>/locales. Fill in the empty values, then restart the editor (or switch the language)."));
        static char code[16] = {};
        static char name[64] = {};
        ImGui::SetNextItemWidth(80);
        ImGui::InputTextWithHint(tr("Code"), "de", code, sizeof(code));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(200);
        ImGui::InputTextWithHint(tr("Name"), "Deutsch", name, sizeof(name));
        ImGui::BeginDisabled(code[0] == 0);
        if (ui::button(tr("Create / update file"))) {
            // every domain to its own file: the editor's sources, then each package's editor sources
            std::vector<std::pair<fs::path, fs::path>> domains = {{context_.options.engineDir / "editor", context_.options.engineDir / "editor" / "locales"}};
            std::error_code ec;
            for (const auto& entry : fs::directory_iterator(context_.options.engineDir / "packages", ec))
                if (fs::is_directory(entry.path() / "editor", ec)) domains.push_back({entry.path() / "editor", entry.path() / "locales"});
            std::string lower = code;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            size_t total = 0, missing = 0;
            for (const auto& [sources, locales] : domains) {
                std::vector<std::string> keys = collectSourceStrings({sources});
                if (keys.empty()) continue;
                std::string error;
                missing += writeLanguageTemplate(locales, lower, name[0] ? name : lower, name[0] ? name : lower, keys, &error);
                total += keys.size();
                if (!error.empty()) logError("{}", error);
            }
            logInfo("{}", trf("Translation files written: {} texts, {} still to translate.", total, missing));
            revealInFileManager(context_.options.engineDir / "editor" / "locales" / (lower + ".json"));
        }
        ImGui::EndDisabled();
        ImGui::TreePop();
    }

    ImGui::SeparatorText(tr("Projects"));
    changed |= ImGui::Checkbox(tr("Open the last project at start"), &settings.openLastProject);
    changed |= ImGui::Checkbox(tr("Sort files dropped on Assets/ into folders by kind"), &settings.sortImportedFiles);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A model goes to Assets/Models, a texture to Assets/Textures, ... (dropping on a subfolder keeps it there)."));
    ImGui::SetNextItemWidth(120);
    changed |= ui::sliderInt(tr("Recovery copy of unsaved changes"), &settings.autosaveSeconds, 0, 600, settings.autosaveSeconds ? "%d s" : tr("off"), 0, 86400);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Copies of the scene and of the files open in other windows (graphs, animations, sounds, UI) are written to Library/Recovery while they have unsaved changes.\nAfter a crash the editor offers to restore them."));

    ImGui::SeparatorText(tr("Engine updates"));
    changed |= ImGui::Checkbox(tr("Look for a new engine version at start"), &settings.checkEngineUpdates);
    ui::hint(tr("Asks GitHub for the list of releases and shows a note in the menu bar when there is a newer one. Nothing is installed by itself."));

    ImGui::SeparatorText(tr("Scripts"));
    changed |= ImGui::Checkbox(tr("Open scripts in the built-in code editor"), &settings.builtinCodeEditor);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Window > General > Code Editor (Ctrl+2). Off: scripts open in the external editor below."));
    bool server = codeEditor_.serverEnabled();
    if (ImGui::Checkbox(tr("C# completion and live errors (language server)"), &server)) {
        codeEditor_.setServerEnabled(server);
        settings.modules["codeEditor"] = codeEditor_.settings();
        changed = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", codeEditor_.serverStatus().c_str());
    const char* presets[] = {"code", "cursor", "rider", ""};
    const char* presetNames[] = {"Visual Studio Code", "Cursor", "JetBrains Rider", tr("System default app")};
    int preset = -1;
    for (int i = 0; i < 4; ++i)
        if (settings.scriptEditor == presets[i]) preset = i;
    if (ImGui::BeginCombo(tr("External code editor"), preset >= 0 ? presetNames[preset] : settings.scriptEditor.c_str())) {
        for (int i = 0; i < 4; ++i)
            if (ImGui::Selectable(presetNames[i], preset == i)) {
                settings.scriptEditor = presets[i];
                changed = true;
            }
        ImGui::EndCombo();
    }
    char command[256];
    std::strncpy(command, settings.scriptEditor.c_str(), sizeof(command) - 1);
    command[sizeof(command) - 1] = 0;
    if (ImGui::InputText(tr("Command"), command, sizeof(command))) {
        settings.scriptEditor = command;
        changed = true;
    }
    ui::hint(tr("Opened as: <command> <project folder> -g <file>:<line>"));
    changed |= ImGui::Checkbox(tr("Build scripts automatically when they change"), &settings.autoBuildScripts);

    ImGui::SeparatorText(tr("Scene view"));
    changed |= ImGui::Checkbox(tr("Show server-only markers"), &settings.showServerMarkers);
    changed |= ImGui::Checkbox(tr("Show entity icons"), &settings.showEntityIcons);
    ui::hint(tr("Entities that nothing renders (no Model: sounds, effects, volumes, empty entities) are an icon in the Scene view, clickable like lights."));
    ui::hint(tr("More options: the Gizmos menu in the scene view."));

    ImGui::SeparatorText(tr("Graphics"));
    {
        ImGui::TextUnformatted(trf("Drawing with: {}, tier {}", caps.apiVersion, rhi::tierName(caps.tier)).c_str());
        ui::hint(caps.tierReason.c_str());
    }
    changed |= ImGui::Checkbox(tr("Compat tier preview"), &settings.compatPreview);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("The editor draws the scene and the game view the way devices of the Compat tier do (Vulkan 1.1, WebGPU):\n"
                                   "simpler clouds, water and fog, no ambient occlusion or screen-space reflections, at most 2 shadow cascades."));
    if ((caps.tier == rhi::Tier::Compat) != settings.compatPreview) ui::hint(tr("Takes effect after the editor restarts."));
    // the packages' own preferences (each under its heading)
    context_.forEachPackage("drawPreferences", [](EditorPackage& m) { m.drawPreferences(); });
    if (changed) context_.editor.saveEditorSettings();
    ImGui::End();
}

}  // namespace me::editor
