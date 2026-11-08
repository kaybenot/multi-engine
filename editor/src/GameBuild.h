#pragma once
// Packages a project into a runnable game: a server folder and a client folder, each with the
// engine runtime, the right C# assemblies and the content (layout: me/runtime/GameRuntime.h).
//
//   <project>/Builds/<Platform>/<Game>Server/<Game>Server.exe
//   <project>/Builds/<Platform>/<Game>/<Game>.exe
//
// Server code (Game.Server.dll) is never copied into the client folder.
#include <filesystem>
#include <functional>
#include <string>

#include "me/runtime/Project.h"

namespace me::editor {

struct GameBuildInput {
    Project project;
    std::filesystem::path runtimeBinDir;     // where GameServer / GameClient executables are
    std::filesystem::path engineManagedDir;  // Engine.Managed.dll (+ runtimeconfig)
    std::filesystem::path shaderDir;         // compiled shaders
    std::filesystem::path outputDir;         // <project>/Builds
};

struct GameBuildOutput {
    std::filesystem::path serverExe;
    std::filesystem::path clientExe;
};

const char* platformFolder();  // "Windows", "Linux", "macOS"

// Expected executables of a build (they exist after a successful build).
GameBuildOutput gameBuildPaths(const Project& project, const std::filesystem::path& outputDir);

bool buildGame(const GameBuildInput& input, GameBuildOutput& output, const std::function<void(const std::string&)>& log,
               std::string* error);

}  // namespace me::editor
