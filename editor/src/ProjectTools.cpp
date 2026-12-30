#include "ProjectTools.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <random>
#include <regex>
#include <sstream>

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/maps/Maps.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

bool readText(const fs::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

bool writeText(const fs::path& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    return static_cast<bool>(out);
}

void replaceAll(std::string& text, std::string_view from, std::string_view to) {
    for (size_t pos = 0; (pos = text.find(from, pos)) != std::string::npos; pos += to.size()) text.replace(pos, from.size(), to);
}

std::string newGuid() {
    static std::mt19937_64 rng{std::random_device{}()};
    uint64_t a = rng(), b = rng();
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%08X-%04X-%04X-%04X-%012llX", static_cast<unsigned>(a >> 32), static_cast<unsigned>((a >> 16) & 0xFFFF),
                  static_cast<unsigned>(a & 0xFFFF), static_cast<unsigned>(b >> 48),
                  static_cast<unsigned long long>(b & 0xFFFFFFFFFFFFull));
    return buf;
}

std::string makeSolution() {
    struct P {
        const char* name;
        const char* path;
        std::string guid;
    } projects[] = {{"Game.Shared", "Scripts\\Shared\\Game.Shared.csproj", newGuid()},
                    {"Game.Server", "Scripts\\Server\\Game.Server.csproj", newGuid()},
                    {"Game.Client", "Scripts\\Client\\Game.Client.csproj", newGuid()},
                    {"Game.Editor", "Scripts\\Editor\\Game.Editor.csproj", newGuid()}};
    std::string s =
        "\r\nMicrosoft Visual Studio Solution File, Format Version 12.00\r\n# Visual Studio Version 17\r\n"
        "VisualStudioVersion = 17.0.31903.59\r\nMinimumVisualStudioVersion = 10.0.40219.1\r\n";
    for (const auto& p : projects)
        s += std::string("Project(\"{9A19103F-16F7-4668-BE54-9A1E7A4F7556}\") = \"") + p.name + "\", \"" + p.path + "\", \"{" +
             p.guid + "}\"\r\nEndProject\r\n";
    s += "Global\r\n\tGlobalSection(SolutionConfigurationPlatforms) = preSolution\r\n"
         "\t\tDebug|Any CPU = Debug|Any CPU\r\n\t\tRelease|Any CPU = Release|Any CPU\r\n\tEndGlobalSection\r\n"
         "\tGlobalSection(ProjectConfigurationPlatforms) = postSolution\r\n";
    for (const auto& p : projects)
        for (const char* cfg : {"Debug", "Release"})
            for (const char* what : {"ActiveCfg", "Build.0"})
                s += "\t\t{" + p.guid + "}." + cfg + "|Any CPU." + what + " = " + cfg + "|Any CPU\r\n";
    s += "\tEndGlobalSection\r\nEndGlobal\r\n";
    return s;
}

bool isTextTemplate(const fs::path& p) {
    std::string ext = p.extension().string();
    return ext == ".cs" || ext == ".csproj" || ext == ".props" || ext == ".scene" || ext == ".prefab" || ext == ".txt" ||
           ext == ".json" || ext == ".md";
}

}  // namespace

std::string toIdentifier(std::string_view text) {
    std::string out;
    bool upper = true;
    for (char ch : text) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c == '_') {
            out += upper ? static_cast<char>(std::toupper(c)) : static_cast<char>(c);
            upper = false;
        } else {
            upper = true;  // "my game" -> "MyGame"
        }
    }
    if (out.empty() || std::isdigit(static_cast<unsigned char>(out[0]))) out = "Game" + out;
    return out;
}

bool isIdentifier(std::string_view text) {
    if (text.empty() || std::isdigit(static_cast<unsigned char>(text[0]))) return false;
    for (char ch : text) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (!std::isalnum(c) && c != '_') return false;
    }
    return true;
}

