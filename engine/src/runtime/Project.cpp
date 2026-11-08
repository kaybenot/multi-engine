#include "me/runtime/Project.h"

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"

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
    if (auto server = j.find("server"); server != j.end() && server->is_object()) {
        out.port = static_cast<uint16_t>(server->value("port", static_cast<int>(out.port)));
        out.tickRate = server->value("tickRate", out.tickRate);
        out.interestRadius = server->value("interestRadius", out.interestRadius);
    }
    return true;
}

bool Project::save(std::string* error) const {
    nlohmann::json j{{"name", name},
                     {"engineVersion", kEngineVersion},
                     {"startupScene", startupScene},
                     {"server", {{"port", port}, {"tickRate", tickRate}, {"interestRadius", interestRadius}}}};
    return scene::writeJson(file(), j, error);
}

}  // namespace me
