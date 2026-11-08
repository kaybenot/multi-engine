#pragma once
// What a built game (server or client) loads at start. Layout of a build, as the editor
// produces it (File > Build):
//
//   <Game>Server/ or <Game>/          (one folder for the server, one for the client)
//     <Game>Server.exe / <Game>.exe
//     game.json                       name, startup scene, port, tick rate, ...
//     Managed/                        Engine.Managed.dll (+ runtimeconfig) and Game.*.dll
//                                     (the server gets Game.Server.dll, the client Game.Client.dll)
//     Content/Assets/...              scenes, prefabs (+ .meta files with asset ids)
//     Content/Library/Imported/       converted meshes (client only)
//     shaders/                        compiled shaders (client only)
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#include "me/assets/AssetDatabase.h"
#include "me/replication/RpcRegistry.h"
#include "me/world/ComponentRegistry.h"

namespace me {

class ManagedModule;

struct GameConfig {
    std::string name = "Game";
    std::string startupScene;  // relative to Content/, e.g. "Assets/Scenes/Main.scene"
    uint16_t port = 7777;
    uint32_t tickRate = 20;
    float interestRadius = 120.0f;
    std::string engineVersion;

    bool load(const std::filesystem::path& file, std::string* error = nullptr);
    bool save(const std::filesystem::path& file, std::string* error = nullptr) const;
};

class GameRuntime {
public:
    GameRuntime();
    ~GameRuntime();

    // Reads game.json, opens Content/, loads C# from Managed/ and registers all types.
    bool load(const std::filesystem::path& gameDir, std::string* error);

    const GameConfig& config() const { return config_; }
    const std::filesystem::path& directory() const { return dir_; }
    AssetDatabase& assets() { return assets_; }
    ManagedModule& module() { return *module_; }
    const ComponentRegistry& components() const { return components_; }
    const RpcRegistry& rpcs() const { return rpcs_; }

private:
    std::filesystem::path dir_;
    GameConfig config_;
    AssetDatabase assets_;
    std::unique_ptr<ManagedModule> module_;
    ComponentRegistry components_;
    RpcRegistry rpcs_;
};

// Folder of the running executable.
std::filesystem::path executableDirectory();

}  // namespace me