void fillAiGuide(std::string& text, const std::string& projectName, GameType gameType, const ProjectPreset* preset) {
    const char* intro = "A 3D networked game made with **Multi Engine**: a dedicated, authoritative server and clients, ECS";
    const char* start =
        "- Player > Game type: **multiplayer**. Players run the client and connect to the dedicated server (`<Game>Server`);\n"
        "  Player > Start mode `auto` connects at once, `menu` leaves it to a client system (`Session.Connect(address)`).\n"
        "- Lasting data (accounts, progress, inventories) goes into the database (package me.database: `Db`), on the server.\n"
        "- The server's code never reaches players: keep secrets and checks there, validate every message from a client.";
    if (gameType == GameType::Singleplayer) {
        intro = "A 3D single-player game made with **Multi Engine**: the game client runs the server in its own process (a local "
                "server, an in-memory network), so the code is split into server and client exactly like a networked game; ECS";
        start =
            "- Player > Game type: **singleplayer**. The build is only the client; it starts the local server itself. Do not merge\n"
            "  server and client code or skip the split \"because there is no network\": the same rules apply (logic on the server,\n"
            "  presentation on the client, state in components), and the game can get co-op later without a rewrite.\n"
            "- Player > Start mode `auto` starts the default map at once; `menu`: a client system calls\n"
            "  `Session.StartLocal(new LocalGame { Map = ..., Save = \"slot\" })` (new game / continue), `Session.Leave()` back to the menu.\n"
            "- Saving: `SaveGames.SaveAsync(slot)` on the server (the whole game), `SaveGames.List()` / `Latest` in the menu; the slot of\n"
            "  `LocalGame.Save` is continued and saved on leaving. `[Transient]` keeps momentary state out of saves; check\n"
            "  `SaveGames.Loaded` before spawning start-of-map things. Pause: `Session.RequestPause(true)`, `Net.ServerPaused`.";
    } else if (gameType == GameType::Both) {
        intro = "A 3D game made with **Multi Engine** that plays alone (the client runs a local server in its own process) and online "
                "(a dedicated, authoritative server): the same server and client code for both, ECS";
        start =
            "- Player > Game type: **both**. The client can start a local game (`Session.StartLocal(new LocalGame { Save = \"slot\" })`)\n"
            "  or join a server (`Session.Connect(address)`); with Start mode `menu` a client system decides. Server code tells\n"
            "  them apart with `Net.IsLocal`; what only the host of a local game may do (cheats, saving), not friends who joined it,\n"
            "  checks `Net.IsHost(player)`.\n"
            "- Local games save into slots (`SaveGames`, `[Transient]`, `SaveGames.Loaded`); online data goes into the database\n"
            "  (package me.database).\n"
            "- The client contains the server's code (for local games): keep secrets in the dedicated server's configuration, not in code.";
    }
    replaceAll(text, "{{NAME}}", projectName);
    replaceAll(text, "{{NAMESPACE}}", toIdentifier(projectName));
    replaceAll(text, "{{GAME_INTRO}}", intro);
    replaceAll(text, "{{GAME_START}}", start);
    std::string base;
    if (preset) base = "The project was created with the preset **" + preset->id + "**. " + preset->what + "\n";
    base += "These settings are a starting point, not a decision: change them when the game turns out to need something else\n"
            "(`project_settings_set`, `packages_set_enabled`; `engine_features` says what each is for and what it costs).";
    replaceAll(text, "{{BASE_SETTINGS}}", base);
}

