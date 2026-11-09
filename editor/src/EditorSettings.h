#pragma once
// Per-user editor preferences (language, recent projects, ...), stored as JSON in the user's
// app data folder. Not part of the engine or of any game project.
#include <filesystem>
#include <string>
#include <vector>

#include "I18n.h"

namespace me::editor {

struct EditorSettings {
    Language language = Language::English;
    std::vector<std::string> recentProjects;  // most recent first (project folders)
    std::string scriptEditor = "code";        // command used to open .cs files; empty = system default app
    bool autoBuildScripts = true;             // rebuild C# when files in Scripts/ change
    bool showServerMarkers = true;            // draw ServerOnly entities (spawners, ...) in edit mode
    bool showColliders = false;               // collision shapes of all entities (the selected one: always)
    bool openLastProject = false;             // skip the hub at start
    int runClients = 2;                       // Build & Run: clients started with the server

    bool load(const std::filesystem::path& file);  // false if missing (defaults stay)
    void save(const std::filesystem::path& file) const;
    void addRecent(const std::filesystem::path& projectFolder);
    void removeRecent(const std::string& projectFolder);
};

// Language of the operating system, when it is one the editor has.
Language systemLanguage();

}  // namespace me::editor
