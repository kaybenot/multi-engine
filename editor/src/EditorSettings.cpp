#include "EditorSettings.h"

#include <algorithm>

#include "me/assets/Scene.h"
#include "me/editor/Platform.h"

namespace me::editor {

bool EditorSettings::load(const std::filesystem::path& file) {
    nlohmann::json j;
    if (!scene::readJson(file, j) || !j.is_object()) return false;
    language = j.value("language", language);
    scriptEditor = j.value("scriptEditor", scriptEditor);
    builtinCodeEditor = j.value("builtinCodeEditor", builtinCodeEditor);
    autoBuildScripts = j.value("autoBuildScripts", autoBuildScripts);
    showServerMarkers = j.value("showServerMarkers", showServerMarkers);
    showEntityIcons = j.value("showEntityIcons", showEntityIcons);
    compatPreview = j.value("compatPreview", compatPreview);
    openLastProject = j.value("openLastProject", openLastProject);
    runClients = j.value("runClients", runClients);
    runClientGraphics.clear();
    if (auto it = j.find("runClientGraphics"); it != j.end() && it->is_array())
        for (const auto& g : *it) runClientGraphics.push_back(g.is_string() ? g.get<std::string>() : std::string());
    autosaveSeconds = j.value("autosaveSeconds", autosaveSeconds);
    theme = j.value("theme", theme);
    sortImportedFiles = j.value("sortImportedFiles", sortImportedFiles);
    recentProjects.clear();
    if (auto it = j.find("recentProjects"); it != j.end() && it->is_array())
        for (const auto& p : *it)
            if (p.is_string()) recentProjects.push_back(p.get<std::string>());
    windows.clear();
    if (auto it = j.find("windows"); it != j.end() && it->is_object())
        for (const auto& [id, open] : it->items())
            if (open.is_boolean()) windows[id] = open.get<bool>();
    if (auto it = j.find("modules"); it != j.end() && it->is_object()) modules = *it;
    return true;
}

void EditorSettings::save(const std::filesystem::path& file) const {
    nlohmann::json j;
    j["language"] = language;
    j["scriptEditor"] = scriptEditor;
    j["builtinCodeEditor"] = builtinCodeEditor;
    j["autoBuildScripts"] = autoBuildScripts;
    j["showServerMarkers"] = showServerMarkers;
    j["showEntityIcons"] = showEntityIcons;
    j["compatPreview"] = compatPreview;
    j["openLastProject"] = openLastProject;
    j["runClients"] = runClients;
    j["runClientGraphics"] = runClientGraphics;
    j["autosaveSeconds"] = autosaveSeconds;
    j["theme"] = theme;
    j["sortImportedFiles"] = sortImportedFiles;
    j["recentProjects"] = recentProjects;
    j["windows"] = windows;
    j["modules"] = modules;
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    scene::writeJson(file, j);
}

void EditorSettings::addRecent(const std::filesystem::path& projectFolder) {
    std::error_code ec;
    std::string path = pathToUtf8(std::filesystem::weakly_canonical(projectFolder, ec).make_preferred());
    if (path.empty()) path = pathToUtf8(projectFolder);
    recentProjects.erase(std::remove(recentProjects.begin(), recentProjects.end(), path), recentProjects.end());
    recentProjects.insert(recentProjects.begin(), path);
    if (recentProjects.size() > 10) recentProjects.resize(10);
}

void EditorSettings::removeRecent(const std::string& projectFolder) {
    recentProjects.erase(std::remove(recentProjects.begin(), recentProjects.end(), projectFolder), recentProjects.end());
}

bool EditorSettings::windowOpen(const std::string& id, bool byDefault) const {
    auto it = windows.find(id);
    return it == windows.end() ? byDefault : it->second;
}

}  // namespace me::editor
