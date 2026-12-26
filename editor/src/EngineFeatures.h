#pragma once
// What the engine can do, for whoever makes a game with an AI assistant (the tool engine_features): every feature with
// what it is for, what it costs, and whether the open project uses it or what it lacks to work. The texts are data next
// to the package they belong to, packages/<id>/features.json (docs/manual/en/05-packages.md); the state is worked out
// from the project. tests/editor_tools_tests.cpp checks that no setting, effect or component of those packages is
// missing in them.
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace me::editor {

struct EngineFeature {
    std::string id, name, area, package;
    std::string what, when, cost;
    // Without any of the lists below and "on" a feature is on when its package is.
    // On when all of these settings have these values and, if any of the three lists under them is not empty, something of
    // them is used. {"quality.antiAliasing": ["msaa2", "msaa4"]}: one of; {"Player.frameRateLimit": {"not": 0}}: another
    // value. "quality.x" is x of the project's default quality level.
    nlohmann::json on = nlohmann::json::object();
    std::vector<std::string> effects;     // of volume profiles ("ssgi"; "fog.volumetric": with this switch on)
    std::vector<std::string> components;  // without "MultiEngine."; "PointLight.cookie": with this field set
    std::vector<std::string> code;        // C# that uses it ("Decals.Place")
    std::vector<std::string> files;       // of the project, by the end of their names
    std::vector<std::string> playerOption;  // C# with which a graphics menu offers it
    std::vector<std::string> settings;    // everything there is to set
    std::vector<std::string> docs;        // pages for docs_read
    std::string choice;    // a setting with more values than on and off: its value is always told
    std::string gpu;       // "rayTracing" or "surfaceCache": what the graphics card must have
    std::string upscaler;  // the id in UpscalingInfo
};

struct FeatureFile {
    std::vector<EngineFeature> features;
    std::vector<std::string> notFeatures;  // settings and components left out on purpose
};
// packages/<id>/features.json. False with an error: broken; false without one: the package has none.
bool readFeatureFile(const std::filesystem::path& packageFolder, const std::string& packageId, FeatureFile& out, std::string* error = nullptr);

// What of the engine the files of a project use.
struct FeatureUsage {
    std::map<std::string, std::vector<std::string>> effects;      // on in a profile a scene or the project's default uses -> profiles
    std::map<std::string, std::vector<std::string>> idleEffects;  // ... in a profile nothing uses
    std::map<std::string, std::vector<std::string>> components;   // "PointLight", "PointLight.cookie" -> scenes and prefabs
    std::vector<std::pair<std::string, std::string>> scripts;     // path, text
    std::vector<std::string> files;                               // of Assets/
};
struct FeatureScan {
    std::filesystem::path root;  // of the project
    std::map<uint64_t, std::filesystem::path> profiles;  // the project's .volume files by asset id
    uint64_t defaultProfile = 0;
    // the scene in the editor, with what is not saved yet, in place of its file
    std::filesystem::path openFile;
    nlohmann::json openScene;
};
// Reads the project's scenes, prefabs, profiles and scripts; touches nothing of the editor (for a worker thread).
FeatureUsage scanFeatureUsage(const FeatureScan& scan);

// What the project and this computer are like.
struct FeatureProject {
    nlohmann::json settings;                      // { "Player": {...}, "Rendering": {...} }, with the defaults filled in
    std::vector<std::string> enabledPackages;
    std::map<std::string, std::string> packageProblems;   // package -> why it cannot work here (vendor files not downloaded)
    std::map<std::string, std::string> upscalerProblems;  // UpscalingInfo id -> why it does not run on this graphics card
    bool graphicsKnown = false, rayTracing = false, surfaceCache = false;
};

// A setting by its dotted path ("Rendering.shadows.enabled", "quality.ssgiQuality"); null when there is none.
nlohmann::json featureSetting(const nlohmann::json& settings, std::string_view path);

// One feature for the tool: id, name, state ("on", "off", "unavailable"), why and what it needs, what / when / cost; `details`
// adds where it is used, the settings with their values, the C# and the documentation.
nlohmann::json featureJson(const EngineFeature& feature, const FeatureProject& project, const FeatureUsage& usage, bool details);

// project_settings_set: `values` over `section` (a key set to null is removed). A list of named objects takes an object by
// name too: {"qualityLevels": {"High": {"antiAliasing": "msaa4"}, "*": {...}}} changes these levels and keeps the rest.
// `full`: the section with its defaults, for lists the project has not saved yet. Returns an error, empty when done.
std::string patchSettings(nlohmann::json& section, const nlohmann::json& values, const nlohmann::json& full);

}  // namespace me::editor
