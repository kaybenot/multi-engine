#include "me/runtime/Project.h"
#include "me/core/EngineVersion.h"

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/core/Log.h"

namespace me {
namespace fs = std::filesystem;

bool Project::load(const fs::path& folderOrFile, Project& out, std::string* error) {
    std::error_code ec;
    fs::path file = folderOrFile;
    if (fs::is_directory(folderOrFile, ec)) {
        file.clear();
        for (const auto& entry : fs::directory_iterator(folderOrFile, ec))
            if (entry.path().extension() == ".meproject") {
                file = entry.path();
                break;
            }
        if (file.empty()) {
            if (error) *error = "no .meproject file in " + folderOrFile.string();
            return false;
        }
    }
    nlohmann::json j;
    if (!scene::readJson(file, j, error)) return false;
    out = Project{};
    out.root = fs::weakly_canonical(file.parent_path(), ec);
    out.name = j.value("name", file.stem().string());
    out.startupScene = j.value("startupScene", "");
    out.engineVersion = j.value("engineVersion", "");
    // Engine 0.2 kept the server settings in the .meproject: they become Network settings.
    if (auto server = j.find("server"); server != j.end() && server->is_object() && !fs::exists(out.settingsDir() / "Network.json", ec)) {
        out.settings.fromJson(nlohmann::json{{"Network", *server}});
    }
    std::string settingsError;
    out.settings.load(out.settingsDir(), &settingsError);
    if (!settingsError.empty()) logWarn("project settings: {}", settingsError);  // the rest still loads
    return true;
}

bool Project::save(std::string* error) const {
    nlohmann::json j{{"name", name}, {"engineVersion", kEngineVersion}, {"startupScene", startupScene}};
    return scene::writeJson(file(), j, error);
}

bool Project::saveSettings(std::string* error) const { return settings.save(settingsDir(), error); }

}  // namespace me
