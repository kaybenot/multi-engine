#pragma once
// Where files of a game project belong, and the check that keeps them there.
//
//   Assets/                content only: scenes, prefabs, models, textures, materials, shader
//                          graphs, animations, data. Never C#, never sounds.
//                          By kind: Assets/Scenes, Prefabs, Models, Textures, Materials, Shaders,
//                          Animations, Data (a suggestion; any subfolders work).
//   Audio/                 the game's sound project (package me.audio):
//                          Audio/Sources (wav, ogg, flac, mp3), Audio/Events (*.audioevent),
//                          Mixer.json, audio.project.json. Sounds anywhere else are misplaced.
//   Scripts/Shared         C# both sides use: components, messages (RPC), events -> Game.Shared
//   Scripts/Server         server systems (game logic)                        -> Game.Server
//   Scripts/Client         client systems (input, camera, effects, UI)        -> Game.Client
//   Scripts/Editor         editor extensions (windows, menus, inspectors)     -> Game.Editor (editor only)
//   Packages/<id>/         a package: package.json, Scripts/<the four areas>, Native/, Samples/
//   ProjectSettings/       settings (Project Settings window)
//   Library/, Builds/      generated
//   Docs/, Services/...    not checked: documentation, and folders of other .NET projects (their own
//                          .csproj, e.g. the account service of me.auth.ticket) outside Assets/ and Scripts/
//
// C# outside the four Scripts areas is not compiled at all, and a server system in Client/ does
// not compile, so these are errors; content outside Assets/ has no asset id. The editor puts
// imported files where they belong, the MCP tools refuse wrong places (with the right path in
// the message), and Tools > Check Project Layout moves what is misplaced.
#include <filesystem>
#include <string>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/runtime/Project.h"

namespace me::editor {

enum class ScriptArea { None, Shared, Server, Client, Editor };
const char* scriptAreaName(ScriptArea area);  // "Shared", "Server", ...
// The area of a folder: Scripts/<Area>/..., Packages/<id>/Scripts/<Area>/... or
// Assets/Samples/<package>/<sample>/Scripts/<Area>/...; None elsewhere.
ScriptArea scriptAreaOf(const Project& project, const std::filesystem::path& path);
// Where C# code belongs, from what it contains (systems, editor API, components); None = unknown.
ScriptArea guessScriptArea(const std::string& code);
// The usual Assets/ subfolder for a kind of file ("Models", "Textures", ...).
const char* assetFolderFor(AssetType type);
// Sounds and audio events: they belong in the project's Audio/ folder, not in Assets/.
bool isAudioType(AssetType type);
// Their Audio/ subfolder: "Sources" (sound files) or "Events" (.audioevent).
const char* audioFolderFor(AssetType type);

struct LayoutIssue {
    std::filesystem::path file;
    std::filesystem::path suggested;  // where it belongs
    std::string reason;               // English
    bool error = true;                // false: only a suggestion (e.g. sort Assets/ into folders)
};

// One file at `file` (existing or about to be written): empty when the place is right, else why
// not (English) and where it belongs. `code`: the file's C# text, when known.
std::string layoutProblem(const Project& project, const std::filesystem::path& file, const std::string* code,
                          std::filesystem::path* suggested);
// Every misplaced file of the project (Assets/, Scripts/ and the project's top folder).
std::vector<LayoutIssue> checkProjectLayout(const Project& project);

// Scripts/Editor/Game.Editor.csproj and its entry in the solution, for projects made before it
// existed. Returns true if it exists afterwards.
bool ensureEditorScriptsProject(const std::filesystem::path& engineDir, const Project& project, std::string* error);

}  // namespace me::editor
