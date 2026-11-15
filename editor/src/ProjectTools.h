#pragma once
// Creating projects and scripts from the templates in <engine>/templates.
#include <filesystem>
#include <string>
#include <vector>

#include "me/runtime/Project.h"

namespace me::editor {

// Turns any text into a valid C# identifier ("my game!" -> "MyGame").
std::string toIdentifier(std::string_view text);
bool isIdentifier(std::string_view text);

// Copies templates/project into <parentFolder>/<name>, fills in the placeholders and writes
// <name>.meproject and <name>.sln. On success `out` is the new project.
// gameType: Project Settings > Player > Game type of the new project (and the variant of AGENTS.md).
bool createProject(const std::filesystem::path& engineDir, const std::filesystem::path& parentFolder,
                   const std::string& name, GameType gameType, Project& out, std::string* error);

// AGENTS.md and CLAUDE.md for AI assistants (from templates/project) in an existing project:
// only the files that are missing are written. Returns the files written.
std::vector<std::filesystem::path> writeAiGuide(const std::filesystem::path& engineDir, const std::filesystem::path& projectRoot,
                                                const std::string& projectName, GameType gameType, std::string* error);
// The command line of Engine.Tools (bin/tools of the engine: Engine.Tools.exe, else dotnet Engine.Tools.dll) with
// these arguments, quoted. The editor's AI tools run its api / api-overview / docs commands (BuiltinToolsProject.cpp).
std::string engineToolsCommand(const std::filesystem::path& engineDir, const std::vector<std::string>& args);

// Fills the placeholders of an AGENTS.md / CLAUDE.md template ({{NAME}}, {{NAMESPACE}}, {{GAME_INTRO}},
// {{GAME_START}}): the first sentence and how the game starts and saves depend on the game type.
void fillAiGuide(std::string& text, const std::string& projectName, GameType gameType);

enum class ScriptKind { Component, ServerSystem, ClientSystem, Message, Event, EditorWindow, Inspector };
inline constexpr int kScriptKindCount = 7;
const char* scriptKindName(ScriptKind kind);  // English UI name, e.g. "C# Component"

// The folder a script of this kind belongs to. Components may live in Shared (replicated or
// not) or Server (server-only data); `preferred` is kept when it is a valid place.
std::filesystem::path scriptFolderFor(const Project& project, ScriptKind kind, const std::filesystem::path& preferred);
std::string scriptNamespace(const Project& project, const std::filesystem::path& folder);

bool createScript(const std::filesystem::path& engineDir, const Project& project, ScriptKind kind,
                  const std::filesystem::path& folder, const std::string& className, std::filesystem::path* created,
                  std::string* error);

// A file name that does not exist yet in `folder`: "Name.ext", "Name 1.ext", ...
std::filesystem::path uniquePath(const std::filesystem::path& folder, const std::string& stem, const std::string& extension);

}  // namespace me::editor
