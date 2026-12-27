#pragma once
// Presets for new projects: the settings a project starts with, by the kind of game (templates/project-presets.json).
// Only a starting point: nothing remembers the preset, and every setting can be changed later. The file is read by the
// editor (File > New Project, --preset), the tool project_create and Multi Engine Hub:
//
//   { "presets": [ { "id": "realistic", "name": "...", "what": "one line for people", "when": "more, for AI assistants",
//                    "packages": { "<id>": true },
//                    "settings": { "Rendering": { ... } },             as project_settings_set takes them
//                    "files":    { "Assets/...": { ... } } } ] }       merged into JSON files of templates/project
//
// The names and the "what" lines are translated in editor/locales, where the hub looks for them too.
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/runtime/ProjectSettings.h"

namespace me::editor {

inline constexpr const char* kDefaultProjectPreset = "standard";

struct ProjectPreset {
    std::string id, name, what, when;
    std::map<std::string, bool> packages;
    nlohmann::json settings = nlohmann::json::object();
    nlohmann::json files = nlohmann::json::object();
};

// The presets of this engine, in the order they are shown. Empty (and `error`) when the file cannot be read.
std::vector<ProjectPreset> loadProjectPresets(const std::filesystem::path& engineDir, std::string* error = nullptr);
const ProjectPreset* findProjectPreset(const std::vector<ProjectPreset>& presets, std::string_view id);
// "standard, realistic, ..."
std::string projectPresetIds(const std::vector<ProjectPreset>& presets);

// Puts the preset's settings and packages into a new project's settings.
bool applyProjectPreset(const ProjectPreset& preset, ProjectSettings& settings, std::string* error);
// Merges the preset's changes into the files the template made in `root`.
bool applyProjectPresetFiles(const ProjectPreset& preset, const std::filesystem::path& root, std::string* error);

}  // namespace me::editor
