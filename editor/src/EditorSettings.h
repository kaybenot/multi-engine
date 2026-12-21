#pragma once
// Per-user editor preferences (language, recent projects, open windows, ...), stored as JSON
// in the user's app data folder. Not part of the engine or of any game project.
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace me::editor {

struct EditorSettings {
    std::string language;                     // code ("en", "pl", ...); empty = the system's
    std::vector<std::string> recentProjects;  // most recent first (project folders)
    std::string scriptEditor = "code";        // external code editor command; empty = system default app
    bool builtinCodeEditor = true;            // open scripts in the editor's own code editor (else in scriptEditor)
    bool autoBuildScripts = true;             // rebuild C# when files in Scripts/ change
    bool showServerMarkers = true;            // draw ServerOnly entities (spawners, ...) in edit mode
    bool showEntityIcons = true;              // Scene view: icons of entities that nothing renders (no Model)
    bool openLastProject = false;             // skip the start screen at start
    int runClients = 2;                       // Build & Run: clients started with the server
    // Build & Run: the graphics of each client (index = client), as command-line flags: "" (the game's
    // own choice), "--rhi=vulkan", "--rhi=vulkan --tier=compat", "--rhi=webgpu", "--rhi=webgpu-d3d11", ...
    std::vector<std::string> runClientGraphics;
    int autosaveSeconds = 60;                 // recovery copy of an unsaved scene (0 = off)
    std::string theme = "Multi";
    bool compatPreview = false;               // Preferences > Graphics: the editor draws with the Compat tier (after a restart)
    bool sortImportedFiles = true;            // files dropped on Assets/ go into Assets/Models, Textures, ... by kind         // Preferences > Appearance (built-in or <settings>/Themes/<name>.json)
    std::map<std::string, bool> windows;      // window id -> open (Window menu)
    nlohmann::json modules = nlohmann::json::object();  // module id -> that module's editor preferences

    bool load(const std::filesystem::path& file);  // false if missing (defaults stay)
    void save(const std::filesystem::path& file) const;
    void addRecent(const std::filesystem::path& projectFolder);
    void removeRecent(const std::string& projectFolder);
    bool windowOpen(const std::string& id, bool byDefault = true) const;
};

}  // namespace me::editor