std::string aiGuideSection(const AiGuideFacts& facts) {
    std::string s;
    s += kAiGuideBegin;
    s += "\n<!-- Kept up to date by the Multi Engine editor (project open, packages, game type). Do not edit between the markers: "
         "write your notes outside them. -->\n";
    s += "## Engine and packages (generated)\n\n";
    s += "- Multi Engine " + facts.engineVersion + ". Game type **" + gameTypeName(facts.gameType) + "**, start mode **" +
         startModeName(facts.startMode) + "**" +
         (facts.playStartMode != facts.startMode ? std::string(", in play mode (F5) **") + startModeName(facts.playStartMode) + "**" : std::string()) +
         " (Project Settings > Player).\n";
    if (facts.engineLogo)
        s += "- The engine's license wants its logo in every published game. The start screen shows it (Project Settings > Player > Start screen): leave it on (`manual/19-engine-logo`).\n";
    else
        s += "- The engine's license wants its logo in every published game. The start screen is **off** here (Project Settings > Player), so the main menu\n"
             "  has to show it (without a menu: another place every player sees; credits are not enough). `packages_import_sample`: me.ui, \"Engine Logo\".\n"
             "  Keep it easy to see and unchanged, and tell the user when it is missing. Details: `manual/19-engine-logo`.\n";
    s += "- Packages this project uses: only their API exists for it. Others are switched on in Project Settings > Packages "
         "(`packages_set_enabled`).\n\n";
    s += "| Package | What it is for | Docs (`docs_read`) |\n|---|---|---|\n";
    for (const AiGuidePackage& p : facts.packages) {
        std::string docs;
        for (size_t i = 0; i < p.docs.size() && i < 3; ++i) docs += (docs.empty() ? "" : ", ") + std::string("`") + p.docs[i] + "`";
        std::string purpose = p.purpose;
        for (char& ch : purpose)
            if (ch == '|' || ch == '\n') ch = ' ';
        s += "| `" + p.id + "` " + p.name + " | " + purpose + " | " + docs + " |\n";
    }
    s += "\n";
    s += "- API map: `Library/AI/api-overview.md`, one line per type of these packages (the editor refreshes it; tool: `api_overview`).\n";
    s += "- What the engine can do (graphics, performance, packages), what of it is on here, what is missing and what it costs: `engine_features`. "
         "Worth a look\n  when you set up the look, the speed or the graphics menu of the game. Take what fits, leave the rest.\n";
    s += "- Without the editor (the engine folder is `MultiEngineDir` in `Library/Engine.props`), in the project folder:\n"
         "  `dotnet <engine>/bin/tools/Engine.Tools.dll api <name or words>` (a type with its members and examples, or matching "
         "members), `... api-overview [package]`, `... docs list`, `... docs read <id>`.\n";
    s += "- **Do not guess the engine's API.** Before using a type or method that the project does not use yet, check it "
         "(`csharp_api_search` / `api_overview`, or `Engine.Tools api`).\n";
    s += kAiGuideEnd;
    s += "\n";
    return s;
}

std::string mergeAiGuideSection(const std::string& text, const std::string& section) {
    const size_t begin = text.find(kAiGuideBegin);
    const size_t end = begin == std::string::npos ? std::string::npos : text.find(kAiGuideEnd, begin);
    if (begin != std::string::npos && end != std::string::npos) {
        size_t after = end + std::strlen(kAiGuideEnd);
        if (after < text.size() && text[after] == '\r') ++after;
        if (after < text.size() && text[after] == '\n') ++after;
        return text.substr(0, begin) + section + text.substr(after);
    }
    // a project from before the markers: added at the end, nothing removed
    std::string out = text;
    if (!out.empty() && out.back() != '\n') out += '\n';
    return out + "\n" + section;
}

bool updateAiGuide(const fs::path& projectRoot, const AiGuideFacts& facts, std::string* error) {
    const fs::path file = projectRoot / "AGENTS.md";
    std::error_code ec;
    if (!fs::exists(file, ec)) return false;
    std::string text;
    if (!readText(file, text)) {
        if (error) *error = "cannot read " + file.string();
        return false;
    }
    // the file's own line ends: a CRLF file stays CRLF
    const bool crlf = text.find("\r\n") != std::string::npos;
    std::string section = aiGuideSection(facts);
    if (crlf) replaceAll(section, "\n", "\r\n");
    const std::string merged = mergeAiGuideSection(text, section);
    if (merged == text) return false;
    if (!writeText(file, merged)) {
        if (error) *error = "cannot write " + file.string();
        return false;
    }
    return true;
}

bool updateScriptsFramework(const fs::path& propsFile, int major, std::string* from, std::string* error) {
    std::string text;
    if (!readText(propsFile, text)) return false;
    static const std::regex pattern("<TargetFramework>\\s*(net(\\d+)\\.0)\\s*</TargetFramework>");
    std::smatch match;
    if (!std::regex_search(text, match, pattern) || std::atoi(match[2].str().c_str()) >= major) return false;
    const std::string old = match[1];
    text.replace(static_cast<size_t>(match.position(1)), old.size(), "net" + std::to_string(major) + ".0");
    if (!writeText(propsFile, text)) {
        if (error) *error = "cannot write " + propsFile.string();
        return false;
    }
    if (from) *from = old;
    return true;
}

