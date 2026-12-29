#pragma once
// Creating projects and scripts from the templates in <engine>/templates.
#include <filesystem>
#include <string>
#include <vector>

#include "ProjectPresets.h"
#include "me/runtime/Project.h"

namespace me::editor {

// Turns any text into a valid C# identifier ("my game!" -> "MyGame").
std::string toIdentifier(std::string_view text);
bool isIdentifier(std::string_view text);

// Copies templates/project into <parentFolder>/<name>, fills in the placeholders and writes
// <name>.meproject and <name>.sln. On success `out` is the new project.
// gameType: Project Settings > Player > Game type of the new project (and the variant of AGENTS.md).
// preset: the settings it starts with, an id of templates/project-presets.json (ProjectPresets.h).
bool createProject(const std::filesystem::path& engineDir, const std::filesystem::path& parentFolder,
                   const std::string& name, GameType gameType, Project& out, std::string* error,
                   std::string_view preset = kDefaultProjectPreset);

// AGENTS.md and CLAUDE.md for AI assistants (from templates/project) in an existing project:
// only the files that are missing are written. Returns the files written.
std::vector<std::filesystem::path> writeAiGuide(const std::filesystem::path& engineDir, const std::filesystem::path& projectRoot,
                                                const std::string& projectName, GameType gameType, std::string* error);
// The part of AGENTS.md the editor keeps up to date (project open, packages changed, game type changed), between
// these markers. Everything outside them is the project's own and is never touched.
inline constexpr const char* kAiGuideBegin = "<!-- multi-engine:generated:begin -->";
inline constexpr const char* kAiGuideEnd = "<!-- multi-engine:generated:end -->";

struct AiGuidePackage {
    std::string id;
    std::string name;     // displayName
    std::string purpose;  // the first sentence of its description
    std::vector<std::string> docs;  // ids of its manual pages for docs_read ("packages/me.physics/index")
};
struct AiGuideFacts {
    std::string engineVersion;
    GameType gameType = GameType::Multiplayer;
    StartMode startMode = StartMode::Auto;
    StartMode playStartMode = StartMode::Auto;  // play mode (F5): Player > Start mode in play mode, else startMode
    bool engineLogo = true;  // Player > Start screen: the engine's logo when a game starts
    std::vector<AiGuidePackage> packages;  // the ones the project uses, sorted by id
};
// The generated section, markers included. The same facts give the same text (no dates, no paths of this machine).
std::string aiGuideSection(const AiGuideFacts& facts);
// `text` with `section` between its markers (what was there replaced), or appended at the end when the text has
// none (a project from before the markers): nothing outside the markers changes.
std::string mergeAiGuideSection(const std::string& text, const std::string& section);
// Updates the generated section of <project>/AGENTS.md. A project without AGENTS.md is left alone. Writes only
// when the text changed; returns true when it did.
bool updateAiGuide(const std::filesystem::path& projectRoot, const AiGuideFacts& facts, std::string* error = nullptr);

// Moves a project made with an older engine to the .NET the engine's assemblies need: <TargetFramework>netN.0 in
// Scripts/Directory.Build.props, when N is older than `major`. Nothing else in the file changes, and a newer or a
// hand-made target is left alone. True when it was written; `from` gets the old target.
bool updateScriptsFramework(const std::filesystem::path& propsFile, int major, std::string* from = nullptr, std::string* error = nullptr);

// The command line of Engine.Tools (bin/tools of the engine: Engine.Tools.exe, else dotnet Engine.Tools.dll) with
// these arguments, quoted. The editor's AI tools run its api / api-overview / docs commands (BuiltinToolsProject.cpp).
std::string engineToolsCommand(const std::filesystem::path& engineDir, const std::vector<std::string>& args);

// Fills the placeholders of an AGENTS.md / CLAUDE.md template ({{NAME}}, {{NAMESPACE}}, {{GAME_INTRO}},
// {{GAME_START}}, {{BASE_SETTINGS}}): the first sentence and how the game starts and saves depend on the game type.
// preset: what a new project's settings came from (null: an existing project, nobody knows).
void fillAiGuide(std::string& text, const std::string& projectName, GameType gameType, const ProjectPreset* preset = nullptr);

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
