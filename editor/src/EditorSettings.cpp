#include "EditorSettings.h"

#include <algorithm>

#include <SDL3/SDL_locale.h>
#include <nlohmann/json.hpp>

#include "Platform.h"
#include "me/assets/Scene.h"

namespace me::editor {

bool EditorSettings::load(const std::filesystem::path& file) {
    nlohmann::json j;
    if (!scene::readJson(file, j) || !j.is_object()) return false;
    language = languageFromCode(j.value("language", std::string(languageCode(language))));
    scriptEditor = j.value("scriptEditor", scriptEditor);
    autoBuildScripts = j.value("autoBuildScripts", autoBuildScripts);
    showServerMarkers = j.value("showServerMarkers", showServerMarkers);
    showColliders = j.value("showColliders", showColliders);
    openLastProject = j.value("openLastProject", openLastProject);
    runClients = j.value("runClients", runClients);
    recentProjects.clear();
    if (auto it = j.find("recentProjects"); it != j.end() && it->is_array())
        for (const auto& p : *it)
            if (p.is_string()) recentProjects.push_back(p.get<std::string>());
    return true;
}

void EditorSettings::save(const std::filesystem::path& file) const {
    nlohmann::json j;
    j["language"] = languageCode(language);
    j["scriptEditor"] = scriptEditor;
    j["autoBuildScripts"] = autoBuildScripts;
    j["showServerMarkers"] = showServerMarkers;
    j["showColliders"] = showColliders;
    j["openLastProject"] = openLastProject;
    j["runClients"] = runClients;
    j["recentProjects"] = recentProjects;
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

Language systemLanguage() {
    int count = 0;
    SDL_Locale** locales = SDL_GetPreferredLocales(&count);
    Language result = Language::English;
    if (locales) {
        for (int i = 0; i < count && locales[i]; ++i) {
            std::string_view lang = locales[i]->language ? locales[i]->language : "";
            if (lang == "pl") {
                result = Language::Polish;
                break;
            }
            if (lang == "en") break;
        }
        SDL_free(locales);
    }
    return result;
}

}  // namespace me::editor
