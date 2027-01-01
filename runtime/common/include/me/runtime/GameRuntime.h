#pragma once
// What a built game (server or client) loads at start. Layout of a build, as the editor
// produces it (File > Build):
//
//   <Game>Server/ or <Game>/          (one folder for the server, one for the client)
//     <Game>Server.exe / <Game>.exe
//     game.json                       name, project settings (maps: Project Settings > Maps), packages
//     *.dll / lib*.so                 the core and the libraries of the game's packages
//     Managed/                        Engine.Managed.dll (+ runtimeconfig) and Game.*.dll
//                                     (the server gets Game.Server.dll, the client Game.Client.dll;
//                                     a client with a local server, gameType singleplayer / both, both)
//     Content.mepak                   the content below, packed (me/core/ContentPackage.h; Player > Pack content,
//     Audio.mepak, Shaders.mepak      on by default): mounted over Content/, Content/Audio/ and shaders/, so the
//                                     folders exist only in builds with loose files
//     Content/Assets/...              maps, scenes, prefabs (+ .meta files with asset ids)
//     Managed/Database/               database drivers (server only, when the Database module is on)
//     Content/Library/Imported/       converted meshes (client only)
//     shaders/                        compiled shaders (client only)
//     Saved/                          written while the game runs: SQLite database and prefs of the
//                                     server, Prefs of a portable client (created on first use)
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/maps/Maps.h"
#include "me/packages/Package.h"
#include "me/replication/RpcRegistry.h"
#include "me/runtime/ProjectSettings.h"
#include "me/world/ComponentRegistry.h"

namespace me {

class ManagedModule;

struct GameConfig {
    std::string name = "Game";
    std::string startupScene;  // projects from before maps: their default map's scene, relative to Content/
    std::string engineVersion;
    ProjectSettings settings;  // the project's settings when it was built
    std::vector<PackageManifest> packages;  // the packages in the build (libraries next to the executable)

    std::string productName() const { return settings.player.productName.empty() ? name : settings.player.productName; }

    bool load(const std::filesystem::path& file, std::string* error = nullptr);
    bool save(const std::filesystem::path& file, std::string* error = nullptr) const;
};

class GameRuntime {
public:
    GameRuntime();
    ~GameRuntime();

    // Reads game.json, opens Content/, starts the enabled packages of `context`
    // (kContextServer / kContextClient), loads C# from Managed/ and registers all types.
    // A client of a game with a local server (Player > Game type singleplayer / both) gets the
    // server context too: it runs the server in its own process.
    // managedArgs: command line options for the C# side (see managedArgs()).
    bool load(const std::filesystem::path& gameDir, uint32_t context, std::string* error,
              const nlohmann::json& managedArgs = nlohmann::json::object());

    // Command line options both executables pass to C#:
    //   --db "<connection string>"   database of the server (overrides Project Settings → Database → build)
    //   --db-provider sqlite|postgres|mysql
    //   --user-data <folder>         where Prefs are stored (e.g. several clients on one machine)
    static nlohmann::json managedArgs(int argc, char** argv);
    // How many arguments at argv[i] are one of those options (0 if none), so main() can skip them.
    static int managedArgCount(int argc, char** argv, int i);

    const GameConfig& config() const { return config_; }
    uint32_t context() const { return context_; }  // what load() started (kContext* bits)
    const std::filesystem::path& directory() const { return dir_; }
    AssetDatabase& assets() { return assets_; }
    ManagedModule& module() { return *module_; }
    const PackageSet& packages() const { return packages_; }
    const ComponentRegistry& components() const { return components_; }
    const RpcRegistry& rpcs() const { return rpcs_; }
    // The game's maps (game.json: Project Settings > Maps; builds from before maps: their startup scene).
    MapRegistry& maps() { return maps_; }

private:
    std::filesystem::path dir_;
    GameConfig config_;
    uint32_t context_ = 0;
    bool loaded_ = false, hotReloadBefore_ = true;
    bool mountedPackages_ = false;  // content packages this runtime mounted (unmounted with it)  // (AssetManager::hotReload: off while a build runs)
    AssetDatabase assets_;
    PackageSet packages_;
    std::unique_ptr<ManagedModule> module_;
    ComponentRegistry components_;
    RpcRegistry rpcs_;
    MapRegistry maps_;
};

// Folder of the running executable.
std::filesystem::path executableDirectory();
// Its name without the extension, in UTF-8. Asked of the system, not taken from argv[0]: on Windows that is in the
// system's code page, and a player's folder may have any name.
std::string executableName();

}  // namespace me