bool createProject(const fs::path& engineDir, const fs::path& parentFolder, const std::string& name, GameType gameType, Project& out,
                   std::string* error, std::string_view presetId) {
    const fs::path templ = engineDir / "templates" / "project";
    const fs::path root = parentFolder / name;
    std::error_code ec;
    if (name.empty()) {
        if (error) *error = "empty project name";
        return false;
    }
    if (!fs::is_directory(templ, ec)) {
        if (error) *error = "template not found: " + templ.string();
        return false;
    }
    if (fs::exists(root, ec) && !fs::is_empty(root, ec)) {
        if (error) *error = "folder is not empty: " + root.string();
        return false;
    }
    std::string presetError;
    const std::vector<ProjectPreset> presets = loadProjectPresets(engineDir, &presetError);
    const ProjectPreset* preset = findProjectPreset(presets, presetId);
    ProjectSettings settings;
    settings.player.gameType = gameType;
    if (!preset) {
        if (error) *error = presets.empty() ? presetError : "unknown preset '" + std::string(presetId) + "' (" + projectPresetIds(presets) + ")";
        return false;
    }
    if (!applyProjectPreset(*preset, settings, error)) return false;
    const std::string ns = toIdentifier(name);
    // {{ID:Assets/...}} in the template: the asset id of another of its files (the scene's volume profile). Every
    // project gets ids of its own, written to the files' .meta below.
    std::map<std::string, AssetId> ids;
    auto fillAssetIds = [&](std::string& text) {
        static constexpr std::string_view kOpen = "{{ID:";
        for (size_t at = text.find(kOpen); at != std::string::npos; at = text.find(kOpen, at)) {
            const size_t end = text.find("}}", at);
            if (end == std::string::npos) break;
            AssetId& id = ids[text.substr(at + kOpen.size(), end - at - kOpen.size())];
            if (id == 0) id = AssetDatabase::newId();
            text.replace(at, end + 2 - at, AssetDatabase::idToString(id));
        }
    };

    for (auto it = fs::recursive_directory_iterator(templ, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const fs::path rel = it->path().lexically_relative(templ);
        fs::path target = root / rel;
        if (rel == "gitignore.txt") target = root / ".gitignore";
        if (rel == "gitattributes.txt") target = root / ".gitattributes";
        if (it->is_directory()) {
            fs::create_directories(target, ec);
            continue;
        }
        if (!isTextTemplate(it->path())) {
            fs::create_directories(target.parent_path(), ec);
            fs::copy_file(it->path(), target, fs::copy_options::overwrite_existing, ec);
            continue;
        }
        std::string text;
        if (!readText(it->path(), text)) continue;
        if (rel == "AGENTS.md" || rel == "CLAUDE.md") fillAiGuide(text, name, gameType, preset);
        replaceAll(text, "{{NAME}}", name);
        replaceAll(text, "{{NAMESPACE}}", ns);
        fillAssetIds(text);
        if (!writeText(target, text)) {
            if (error) *error = "cannot write " + target.string();
            return false;
        }
    }
    if (ec) {
        if (error) *error = ec.message();
        return false;
    }
    for (const auto& [asset, id] : ids) {
        const fs::path file = root / asset;
        const char* type = AssetDatabase::typeName(AssetDatabase::typeFromExtension(file));
        if (!scene::writeJson(fs::path(file) += ".meta", nlohmann::json{{"guid", AssetDatabase::idToString(id)}, {"type", type}}, error)) return false;
    }
    if (!applyProjectPresetFiles(*preset, root, error)) return false;
    writeText(root / (name + ".sln"), makeSolution());
    fs::create_directories(root / "Assets" / "Models", ec);
    fs::create_directories(root / "Assets" / "Prefabs", ec);

    out = Project{};
    out.name = name;
    out.root = root;
    out.settings = std::move(settings);
    // The default map: the template's main scene, one world shared by everybody.
    const AssetId mapId = AssetDatabase::newId();
    const fs::path mapFile = root / "Assets" / "Maps" / "Main.map";
    fs::create_directories(mapFile.parent_path(), ec);
    if (!MapDefinition::fromScene("Main", "Assets/Scenes/Main.scene").save(mapFile, error) ||
        !scene::writeJson(fs::path(mapFile) += ".meta", nlohmann::json{{"guid", AssetDatabase::idToString(mapId)}, {"type", AssetDatabase::typeName(AssetType::Map)}}, error))
        return false;
    MapSettings maps;
    maps.maps = {mapId};
    maps.defaultMap = mapId;
    out.settings.set(maps);
    // ProjectSettings/: defaults, so the files are there to look at and commit
    return out.save(error) && out.saveSettings(error);
}

std::vector<fs::path> writeAiGuide(const fs::path& engineDir, const fs::path& projectRoot, const std::string& projectName, GameType gameType,
                                   std::string* error) {
    std::vector<fs::path> written;
    std::error_code ec;
    for (const char* name : {"AGENTS.md", "CLAUDE.md"}) {
        const fs::path target = projectRoot / name;
        if (fs::exists(target, ec)) continue;
        std::string text;
        if (!readText(engineDir / "templates" / "project" / name, text)) {
            if (error) *error = "template not found: " + (engineDir / "templates" / "project" / name).string();
            return written;
        }
        fillAiGuide(text, projectName, gameType);
        if (!writeText(target, text)) {
            if (error) *error = "cannot write " + target.string();
            return written;
        }
        written.push_back(target);
    }
    return written;
}

const char* scriptKindName(ScriptKind kind) {
    switch (kind) {
        case ScriptKind::Component: return "C# Component";
        case ScriptKind::ServerSystem: return "C# Server System";
        case ScriptKind::ClientSystem: return "C# Client System";
        case ScriptKind::Event: return "C# Event";
        case ScriptKind::EditorWindow: return "C# Editor Window";
        case ScriptKind::Inspector: return "C# Component Inspector";
        default: return "C# Message (RPC)";
    }
}

namespace {
const char* templateFile(ScriptKind kind) {
    switch (kind) {
        case ScriptKind::Component: return "Component.cs";
        case ScriptKind::ServerSystem: return "ServerSystem.cs";
        case ScriptKind::ClientSystem: return "ClientSystem.cs";
        case ScriptKind::Event: return "Event.cs";
        case ScriptKind::EditorWindow: return "EditorWindow.cs";
        case ScriptKind::Inspector: return "Inspector.cs";
        default: return "Message.cs";
    }
}

// "Shared", "Server", "Client" or "" for a folder inside Scripts/.
std::string scriptArea(const Project& project, const fs::path& folder) {
    fs::path rel = folder.lexically_normal().lexically_relative(project.scriptsDir().lexically_normal());
    if (rel.empty() || *rel.begin() == "..") return {};
    std::string first = rel.begin()->string();
    return (first == "Shared" || first == "Server" || first == "Client" || first == "Editor") ? first : std::string();
}
}  // namespace

fs::path scriptFolderFor(const Project& project, ScriptKind kind, const fs::path& preferred) {
    const std::string area = scriptArea(project, preferred);
    switch (kind) {
        case ScriptKind::Component:
            return (area == "Shared" || area == "Server") ? preferred : project.scriptsDir() / "Shared";
        case ScriptKind::ServerSystem: return area == "Server" ? preferred : project.scriptsDir() / "Server";
        case ScriptKind::ClientSystem: return area == "Client" ? preferred : project.scriptsDir() / "Client";
        case ScriptKind::Event: return area.empty() || area == "Editor" ? project.scriptsDir() / "Shared" : preferred;  // any side
        case ScriptKind::EditorWindow:
        case ScriptKind::Inspector: return area == "Editor" ? preferred : project.scriptsDir() / "Editor";
        default: return area == "Shared" ? preferred : project.scriptsDir() / "Shared";
    }
}

std::string scriptNamespace(const Project& project, const fs::path& folder) {
    std::string ns = toIdentifier(project.name);
    std::string area = scriptArea(project, folder);
    if (area == "Server" || area == "Client" || area == "Editor") ns += "." + area;
    return ns;
}

bool createScript(const fs::path& engineDir, const Project& project, ScriptKind kind, const fs::path& folder,
                  const std::string& className, fs::path* created, std::string* error) {
    if (!isIdentifier(className)) {
        if (error) *error = "not a valid C# name: " + className;
        return false;
    }
    fs::path target = folder / (className + ".cs");
    std::error_code ec;
    if (fs::exists(target, ec)) {
        if (error) *error = "file already exists: " + target.string();
        return false;
    }
    std::string text;
    if (!readText(engineDir / "templates" / "scripts" / templateFile(kind), text)) {
        if (error) *error = "missing template " + std::string(templateFile(kind));
        return false;
    }
    replaceAll(text, "{{NAME}}", className);
    replaceAll(text, "{{NAMESPACE}}", scriptNamespace(project, folder));
    if (!writeText(target, text)) {
        if (error) *error = "cannot write " + target.string();
        return false;
    }
    if (created) *created = target;
    return true;
}

fs::path uniquePath(const fs::path& folder, const std::string& stem, const std::string& extension) {
    std::error_code ec;
    fs::path p = folder / (stem + extension);
    for (int i = 1; fs::exists(p, ec); ++i) p = folder / (stem + " " + std::to_string(i) + extension);
    return p;
}

}  // namespace me::editor
