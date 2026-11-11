#pragma once
// A game project (separate from the engine, like a Unity/Unreal project):
//
//   MyGame/
//     MyGame.meproject      name, startup scene, engine version
//     MyGame.sln            C# solution (open it in VS Code / Rider / Visual Studio)
//     ProjectSettings/      settings of the game (network, physics, modules, ...), see ProjectSettings.h
//     Packages/             packages installed into the project (C# scripts from git / a registry)
//     Assets/               everything the game uses: scenes, prefabs, models, textures, ...
//     Audio/                the game's sound project (package me.audio): Sources/ (wav, ogg, flac,
//                           mp3), Events/ (*.audioevent), Mixer.json, audio.project.json
//     Scripts/Shared/       components + messages (server and client)   -> Game.Shared.dll
//     Scripts/Server/       server systems                              -> Game.Server.dll
//     Scripts/Client/       client systems                              -> Game.Client.dll
//     Library/              generated: built scripts, imported models (safe to delete)
//     Builds/               game builds made by the editor (server + client)
//     Saved/                written by play mode: SQLite database, Prefs (not in git; delete = start over)
//
// The engine is found through Library/Engine.props, which the editor writes on open, so a
// project folder (and its git repository) contains nothing machine-specific.
#include <cstdint>
#include <filesystem>
#include <string>

#include "me/core/Version.h"
#include "me/runtime/ProjectSettings.h"

namespace me {


struct Project {
    std::string name;
    std::filesystem::path root;
    std::string startupScene;  // relative to root, e.g. "Assets/Scenes/Main.scene"
    std::string engineVersion;  // engine the project was last saved with
    ProjectSettings settings;   // ProjectSettings/*.json

    std::filesystem::path file() const { return root / (name + ".meproject"); }
    std::filesystem::path assetsDir() const { return root / "Assets"; }
    std::filesystem::path audioDir() const { return root / "Audio"; }
    std::filesystem::path scriptsDir() const { return root / "Scripts"; }
    std::filesystem::path libraryDir() const { return root / "Library"; }
    std::filesystem::path managedDir() const { return root / "Library" / "Managed"; }  // Game.*.dll
    std::filesystem::path solution() const { return root / (name + ".sln"); }
    std::filesystem::path buildsDir() const { return root / "Builds"; }
    std::filesystem::path settingsDir() const { return root / ProjectSettings::kFolder; }
    std::filesystem::path packagesDir() const { return root / "Packages"; }

    // Loads <folder>/*.meproject (or the file itself if a .meproject path is given) and the
    // project settings. Projects from engine 0.2 (settings inside the .meproject) are read too.
    static bool load(const std::filesystem::path& folderOrFile, Project& out, std::string* error = nullptr);
    bool save(std::string* error = nullptr) const;          // the .meproject file
    bool saveSettings(std::string* error = nullptr) const;  // ProjectSettings/

    // What players see as the game's name (Player settings, or the project name).
    std::string productName() const { return settings.player.productName.empty() ? name : settings.player.productName; }
};

}  // namespace me
