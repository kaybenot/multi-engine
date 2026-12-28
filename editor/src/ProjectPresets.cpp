#include "ProjectPresets.h"

#include <algorithm>

#include "EngineFeatures.h"
#include "me/assets/Scene.h"
#include "me/rendering/RenderingSettings.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

std::vector<ProjectPreset> loadProjectPresets(const fs::path& engineDir, std::string* error) {
    std::vector<ProjectPreset> out;
    json file;
    if (!scene::readJson(engineDir / "templates" / "project-presets.json", file, error)) return out;
    try {
        for (const json& j : file.at("presets")) {
            ProjectPreset p;
            p.id = j.at("id").get<std::string>();
            p.name = j.at("name").get<std::string>();
            p.what = j.at("what").get<std::string>();
            p.when = j.at("when").get<std::string>();
            p.packages = j.value("packages", p.packages);
            p.settings = j.value("settings", p.settings);
            p.files = j.value("files", p.files);
            out.push_back(std::move(p));
        }
    } catch (const json::exception& e) {
        if (error) *error = std::string("templates/project-presets.json: ") + e.what();
        out.clear();
    }
    return out;
}

const ProjectPreset* findProjectPreset(const std::vector<ProjectPreset>& presets, std::string_view id) {
    const auto it = std::find_if(presets.begin(), presets.end(), [&](const ProjectPreset& p) { return p.id == id; });
    return it != presets.end() ? &*it : nullptr;
}

std::string projectPresetIds(const std::vector<ProjectPreset>& presets) {
    std::string ids;
    for (const ProjectPreset& p : presets) ids += (ids.empty() ? "" : ", ") + p.id;
    return ids;
}

bool applyProjectPreset(const ProjectPreset& preset, ProjectSettings& settings, std::string* error) {
    for (const auto& [id, on] : preset.packages) settings.packages.enabled[id] = on;
    for (const auto& [name, values] : preset.settings.items()) {
        // Rendering with its defaults filled in, so that quality levels can be changed by name
        const bool rendering = name == RenderingSettings::kSection;
        json section = rendering ? settings.get<RenderingSettings>().write() : settings.section(name);
        if (std::string problem = patchSettings(section, values, section); !problem.empty()) {
            if (error) *error = "preset " + preset.id + ": " + problem;
            return false;
        }
        if (rendering) {
            RenderingSettings r;
            r.read(section);
            settings.set(r);
        } else {
            settings.section(name) = std::move(section);
        }
    }
    return true;
}

bool applyProjectPresetFiles(const ProjectPreset& preset, const fs::path& root, std::string* error) {
    for (const auto& [path, values] : preset.files.items()) {
        json content;
        if (!scene::readJson(root / path, content, error)) return false;
        content.merge_patch(values);
        if (!scene::writeJson(root / path, content, error)) return false;
    }
    return true;
}

}  // namespace me::editor
