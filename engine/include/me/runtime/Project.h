#pragma once
// A game project (separate from the engine, like a Unity/Unreal project):
//
//   MyGame/
//     MyGame.meproject      name, startup scene
//     MyGame.sln            C# solution (open it in VS Code / Rider / Visual Studio)
//     Assets/               everything the game uses: scenes, prefabs, models, textures, ...
//     Scripts/Shared/       components + messages (server and client)   -> Game.Shared.dll
//     Scripts/Server/       server systems                              -> Game.Server.dll
//     Scripts/Client/       client systems                              -> Game.Client.dll
//     Library/              generated: built scripts, imported models (safe to delete)
//     Builds/               game builds made by the editor (server + client)
//
// The engine is found through Library/Engine.props, which the editor writes on open, so a
// project folder (and its git repository) contains nothing machine-specific.
#include <cstdint>
#include <filesystem>
#include <string>

namespace me {

inline constexpr const char* kEngineVersion = "0.2.0";

struct Project {
    std::string name;
    std::filesystem::path root;
    std::string startupScene;  // relative to root, e.g. "Assets/Scenes/Main.scene"
    std::string engineVersion;  // engine the project was last saved with
    // Server settings (play mode and game builds)
    uint16_t port = 7777;
    uint32_t tickRate = 20;
    float interestRadius = 120.0f;

    std::filesystem::path file() const { return root / (name + ".meproject"); }
    std::filesystem::path assetsDir() const { return root / "Assets"; }
    std::filesystem::path scriptsDir() const { return root / "Scripts"; }
    std::filesystem::path libraryDir() const { return root / "Library"; }
    std::filesystem::path managedDir() const { return root / "Library" / "Managed"; }  // Game.*.dll
    std::filesystem::path solution() const { return root / (name + ".sln"); }
    std::filesystem::path buildsDir() const { return root / "Builds"; }

    // Loads <folder>/*.meproject (or the file itself if a .meproject path is given).
    static bool load(const std::filesystem::path& folderOrFile, Project& out, std::string* error = nullptr);
    bool save(std::string* error = nullptr) const;
};

}  // namespace me
