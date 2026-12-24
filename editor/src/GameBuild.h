#pragma once
// Packages a project into a runnable game: a server folder and a client folder, each with the
// engine runtime, the right C# assemblies and the content (layout: me/runtime/GameRuntime.h).
//
//   <project>/Builds/<Platform>/<Game>Server/<Game>Server(.exe)
//   <project>/Builds/<Platform>/<Game>/<Game>(.exe)
//
// What is built depends on Player > Game type (docs/design/singleplayer.md):
//   multiplayer   server + client; server code (Game.Server.dll) is never copied into the client
//   singleplayer  only the client, with a local server: Game.Server.dll, the server parts of the
//                 packages (and database drivers) are in the client folder; no <Game>Server
//   both          the client as for singleplayer + the dedicated server
//
// Platforms: the C# assemblies, content and shaders are the same everywhere; only the native
// executables (GameServer / GameClient) differ. They come from the editor's own build for the
// platform the editor runs on, and from a separate engine build for other platforms (Linux on
// Windows through WSL). macOS needs a Mac (and MoltenVK) and is not supported yet.
//
// Web (docs/design/web-builds.md): a site, not an executable. The client folder is assembled in
// Library/WebBuild/game, then the .NET WebAssembly project of templates/web links it with the
// engine for the browser (<engine>/build/web/bin/MultiEngineWeb.o, made by build.bat web) and C#:
//   <project>/Builds/Web/<Game>/index.html (+ _framework/, game/)
// A web game has no dedicated server of its own: a multiplayer game's server is a Windows or
// Linux build, which browsers reach over WebSocket.
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "me/runtime/Project.h"

namespace me::editor {

enum class GamePlatform { Windows, Linux, MacOS, Web };

struct PlatformInfo {
    GamePlatform id;
    const char* name;       // "Windows"
    const char* folder;     // Builds/<folder>
    const char* exeSuffix;  // ".exe" or ""
};
const std::vector<PlatformInfo>& gamePlatforms();
int hostPlatformIndex();  // this computer's, in gamePlatforms()
const PlatformInfo& platformInfo(GamePlatform platform);
GamePlatform hostPlatform();

// Can this machine build for `platform`? Checking may take a few seconds (starts WSL), so the
// editor runs it on a worker thread and caches the answer.
struct ToolchainStatus {
    bool checked = false;
    bool available = false;
    std::string summary;  // English, e.g. "WSL: Ubuntu (cmake, c++, ninja)"
    std::string help;     // what to install when it is not available
    std::string wslDistro;  // Linux on Windows: the distribution to build in
    std::filesystem::path emsdk;  // Web: the emsdk folder (EMSDK)
};
ToolchainStatus checkToolchain(GamePlatform platform);

struct GameBuildInput {
    Project project;
    GamePlatform platform = GamePlatform::Windows;
    bool serverOnly = false;                 // dedicated server only (no client, no renderer)
    std::filesystem::path engineDir;         // engine sources (for builds of other platforms)
    std::filesystem::path runtimeBinDir;     // where GameServer / GameClient executables are (host platform)
    std::filesystem::path engineManagedDir;  // Engine.Managed.dll (+ runtimeconfig)
    std::filesystem::path shaderDir;         // compiled shaders
    std::filesystem::path outputDir;         // <project>/Builds
    std::string startScene;                  // the default map's first scene (empty: the project has no map to run)
    ToolchainStatus toolchain;               // for builds of other platforms
    // Asks the C# part of a package (ManagedModule::packageRequest; null: C# is not loaded). Used for
    // what packages decide per side (me.auth: settings without the server's secrets, the Steam library).
    std::function<std::string(const std::string& package, const std::string& json)> packageRequest;
    // The editor packages' part of a side's content (EditorPackage::buildContent of every loaded package;
    // null: none). content: <build>/<side>/Content. Adds to `files`. False: the build fails.
    std::function<bool(const std::filesystem::path& content, bool client, bool server, int& files, std::string* error)> packageContent;
};

struct GameBuildOutput {
    std::filesystem::path folder;     // Builds/<Platform>
    std::filesystem::path serverExe;  // empty: the game has no dedicated server (singleplayer)
    std::filesystem::path clientExe;
};

// True when the game's client folder gets the server's code (a local server: singleplayer / both):
// the build settings warn about it.
bool clientContainsServerCode(const Project& project);

// Expected executables of a build (they exist after a successful build).
GameBuildOutput gameBuildPaths(const Project& project, const std::filesystem::path& outputDir, GamePlatform platform);

// A side's content folders packed into content packages (me/core/ContentPackage.h, docs/design/content-packages.md),
// the loose folders removed; the last step of buildGame() when Player > Pack content is on. The game mounts them
// over the same folders (GameRuntime::load), so nothing reads differently:
//   Content/Audio/ -> Audio.mepak     sounds stored as they are (compressed by their format already, and a stored
//                                     file streams from the mapped package: music); events, mixer: zstd
//   Content/       -> Content.mepak   everything else of the content
//   shaders/       -> Shaders.mepak   the engine's compiled shaders (client)
// Packages' build steps can split files off into packages of their own with Content/Packs.json (read and removed
// here): {"packs": [{"file": "Audio.Forest.mepak", "mount": "Content/Audio", "files": ["Sources/wind.wav", ...]}]}
// (files relative to the mount folder; me.audio puts the sounds only one map plays there, me/audio/SoundBanks.h).
// level: zstd level (Player > Compression).
bool packGameContent(const std::filesystem::path& sideDir, int level, const std::function<void(const std::string&)>& log, std::string* error);

bool buildGame(const GameBuildInput& input, GameBuildOutput& output, const std::function<void(const std::string&)>& log,
               std::string* error);

}  // namespace me::editor
