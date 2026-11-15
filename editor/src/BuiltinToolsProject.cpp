// The editor's own tools for AI assistants, part 2: the project, packages, settings, C# scripts,
// the console, play mode, game builds, the scene view camera / screenshots, documentation and
// the C# API reference, and the tools written in C# with [EditorTool].
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <regex>

#include <SDL3/SDL_video.h>

#include "EditorApp.h"
#include "ProjectLayout.h"
#include "LogBuffer.h"
#include "me/core/Log.h"
#include "me/world/Builtins.h"

#ifdef ME_WITH_DOTNET
#include "me/scripting/ManagedModule.h"
#endif

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::string lowerCase(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string readText(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// A dotnet build line for an AI: the project folder and the "[...csproj]" tail removed, '/' in
// the path. "D:\Games\X\Scripts\Server\A.cs(12,5): error CS0103: ... [D:\Games\X\...\Game.Server.csproj]"
// -> "Scripts/Server/A.cs(12,5): error CS0103: ...".
std::string shortBuildMessage(std::string line, const fs::path& projectRoot) {
    std::string root = pathToUtf8(projectRoot.lexically_normal());
    while (!root.empty() && (root.back() == '\\' || root.back() == '/')) root.pop_back();
    if (!root.empty()) {
        const std::string lowerRoot = lowerCase(root);
        for (size_t at; (at = lowerCase(line).find(lowerRoot)) != std::string::npos;) {
            size_t end = at + root.size();
            if (end < line.size() && (line[end] == '\\' || line[end] == '/')) ++end;
            line.erase(at, end - at);
        }
    }
    if (!line.empty() && line.back() == ']') {
        const size_t open = line.rfind(" [");
        if (open != std::string::npos && line.find(".csproj", open) != std::string::npos) line.erase(open);
    }
    const size_t pathEnd = std::min(line.find('('), line.find(": "));
    for (size_t i = 0; i < std::min(pathEnd, line.size()); ++i)
        if (line[i] == '\\') line[i] = '/';
    return line;
}

// Entities per component in a world, by short component name ("Transform", "Game.Shared.Enemy" -> "Enemy").
std::map<std::string, int64_t> componentCounts(World& world) {
    const ComponentRegistry& reg = world.registry();
    std::vector<int64_t> counts(reg.count(), 0);
    world.forEachEntity([&](EntityId e) {
        if (const auto* cs = world.componentsOf(e))
            for (ComponentId c : *cs)
                if (c < counts.size()) ++counts[c];
    });
    std::map<std::string, int64_t> out;
    for (size_t i = 0; i < counts.size(); ++i) {
        if (!counts[i]) continue;
        const std::string& full = reg.get(static_cast<ComponentId>(i)).name;
        const size_t dot = full.rfind('.');
        out[dot == std::string::npos ? full : full.substr(dot + 1)] += counts[i];
    }
    return out;
}

// Repeated log lines once, with how often: "Spawned goblin (x12)".
std::vector<std::string> collapseRepeats(const std::vector<std::string>& lines) {
    std::vector<std::string> order;
    std::map<std::string, int> count;
    for (const std::string& l : lines)
        if (count[l]++ == 0) order.push_back(l);
    std::vector<std::string> out;
    for (const std::string& l : order) out.push_back(count[l] > 1 ? l + " (x" + std::to_string(count[l]) + ")" : l);
    return out;
}

const char* levelName(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "debug";
        case LogLevel::Info: return "info";
        case LogLevel::Warn: return "warning";
        case LogLevel::Error:
        default: return "error";
    }
}

// ---- documentation sources: the manual, package manuals, the README

struct DocPage {
    std::string id;     // "manual/02-scripting", "packages/me.physics/index", "readme"
    std::string title;  // first "# " line
    fs::path file;
};

std::string firstHeading(const fs::path& file) {
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);)
        if (line.rfind("# ", 0) == 0) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return line.substr(2);
        }
    return pathToUtf8(file.stem());
}

std::vector<DocPage> docPages(const fs::path& engineDir, const std::string& language) {
    std::vector<DocPage> pages;
    std::error_code ec;
    auto addFolder = [&](const fs::path& base, const std::string& prefix) {
        fs::path folder = base / language;
        if (!fs::is_directory(folder, ec)) folder = base / "en";
        if (!fs::is_directory(folder, ec)) return;
        std::vector<fs::path> files;
        for (const auto& e : fs::directory_iterator(folder, ec))
            if (e.path().extension() == ".md") files.push_back(e.path());
        std::sort(files.begin(), files.end());
        for (const fs::path& f : files) pages.push_back({prefix + pathToUtf8(f.stem()), firstHeading(f), f});
    };
    addFolder(engineDir / "docs" / "tutorials", "tutorials/");
    addFolder(engineDir / "docs" / "manual", "manual/");
    for (const PackageManifest& m : PackageCatalog::instance().packages())
        if (!m.folder.empty()) addFolder(m.folder / "Documentation~", "packages/" + m.id + "/");
    if (fs::exists(engineDir / "README.md", ec)) pages.push_back({"readme", "Engine overview (README)", engineDir / "README.md"});
    return pages;
}

// ---- C# API reference from the XML documentation files next to the assemblies

struct ApiMember {
    std::string id;       // "T:MultiEngine.World", "M:MultiEngine.World.Get``1(MultiEngine.EntityId)"
    std::string name;     // "MultiEngine.World.Get<T>(EntityId)" (readable)
    std::string text;     // summary, parameters, returns, remarks
    std::string example;  // <example> code
    std::string assembly;
};

std::string decodeEntities(std::string s) {
    static const std::pair<const char*, const char*> kEntities[] = {{"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&amp;", "&"}};
    for (const auto& [from, to] : kEntities) {
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::string::npos) {
            s.replace(pos, std::strlen(from), to);
            pos += std::strlen(to);
        }
    }
    return s;
}

std::string shortCref(std::string cref) {
    if (cref.size() > 2 && cref[1] == ':') cref = cref.substr(2);
    const size_t paren = cref.find('(');
    std::string head = paren == std::string::npos ? cref : cref.substr(0, paren);
    const size_t dot = head.rfind('.');
    return dot == std::string::npos ? head : head.substr(dot + 1);
}

// XML doc fragment -> plain text (see/paramref/c become text, other tags disappear).
std::string xmlToText(const std::string& xml) {
    static const std::regex see(R"re(<(?:see|seealso)\s+cref="([^"]+)"\s*/>)re");
    static const std::regex seeLang(R"re(<see\s+langword="([^"]+)"\s*/>)re");
    static const std::regex paramref(R"re(<(?:paramref|typeparamref)\s+name="([^"]+)"\s*/>)re");
    static const std::regex tag(R"re(<[^>]+>)re");
    static const std::regex spaces(R"re([ \t\r\n]+)re");
    std::string out;
    std::string rest = xml;
    std::smatch m;
    while (std::regex_search(rest, m, see)) {
        out += m.prefix().str() + shortCref(m[1].str());
        rest = m.suffix().str();
    }
    out += rest;
    out = std::regex_replace(out, seeLang, "$1");
    out = std::regex_replace(out, paramref, "$1");
    out = std::regex_replace(out, std::regex("<c>|</c>"), "`");
    out = std::regex_replace(out, tag, "");
    out = std::regex_replace(out, spaces, " ");
    out = decodeEntities(out);
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string between(const std::string& s, const std::string& open, const std::string& close, size_t from = 0, size_t* end = nullptr) {
    const size_t a = s.find(open, from);
    if (a == std::string::npos) return {};
    const size_t b = s.find(close, a + open.size());
    if (b == std::string::npos) return {};
    if (end) *end = b + close.size();
    return s.substr(a + open.size(), b - a - open.size());
}

std::string readableName(std::string id) {
    if (id.size() > 2 && id[1] == ':') id = id.substr(2);
    // generic arity markers: Get``1 -> Get<T>, List`1 -> List<T>
    id = std::regex_replace(id, std::regex("``\\d"), "<T>");
    id = std::regex_replace(id, std::regex("`\\d"), "<T>");
    id = std::regex_replace(id, std::regex("\\{[^}]*\\}"), "<T>");
    // parameter types without their namespaces
    const size_t paren = id.find('(');
    if (paren != std::string::npos) {
        std::string params = id.substr(paren);
        params = std::regex_replace(params, std::regex("[A-Za-z_][A-Za-z0-9_]*\\."), "");
        id = id.substr(0, paren) + params;
    }
    return id;
}

// Example code as written in the /// comment: without \r, the comment's indentation and empty edges.
std::string dedent(const std::string& code) {
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos <= code.size()) {
        size_t end = code.find('\n', pos);
        if (end == std::string::npos) end = code.size();
        std::string line = code.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
        pos = end + 1;
    }
    while (!lines.empty() && lines.front().find_first_not_of(" \t") == std::string::npos) lines.erase(lines.begin());
    while (!lines.empty() && lines.back().find_first_not_of(" \t") == std::string::npos) lines.pop_back();
    size_t indent = std::string::npos;
    for (const std::string& l : lines)
        if (const size_t first = l.find_first_not_of(" \t"); first != std::string::npos) indent = std::min(indent, first);
    std::string out;
    for (const std::string& l : lines) out += (l.size() > indent && indent != std::string::npos ? l.substr(indent) : std::string()) + "\n";
    return out;
}

std::vector<ApiMember> parseXmlDocs(const fs::path& file) {
    std::vector<ApiMember> out;
    const std::string xml = readText(file);
    const std::string assembly = pathToUtf8(file.stem());
    size_t pos = 0;
    while ((pos = xml.find("<member name=\"", pos)) != std::string::npos) {
        const size_t nameStart = pos + 14;
        const size_t nameEnd = xml.find('"', nameStart);
        const size_t bodyStart = xml.find('>', nameEnd);
        const size_t close = xml.find("</member>", bodyStart);
        if (nameEnd == std::string::npos || bodyStart == std::string::npos || close == std::string::npos) break;
        ApiMember m;
        m.id = decodeEntities(xml.substr(nameStart, nameEnd - nameStart));
        m.name = readableName(m.id);
        m.assembly = assembly;
        const std::string body = xml.substr(bodyStart + 1, close - bodyStart - 1);
        std::string text = xmlToText(between(body, "<summary>", "</summary>"));
        size_t at = 0, end = 0;
        for (;;) {
            const size_t p = body.find("<param name=\"", at);
            if (p == std::string::npos) break;
            const size_t q = body.find('"', p + 13);
            const std::string param = body.substr(p + 13, q - p - 13);
            const std::string desc = xmlToText(between(body, ">", "</param>", q, &end));
            text += "\n  " + param + ": " + desc;
            at = end ? end : q;
        }
        if (std::string r = xmlToText(between(body, "<returns>", "</returns>")); !r.empty()) text += "\n  returns: " + r;
        if (std::string r = xmlToText(between(body, "<remarks>", "</remarks>")); !r.empty()) text += "\n  " + r;
        m.text = text;
        m.example = dedent(decodeEntities(between(body, "<code>", "</code>")));
        out.push_back(std::move(m));
        pos = close;
    }
    return out;
}

const char* kindName(const std::string& id) {
    if (id.size() < 2) return "";
    switch (id[0]) {
        case 'T': return "type";
        case 'M': return "method";
        case 'P': return "property";
        case 'F': return "field";
        case 'E': return "event";
        default: return "";
    }
}

}  // namespace

// ============================================================================ play_run

void EditorApp::updatePlayWatches() {
    if (playWatches_.empty()) return;
    for (size_t i = 0; i < playWatches_.size();) {
        PlayWatch& w = playWatches_[i];
        std::string reason;
        if (!session_) {
            reason = "play mode stopped";
        } else {
            // new console lines: errors and the log condition
            LogBuffer::instance().forEach([&](const LogBuffer::Line& line) {
                if (line.seq <= w.checkedSeq || !reason.empty()) return;
                w.checkedSeq = line.seq;
                if (w.stopOnError && line.level == LogLevel::Error) reason = "error";
                else if (!w.untilLog.empty() && lowerCase(line.text).find(w.untilLog) != std::string::npos) reason = "untilLog";
            });
            if (reason.empty() && !w.untilComponent.empty()) {
                try {
                    World& world = toolWorld(w.untilWorld);
                    const auto counts = componentCounts(world);
                    std::string want = w.untilComponent;
                    if (const size_t dot = want.rfind('.'); dot != std::string::npos) want = want.substr(dot + 1);
                    for (const auto& [name, n] : counts)
                        if (lowerCase(name) == lowerCase(want) && n >= w.untilCount) reason = "untilComponent";
                } catch (const ToolError&) {
                    reason = "world '" + w.untilWorld + "' does not exist";
                }
            }
            if (reason.empty() && session_->time() - w.startTime >= w.seconds) reason = "time";
            if (reason.empty() && std::chrono::steady_clock::now() > w.wallDeadline) reason = paused_ ? "paused" : "too slow (wall clock limit)";
        }
        if (reason.empty()) {
            ++i;
            continue;
        }
        PlayWatch done = std::move(w);
        playWatches_.erase(playWatches_.begin() + static_cast<std::ptrdiff_t>(i));
        finishPlayWatch(done, reason);
    }
}

void EditorApp::finishPlayWatch(PlayWatch& w, const std::string& reason) {
    json out{{"stoppedBecause", reason}};
    std::vector<std::string> errors, warnings, info;
    LogBuffer::instance().forEach([&](const LogBuffer::Line& line) {
        if (line.seq <= w.logAfter) return;
        std::string text = line.text.size() > 400 ? line.text.substr(0, 400) + "..." : line.text;
        if (line.level == LogLevel::Error) errors.push_back(std::move(text));
        else if (line.level == LogLevel::Warn) warnings.push_back(std::move(text));
        else if (line.level == LogLevel::Info) info.push_back(std::move(text));
    });
    errors = collapseRepeats(errors);
    warnings = collapseRepeats(warnings);
    info = collapseRepeats(info);
    if (errors.size() > 20) errors.resize(20);
    if (warnings.size() > 20) warnings.resize(20);
    if (info.size() > static_cast<size_t>(w.maxLogLines)) info.erase(info.begin(), info.end() - w.maxLogLines);
    out["errors"] = errors;
    if (!warnings.empty()) out["warnings"] = warnings;
    if (!info.empty()) out["log"] = info;
    out["lastConsoleSeq"] = LogBuffer::instance().lastSeq();

    if (session_) {
        out["seconds"] = session_->time() - w.startTime;
        out["time"] = session_->time();
        MapInstance* viewed = viewedInstance();
        json worlds{{"server", viewed ? viewed->world().entityCount() : 0}};
        for (int i = 0; i < session_->clientCount(); ++i) worlds["client" + std::to_string(i)] = session_->client(i).world().entityCount();
        out["entities"] = worlds;
        // components whose entity count changed on the server ("Enemy": "3 -> 5")
        const auto after = viewed ? componentCounts(viewed->world()) : std::map<std::string, int64_t>{};
        json changed = json::object();
        for (const auto& [name, n] : after) {
            const auto it = w.countsBefore.find(name);
            const int64_t before = it == w.countsBefore.end() ? 0 : it->second;
            if (before != n) changed[name] = std::to_string(before) + " -> " + std::to_string(n);
        }
        for (const auto& [name, n] : w.countsBefore)
            if (!after.count(name)) changed[name] = std::to_string(n) + " -> 0";
        if (!changed.empty()) out["serverComponentsChanged"] = changed;
        if (w.stopPlayAfter) stopPlay();
    }
    out["playing"] = session_ != nullptr;
    ToolResult r = ToolResult::json(out);
    w.reply.finish(std::move(r));
}

// ============================================================================ project

void EditorApp::registerProjectTools() {
    tools_.add({
        .name = "project_info",
        .title = "Project and editor state",
        .description =
            "Where things stand: the open project (name, folder, startup scene, maps, game type: multiplayer / singleplayer / both, "
            "start mode), the scene being edited (file, unsaved changes, "
            "entity count, selection), play mode, the C# script build, enabled packages and the game build. Call it first.",
        .readOnly = true,
        .handler =
            [this](const ToolArgs&, ToolCall&) {
                json out;
                out["engineVersion"] = kEngineVersion;
                out["engineFolder"] = pathToUtf8(options_.engineDir);
                out["editorLanguage"] = language();
                if (!projectOpen_) {
                    out["projectOpen"] = false;
                    out["recentProjects"] = settings_.recentProjects;
                    out["hint"] = "The editor shows the project hub: open a project with project_open.";
                    return ToolResult::json(out);
                }
                out["projectOpen"] = true;
                json mapNames = json::array();
                for (const MapDefinition& m : projectMaps().maps()) mapNames.push_back(m.name);
                const MapDefinition* defaultMap = projectMaps().defaultMap();
                out["project"] = {{"name", project_.name}, {"folder", pathToUtf8(project_.root)}, {"startupScene", startupScenePath()},
                                  {"maps", mapNames}, {"defaultMap", defaultMap ? defaultMap->name : std::string()},
                                  // Player > Game type and Start mode: where the server runs, how the client starts
                                  {"gameType", gameTypeName(project_.settings.player.gameType)},
                                  {"startMode", startModeName(project_.settings.player.startMode)}};
                json sceneInfo{{"file", edit_.file().empty() ? json(nullptr) : json(relativePath(edit_.file()))},
                               {"unsavedChanges", edit_.dirty()},
                               {"entities", edit_.world().entityCount()},
                               {"canUndo", edit_.canUndo()}};
                if (selected_ != kInvalidEntity && !inspectAsset_) sceneInfo["selectedEntity"] = selected_;
                if (inspectAsset_ && !selectedAsset_.empty()) sceneInfo["selectedFile"] = relativePath(selectedAsset_);
                out["scene"] = std::move(sceneInfo);
                json play{{"running", session_ != nullptr}};
                if (session_) {
                    play["paused"] = paused_;
                    play["clients"] = session_->clientCount();
                    play["time"] = session_->time();
                    play["viewedWorld"] = viewedPlayWorld_ == 0 ? std::string("server") : "client" + std::to_string(viewedPlayWorld_ - 1);
                } else {
                    play["clientsOnStart"] = playSettings_.clientCount;
                }
                out["playMode"] = std::move(play);
                json scripts{{"building", buildState_.load() == 1}, {"lastBuildFailed", lastBuildFailed_}, {"outdated", scriptsOutdated()}};
#ifdef ME_WITH_DOTNET
                scripts["csharpLoaded"] = managedModule_ != nullptr;
#else
                scripts["csharpLoaded"] = false;
#endif
                out["scripts"] = std::move(scripts);
                json enabled = json::array();
                for (const std::string& id : packages_.enabledIds()) enabled.push_back(id);
                out["enabledPackages"] = std::move(enabled);
                out["gameBuild"] = {{"building", gameBuildState_.load() == 1}, {"runningProcesses", running_.size()}};
                out["folders"] = {{"Assets", "content only (never C#): Scenes/, Prefabs/, Models/, Textures/, Materials/, Shaders/, Animations/, Audio/, Data/"},
                                  {"Scripts/Shared", "C# components, messages, events (server + client) -> Game.Shared.dll"},
                                  {"Scripts/Server", "C# server systems -> Game.Server.dll"},
                                  {"Scripts/Client", "C# client systems -> Game.Client.dll"},
                                  {"Scripts/Editor", "C# editor extensions (MultiEngine.Editor: windows, menu items, inspectors) -> Game.Editor.dll, editor only"},
                                  {"Packages/<id>", "packages: package.json, Scripts/<Shared|Server|Client|Editor>, Native/"},
                                  {"ProjectSettings", "project settings (project_settings_get / _set)"}};
                out["layoutRule"] = "C# goes only into the four Scripts/ areas, content only into Assets/. The file tools refuse other places "
                                    "and name the right one.";
                return ToolResult::json(out);
            },
    });

    tools_.add({
        .name = "project_list_recent",
        .title = "Recent projects",
        .description = "Game projects opened in this editor before (folders), most recent first.",
        .readOnly = true,
        .handler = [this](const ToolArgs&, ToolCall&) { return ToolResult::json({{"projects", settings_.recentProjects}}); },
    });

    tools_.add({
        .name = "project_open",
        .title = "Open project",
        .description = "Opens a game project folder (the one with the .meproject file) in the editor, closing the current one. "
                       "Takes a few seconds (C# is loaded, scripts may build).",
        .input = ToolSchema()
                     .string("folder", "Project folder (absolute path)", true)
                     .choice("unsaved", "If the open scene has unsaved changes: 'fail' (default), 'save' or 'discard'", {"fail", "save", "discard"}),
        .destructive = true,
        .timeoutSeconds = 180,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                const fs::path folder = pathFromUtf8(args.string("folder"));
                std::error_code ec;
                if (!fs::exists(folder, ec)) throw ToolError("The folder does not exist.");
                if (projectOpen_ && edit_.dirty()) {
                    const std::string unsaved = args.string("unsaved", "fail");
                    if (unsaved == "save") {
                        if (edit_.file().empty() || !saveScene()) throw ToolError("The current scene could not be saved: save it with scene_save first.");
                    } else if (unsaved != "discard") {
                        throw ToolError("The open scene has unsaved changes: call again with unsaved = 'save' or 'discard'.");
                    }
                }
                if (session_) stopPlay();
                if (!openProject(folder)) throw ToolError("The project could not be opened (see console_read).");
                return ToolResult::json({{"project", project_.name}, {"folder", pathToUtf8(project_.root)}});
            },
    });

    tools_.add({
        .name = "editor_quit",
        .title = "Close the editor",
        .description = "Closes the editor normally (like File > Exit): play mode stops, settings are saved and the next start shows "
                       "no 'did not close normally' recovery. Use it instead of killing the process, e.g. before rebuilding the engine. "
                       "Unsaved changes (the scene, scripts open in the code editor) need unsaved = 'save' or 'discard'.",
        .input = ToolSchema().choice("unsaved", "If there are unsaved changes: 'fail' (default), 'save' or 'discard'", {"fail", "save", "discard"}),
        .destructive = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                const std::string unsaved = args.string("unsaved", "fail");
                const bool sceneDirty = projectOpen_ && edit_.dirty();
                const bool scriptsDirty = codeEditor_.hasUnsaved();
                if ((sceneDirty || scriptsDirty) && unsaved != "save" && unsaved != "discard")
                    throw ToolError(std::string("Unsaved changes (") + (sceneDirty ? "the scene" : "") + (sceneDirty && scriptsDirty ? ", " : "") +
                                    (scriptsDirty ? "scripts in the code editor" : "") + "): call again with unsaved = 'save' or 'discard'.");
                if (unsaved == "save") {
                    if (sceneDirty && (edit_.file().empty() || !saveScene())) throw ToolError("The scene could not be saved: save it with scene_save first.");
                    if (scriptsDirty && !codeEditor_.saveAll()) throw ToolError("Scripts in the code editor could not be saved.");
                } else if (sceneDirty) {
                    edit_.resetHistory();  // discarded: nothing to recover next time
                }
                if (session_) stopPlay();
                quitAfter_ = 0.3f;  // the answer goes out first
                return ToolResult::json({{"closing", true}, {"saved", unsaved == "save" && (sceneDirty || scriptsDirty)}});
            },
    });

    tools_.add({
        .name = "packages_list",
        .title = "List packages",
        .description = "Engine and project packages (physics, rendering, database, netcode, ...): id, version, what it does and "
                       "whether this project uses it. Everything beyond the small core is a package.",
        .readOnly = true,
        .handler =
            [this](const ToolArgs&, ToolCall&) {
                json list = json::array();
                for (const PackageManifest& m : PackageCatalog::instance().packages()) {
                    json p{{"id", m.id},
                           {"name", m.displayName},
                           {"version", m.version},
                           {"category", m.category},
                           {"description", m.description},
                           {"runsIn", m.contextNames()},
                           {"source", m.source == PackageSource::Project ? "project" : "engine"}};
                    if (projectOpen_) p["enabled"] = packages_.enabled(m.id);
                    if (m.required) p["required"] = true;
                    list.push_back(std::move(p));
                }
                return ToolResult::json({{"packages", std::move(list)}});
            },
    });

    tools_.add({
        .name = "packages_set_enabled",
        .title = "Enable / disable package",
        .description = "Switches a package on or off for this project (saved in ProjectSettings/Packages.json). Applied a moment "
                       "later; play mode stops. Packages it depends on are switched on automatically.",
        .input = ToolSchema().string("id", "Package id, e.g. 'me.physics'", true).boolean("enabled", "On or off", true),
        .destructive = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                const std::string id = args.string("id");
                const PackageManifest* m = PackageCatalog::instance().find(id);
                if (!m) throw ToolError("No package '" + id + "' (packages_list shows them).");
                if (m->required) throw ToolError(id + " is required by the engine.");
                setPackageEnabled(id, args.boolean("enabled", true));
                return ToolResult::text(std::string("Package ") + id + (args.boolean("enabled", true) ? " enabled" : " disabled") +
                                        "; the editor applies it on the next frame.");
            },
    });

    tools_.add({
        .name = "project_settings_get",
        .title = "Get project settings",
        .description = "Project settings by section (Player, Network, Prediction, Physics, Rendering, Database, ...), as stored in "
                       "ProjectSettings/<Section>.json.",
        .input = ToolSchema().string("section", "One section (default: all)"),
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                json all = project_.settings.toJson();
                if (!args.has("section")) return ToolResult::json(all);
                const std::string section = args.string("section");
                for (const auto& [name, value] : all.items())
                    if (lowerCase(name) == lowerCase(section)) return ToolResult::json({{name, value}});
                std::string names;
                for (const auto& [name, value] : all.items()) names += (names.empty() ? "" : ", ") + name;
                throw ToolError("No section '" + section + "'. Sections: " + names);
            },
    });

    tools_.add({
        .name = "project_settings_set",
        .title = "Change project settings",
        .description = "Changes values of one project settings section (only the given keys; nested objects are merged). "
                       "The editor validates and applies them at once, like Edit > Project Settings. Packages are switched "
                       "with packages_set_enabled.",
        .input = ToolSchema()
                     .string("section", "Section, e.g. 'Network'", true)
                     .object("values", "Keys to change, e.g. {\"tickRate\": 30}", true),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                std::string section = args.string("section");
                const json& values = args.get("values");
                if (!values.is_object()) throw ToolError("'values' must be an object of keys to change.");
                json all = project_.settings.toJson();
                for (const auto& [name, value] : all.items())
                    if (lowerCase(name) == lowerCase(section)) section = name;
                if (section == "Packages") throw ToolError("Use packages_set_enabled for packages.");
                json merged = all.contains(section) ? all[section] : json::object();
                merged.merge_patch(values);
                project_.settings.fromJson(json{{section, merged}});
                saveProjectSettings();
                json after = project_.settings.toJson();
                return ToolResult::json({{section, after.contains(section) ? after[section] : merged}});
            },
    });
}

// ============================================================================ scripts, console, play mode, builds, view, docs

void EditorApp::registerPlayTools() {
    tools_.add({
        .name = "scripts_create",
        .title = "Create C# script",
        .description =
            "Creates a C# script from the engine's templates in the right folder: a component (data, [Component] struct), a server "
            "system or client system (behaviour), a network message, an event, or an editor extension (editor_window, inspector: "
            "Scripts/Editor, editor only). Then edit it with file_edit; the editor compiles it automatically. Read "
            "docs_read('manual/02-scripting') to learn the scripting model first.",
        .input = ToolSchema()
                     .choice("kind", "What to create", {"component", "server_system", "client_system", "message", "event", "editor_window", "inspector"}, true)
                     .string("name", "Class name, e.g. 'Health' or 'RespawnSystem'", true)
                     .string("folder", "Folder under Scripts/ (default: the right one for the kind)"),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                static const std::map<std::string, ScriptKind> kKinds = {{"component", ScriptKind::Component},
                                                                         {"server_system", ScriptKind::ServerSystem},
                                                                         {"client_system", ScriptKind::ClientSystem},
                                                                         {"message", ScriptKind::Message},
                                                                         {"event", ScriptKind::Event},
                                                                         {"editor_window", ScriptKind::EditorWindow},
                                                                         {"inspector", ScriptKind::Inspector}};
                auto it = kKinds.find(args.string("kind"));
                if (it == kKinds.end()) throw ToolError("kind must be component, server_system, client_system, message, event, editor_window or inspector");
                if (it->second == ScriptKind::EditorWindow || it->second == ScriptKind::Inspector) {
                    std::string error;
                    if (!ensureEditorScriptsProject(options_.engineDir, project_, &error)) throw ToolError(error);
                }
                const std::string name = args.string("name");
                if (!isIdentifier(name)) throw ToolError("'" + name + "' is not a valid C# class name.");
                fs::path preferred = args.has("folder") ? projectPath(args.string("folder"), false) : fs::path();
                const fs::path folder = scriptFolderFor(project_, it->second, preferred);
                std::error_code ec;
                fs::create_directories(folder, ec);
                fs::path created;
                std::string error;
                if (!createScript(options_.engineDir, project_, it->second, folder, name, &created, &error)) throw ToolError(error);
                return ToolResult::json({{"path", relativePath(created)}, {"content", readText(created)}});
            },
    });

    tools_.add({
        .name = "scripts_build",
        .title = "Build C# scripts",
        .description = "Compiles the game's C# scripts (dotnet build of the project's solution) and waits for the result: success, "
                       "or the compiler errors and warnings with file and line. On success new components appear at once. "
                       "To only find errors while writing code, csharp_check is much faster (no build).",
        .input = ToolSchema()
                     .boolean("wait", "Wait for the result (default true)")
                     .integer("maxWarnings", "Show at most this many warnings (default 20; errors are always shown)"),
        .timeoutSeconds = 600,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                requireProject();
                if (buildState_.load() != 1) startScriptBuild();
                if (buildState_.load() != 1) throw ToolError("The build could not start (see console_read).");
                if (!args.boolean("wait", true)) return ToolResult::text("Building...");
                const auto maxWarnings = static_cast<size_t>(std::clamp<int64_t>(args.integer("maxWarnings", 20), 0, 500));
                ToolReply reply = call.defer();
                afterScriptBuild_.push_back([this, reply, maxWarnings](bool ok) {
                    std::vector<std::string> raw;
                    {
                        std::lock_guard lock(buildMessagesMutex_);
                        raw = buildMessages_;
                    }
                    // dotnet repeats messages (once per project that includes the file): each once, errors first
                    std::vector<std::string> errors, warnings;
                    for (const std::string& line : raw) {
                        std::string m = shortBuildMessage(line, project_.root);
                        auto& list = m.find(": error ") != std::string::npos ? errors : warnings;
                        if (std::find(list.begin(), list.end(), m) == list.end()) list.push_back(std::move(m));
                    }
                    json out{{"ok", ok}, {"errors", errors}};
                    if (!warnings.empty()) {
                        const size_t total = warnings.size();
                        if (total > maxWarnings) warnings.resize(maxWarnings);
                        out["warnings"] = warnings;
                        if (total > maxWarnings) out["warningsNotShown"] = total - maxWarnings;
                    }
#ifdef ME_WITH_DOTNET
                    out["csharpLoaded"] = managedModule_ != nullptr;
#endif
                    if (ok) reply.finish(ToolResult::json(out));
                    else {
                        ToolResult r = ToolResult::json(out);
                        r.isError = true;
                        reply.finish(std::move(r));
                    }
                });
                return ToolResult{};
            },
    });

    // ---- C# without building: the code editor's language server (Roslyn) answers

    // Sends a request to the C# language server; the tool answers when the server does.
    auto languageServer = [this](ToolCall& call, const std::string& method, json params,
                                 std::function<ToolResult(const json& result)> format) {
        requireProject();
        ToolReply reply = call.defer();
        std::string why;
        const bool sent = codeEditor_.serverRequest(method, std::move(params), [reply, format](const json& result, const json* error) {
            if (error) {
                reply.finish(ToolResult::error("The C# language server failed: " + (error->is_object() ? error->value("message", error->dump()) : error->dump())));
                return;
            }
            try {
                reply.finish(format(result));
            } catch (const std::exception& e) {
                reply.finish(ToolResult::error(e.what()));
            }
        }, &why);
        if (!sent) reply.finish(ToolResult::error(why + " scripts_build still works (slower)."));
        return ToolResult{};
    };

    tools_.add({
        .name = "csharp_check",
        .title = "Check C# scripts",
        .description =
            "Compiler errors and warnings plus the engine's analyzer rules (MExxx: wrong handler shapes, messages sent the wrong "
            "way, state kept in systems, ...) for the game's scripts, in about a second and without building. Use it after "
            "every change to scripts; scripts_build is only needed to load the new code into the editor / play mode. "
            "Lines look like 'Scripts/Server/A.cs:12:5: error CS0103: ...'.",
        .input = ToolSchema()
                     .stringArray("paths", "Only these files (relative to the project); default: every script")
                     .choice("minSeverity", "Lowest severity shown (default 'warning')", {"error", "warning", "info"})
                     .integer("max", "At most this many lines (default 100; errors come first)"),
        .readOnly = true,
        .timeoutSeconds = 180,
        .handler =
            [this, languageServer](const ToolArgs& args, ToolCall& call) {
                requireProject();
                json params{{"minSeverity", args.string("minSeverity", "warning")}, {"max", std::clamp<int64_t>(args.integer("max", 100), 1, 2000)}};
                if (args.has("paths")) {
                    json paths = json::array();
                    for (const std::string& p : args.strings("paths")) paths.push_back(pathToUtf8(projectPath(p, true)));
                    params["paths"] = std::move(paths);
                }
                return languageServer(call, "multiEngine/check", std::move(params), [](const json& r) {
                    const int64_t errors = r.value("errors", int64_t{0}), warnings = r.value("warnings", int64_t{0});
                    std::string text = std::to_string(errors) + " error(s), " + std::to_string(warnings) + " warning(s) in " +
                                       std::to_string(r.value("files", int64_t{0})) + " file(s)";
                    if (r.contains("infos")) text += ", " + std::to_string(r.value("infos", int64_t{0})) + " info";
                    if (r.contains("note")) text += " (" + r.value("note", std::string()) + ")";
                    text += errors + warnings == 0 && !r.contains("infos") ? "." : ":";
                    for (const json& item : r.value("items", json::array())) text += "\n" + item.get<std::string>();
                    if (r.contains("notShown")) text += "\n... " + std::to_string(r.value("notShown", int64_t{0})) + " more (raise 'max' or pass 'paths')";
                    return ToolResult::text(text);
                });
            },
    });

    tools_.add({
        .name = "csharp_outline",
        .title = "Outline of a C# file",
        .description =
            "The types and members of a C# file (classes, components, fields, properties, methods with their parameters and "
            "attributes) with line ranges, without the method bodies: e.g. '20-35  public override void OnTick(float dt)'. "
            "Read it before a big file, then file_read only the lines you need (startLine / maxLines).",
        .input = ToolSchema()
                     .string("path", "Relative to the project, e.g. 'Scripts/Server/SpawnSystem.cs'", true)
                     .boolean("docs", "Add the first sentence of each /// summary (default false)"),
        .readOnly = true,
        .timeoutSeconds = 120,
        .handler =
            [this, languageServer](const ToolArgs& args, ToolCall& call) {
                const fs::path p = projectPath(args.string("path"), true);
                if (p.extension() != ".cs") throw ToolError("Not a C# file (.cs).");
                return languageServer(call, "multiEngine/outline", {{"path", pathToUtf8(p)}, {"docs", args.boolean("docs", false)}},
                                      [](const json& r) { return ToolResult::text(r.value("text", std::string())); });
            },
    });

    tools_.add({
        .name = "csharp_find",
        .title = "Find C# type or member",
        .description =
            "Where a type or member of the game's scripts is declared ('Spawner', 'SpawnSystem.OnTick') and, with "
            "references = true, every line that uses it (file:line: code). Works for the engine's API too ('World.Destroy' "
            "lists where the game calls it). More exact than files_search: it understands C#, so other things with the same "
            "name are not mixed in.",
        .input = ToolSchema()
                     .string("query", "A name, or Type.Member", true)
                     .boolean("references", "Also list the places that use it (default false)")
                     .integer("limit", "At most this many uses (default 50)"),
        .readOnly = true,
        .timeoutSeconds = 120,
        .handler =
            [languageServer](const ToolArgs& args, ToolCall& call) {
                return languageServer(call, "multiEngine/find",
                                      {{"query", args.string("query")}, {"references", args.boolean("references", false)},
                                       {"limit", std::clamp<int64_t>(args.integer("limit", 50), 1, 1000)}},
                                      [](const json& r) { return ToolResult::text(r.value("text", std::string())); });
            },
    });

    tools_.add({
        .name = "console_read",
        .title = "Read console",
        .description = "Lines of the editor console: engine, C# (Log.Info from game code) and build output. Each line has a "
                       "sequence number: pass the last one as 'after' to get only newer lines.",
        .input = ToolSchema()
                     .integer("after", "Only lines after this sequence number")
                     .choice("minLevel", "Lowest level (default 'info')", {"debug", "info", "warning", "error"})
                     .string("filter", "Only lines containing this text (case-insensitive)")
                     .integer("limit", "At most this many, the newest (default 100)"),
        .readOnly = true,
        .handler =
            [](const ToolArgs& args, ToolCall&) {
                const auto after = static_cast<uint64_t>(std::max<int64_t>(args.integer("after", 0), 0));
                const std::string level = args.string("minLevel", "info");
                const int minLevel = level == "debug" ? 0 : level == "warning" ? 2 : level == "error" ? 3 : 1;
                const std::string filter = lowerCase(args.string("filter", ""));
                const auto limit = static_cast<size_t>(std::clamp<int64_t>(args.integer("limit", 100), 1, 2000));
                std::vector<json> lines;
                uint64_t last = 0;
                LogBuffer::instance().forEach([&](const LogBuffer::Line& line) {
                    last = std::max(last, line.seq);
                    if (line.seq <= after || static_cast<int>(line.level) < minLevel) return;
                    if (!filter.empty() && lowerCase(line.text).find(filter) == std::string::npos) return;
                    lines.push_back({{"seq", line.seq}, {"level", levelName(line.level)}, {"text", line.text}});
                });
                if (lines.size() > limit) lines.erase(lines.begin(), lines.end() - static_cast<std::ptrdiff_t>(limit));
                return ToolResult::json({{"last", last}, {"lines", lines}});
            },
    });

    auto playStatus = [this] {
        json out{{"running", session_ != nullptr}};
        if (!session_) return out;
        json worlds = json::array({"server"});
        for (int i = 0; i < session_->clientCount(); ++i) worlds.push_back("client" + std::to_string(i));
        out["paused"] = paused_;
        out["time"] = session_->time();
        out["worlds"] = std::move(worlds);
        out["serverEntities"] = viewedInstance() ? viewedInstance()->world().entityCount() : 0;
        out["viewedWorld"] = viewedPlayWorld_ == 0 ? std::string("server") : "client" + std::to_string(viewedPlayWorld_ - 1);
        out["gameClient"] = gameClient_;
        return out;
    };

    tools_.add({
        .name = "play_start",
        .title = "Start play mode",
        .description =
            "Starts play mode: a server and N clients in the editor, connected through a simulated network, running the edited "
            "scene and the game's C# code (scripts are built first if they changed). Inspect the worlds with "
            "scene_list_entities(world='server'|'client0'), watch console_read, look with view_screenshot.",
        .input = ToolSchema().integer("clients", "Number of clients (default: as set in the editor)"),
        .timeoutSeconds = 600,
        .handler =
            [this, playStatus](const ToolArgs& args, ToolCall& call) {
                requireProject();
                if (session_) return ToolResult::json(playStatus());
                if (args.has("clients")) playSettings_.clientCount = static_cast<int>(std::clamp<int64_t>(args.integer("clients"), 0, 16));
                if (buildState_.load() != 1 && scriptsOutdated()) startScriptBuild();
                startPlay();
                if (session_) return ToolResult::json(playStatus());
                if (!playAfterBuild_) throw ToolError("Play mode could not start (see console_read).");
                ToolReply reply = call.defer();  // waiting for the script build
                afterScriptBuild_.push_back([this, reply, playStatus](bool ok) {
                    if (session_) reply.finish(ToolResult::json(playStatus()));
                    else reply.finish(ToolResult::error(ok ? "Play mode could not start (see console_read)."
                                                           : "The scripts did not compile, so play mode did not start: scripts_build shows the errors."));
                });
                return ToolResult{};
            },
    });

    tools_.add({
        .name = "play_stop",
        .title = "Stop play mode",
        .description = "Stops play mode. The edited scene comes back exactly as it was before Play.",
        .handler =
            [this](const ToolArgs&, ToolCall&) {
                requireProject();
                if (!session_) return ToolResult::text("Play mode was not running.");
                stopPlay();
                return ToolResult::text("Stopped.");
            },
    });

    tools_.add({
        .name = "play_status",
        .title = "Play mode status",
        .description = "Whether play mode runs, its worlds (server, client0, ...), time and pause state.",
        .readOnly = true,
        .handler = [playStatus](const ToolArgs&, ToolCall&) { return ToolResult::json(playStatus()); },
    });

    tools_.add({
        .name = "play_control",
        .title = "Pause / step / view",
        .description = "Controls running play mode: pause or resume, advance one frame while paused, change the time scale, "
                       "choose which world the Scene view and the Hierarchy show, and which client the Game view shows "
                       "(view_screenshot captures either).",
        .input = ToolSchema()
                     .boolean("paused", "Pause (true) or resume (false)")
                     .boolean("step", "Advance one frame (while paused)")
                     .number("timeScale", "Game speed, 1 = normal")
                     .string("view", "World in the Scene view: 'server' or 'client0', 'client1', ...")
                     .integer("gameClient", "Client in the Game view (0, 1, ...): its camera, and it gets the keyboard / mouse"),
        .handler =
            [this, playStatus](const ToolArgs& args, ToolCall&) {
                requireProject();
                if (!session_) throw ToolError("Play mode is not running (play_start).");
                if (args.has("paused")) paused_ = args.boolean("paused", paused_);
                if (args.boolean("step", false)) stepOnce_ = true;
                if (args.has("timeScale")) timeScale_ = static_cast<float>(std::clamp(args.number("timeScale"), 0.0, 10.0));
                if (args.has("view")) {
                    const std::string view = args.string("view");
                    if (view == "server") viewedPlayWorld_ = 0;
                    else if (view.rfind("client", 0) == 0 && std::atoi(view.c_str() + 6) < session_->clientCount())
                        viewedPlayWorld_ = 1 + std::atoi(view.c_str() + 6);
                    else throw ToolError("view must be 'server' or 'client0'..'client" + std::to_string(session_->clientCount() - 1) + "'");
                }
                if (args.has("gameClient")) {
                    const int64_t client = args.integer("gameClient");
                    if (client < 0 || client >= session_->clientCount())
                        throw ToolError("gameClient must be 0.." + std::to_string(session_->clientCount() - 1));
                    gameClient_ = static_cast<int>(client);
                }
                return ToolResult::json(playStatus());
            },
    });

    tools_.add({
        .name = "play_run",
        .title = "Run play mode and report",
        .description =
            "Runs play mode for a while and returns what happened in one answer: errors and warnings (repeats collapsed), the "
            "last log lines, entity counts of every world and which components appeared or disappeared on the server. Starts "
            "play mode first if needed (building the scripts) and resumes it when paused. Stops early when an error is "
            "logged (stopOnError), when a log line contains 'untilLog', or when 'untilComponent' exists on at least "
            "'untilCount' entities. Use it instead of polling play_status / console_read.",
        .input = ToolSchema()
                     .number("seconds", "Game time to run (default 5, at most 300)")
                     .string("untilLog", "Stop as soon as a log line contains this text (case-insensitive)")
                     .string("untilComponent", "Stop as soon as this many entities have this component (see untilCount)")
                     .integer("untilCount", "For untilComponent (default 1)")
                     .string("world", "World for untilComponent: 'server' (default), 'client0', ...")
                     .boolean("stopOnError", "Stop at the first error in the console (default true)")
                     .boolean("stop", "Stop play mode afterwards (default false: it keeps running for scene_list_entities etc.)")
                     .integer("clients", "Number of clients when play mode has to start")
                     .integer("logLines", "How many of the last log lines to return (default 30)"),
        .timeoutSeconds = 900,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                requireProject();
                PlayWatch watch;
                watch.seconds = std::clamp(args.number("seconds", 5.0), 0.05, 300.0);
                watch.untilLog = lowerCase(args.string("untilLog", ""));
                watch.untilComponent = args.string("untilComponent", "");
                watch.untilCount = std::max<int64_t>(args.integer("untilCount", 1), 1);
                watch.untilWorld = args.string("world", "server");
                watch.stopOnError = args.boolean("stopOnError", true);
                watch.stopPlayAfter = args.boolean("stop", false);
                watch.maxLogLines = static_cast<int>(std::clamp<int64_t>(args.integer("logLines", 30), 0, 500));
                watch.logAfter = watch.checkedSeq = LogBuffer::instance().lastSeq();
                watch.reply = call.defer();

                // starts watching once play mode runs (now, or after the script build)
                auto begin = [this](PlayWatch w) {
                    paused_ = false;
                    w.startTime = session_->time();
                    const double speed = std::max(static_cast<double>(timeScale_), 0.05);
                    w.wallDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<int64_t>((w.seconds / speed + 30.0) * 1000.0));
                    if (MapInstance* viewed = viewedInstance()) w.countsBefore = componentCounts(viewed->world());
                    playWatches_.push_back(std::move(w));
                };
                if (session_) {
                    begin(std::move(watch));
                    return ToolResult{};
                }
                if (args.has("clients")) playSettings_.clientCount = static_cast<int>(std::clamp<int64_t>(args.integer("clients"), 0, 16));
                if (buildState_.load() != 1 && scriptsOutdated()) startScriptBuild();
                startPlay();
                if (session_) {
                    begin(std::move(watch));
                    return ToolResult{};
                }
                if (!playAfterBuild_) {
                    watch.reply.finish(ToolResult::error("Play mode could not start (see console_read)."));
                    return ToolResult{};
                }
                afterScriptBuild_.push_back([this, begin, watch](bool ok) mutable {
                    if (session_) begin(std::move(watch));
                    else watch.reply.finish(ToolResult::error(ok ? "Play mode could not start (see console_read)."
                                                                 : "The scripts did not compile, so play mode did not start: scripts_build shows the errors."));
                });
                return ToolResult{};
            },
    });

    tools_.add({
        .name = "game_build",
        .title = "Build the game",
        .description =
            "Builds the game like File > Build: scripts, then a dedicated server folder and a client folder under Builds/<Platform>/ "
            "(Project Settings > Player > Game type: singleplayer builds only the client, which runs the server itself; both builds the "
            "client with a local server and the dedicated server). Waits for the result. With run = true it then starts the server "
            "(if the game has one) and the clients (separate processes).",
        .input = ToolSchema()
                     .boolean("run", "Start the server and clients afterwards (default false)")
                     .choice("platform", "Target platform (default: as set in Build Settings)", {"Windows", "Linux", "macOS"})
                     .boolean("serverOnly", "Only the dedicated server"),
        .timeoutSeconds = 1800,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                requireEditMode();
                if (gameBuildState_.load() == 1) throw ToolError("A game build is already running.");
                if (args.has("platform")) {
                    const std::string want = lowerCase(args.string("platform"));
                    const auto& platforms = gamePlatforms();
                    bool found = false;
                    for (size_t i = 0; i < platforms.size(); ++i)
                        if (lowerCase(platforms[i].name) == want) {
                            buildTarget_ = static_cast<int>(i);
                            found = true;
                        }
                    if (!found) throw ToolError("Unknown platform '" + args.string("platform") + "'.");
                }
                if (args.has("serverOnly")) serverOnlyBuild_ = args.boolean("serverOnly", false);
                if (edit_.dirty()) {  // the build takes what is on disk
                    if (edit_.file().empty()) throw ToolError("The scene is unsaved and has no file: scene_save with a path first.");
                    if (!saveScene()) throw ToolError("The scene could not be saved.");
                }
                startGameBuild(args.boolean("run", false));
                if (gameBuildState_.load() != 1 && !buildAfterScripts_) throw ToolError("The build did not start (see console_read).");
                ToolReply reply = call.defer();
                afterGameBuild_.push_back([this, reply](bool ok) {
                    if (!ok) {
                        reply.finish(ToolResult::error("The game build failed: " + (gameBuildError_.empty() ? std::string("see console_read") : gameBuildError_)));
                        return;
                    }
                    reply.finish(ToolResult::json({{"ok", true}, {"folder", pathToUtf8(project_.buildsDir())}, {"runningProcesses", running_.size()}}));
                });
                return ToolResult{};
            },
    });

    tools_.add({
        .name = "game_stop",
        .title = "Stop running game",
        .description = "Stops the game server and clients started by game_build(run = true) or Build And Run.",
        .handler =
            [this](const ToolArgs&, ToolCall&) {
                const size_t count = running_.size();
                stopGame();
                return ToolResult::text("Stopped " + std::to_string(count) + " process(es).");
            },
    });

    tools_.add({
        .name = "view_camera",
        .title = "Scene view camera",
        .description = "Reads or moves the editor's scene view camera (what the user and view_screenshot see in edit mode). "
                       "Give position and/or lookAt (metres; Y is up).",
        .input = ToolSchema().vec3("position", "Camera position").vec3("lookAt", "Point to look at"),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                if (args.has("position")) camera_.position = args.vec3("position");
                if (args.has("lookAt")) {
                    const Vec3 d = args.vec3("lookAt") - camera_.position;
                    const float len = std::sqrt(lengthSq(d));
                    if (len > 1e-4f) {
                        camera_.yaw = std::atan2(-d.x, -d.z);
                        camera_.pitch = std::clamp(std::asin(d.y / len), -1.55f, 1.55f);
                    }
                }
                const Vec3 f = camera_.forward();
                return ToolResult::json({{"position", {camera_.position.x, camera_.position.y, camera_.position.z}},
                                         {"forward", {f.x, f.y, f.z}},
                                         {"yaw", camera_.yaw},
                                         {"pitch", camera_.pitch}});
            },
    });

    tools_.add({
        .name = "view_screenshot",
        .title = "Screenshot of the scene or game view",
        .description =
            "A PNG picture of the Scene view (the edited scene, or the play mode world shown in it, from the editor's camera, "
            "without editor overlays) or of the Game view (view = 'game': what the player sees through the scene's camera entity; "
            "in play mode the camera of the client in the Game view). Scene view pictures can come from another camera "
            "(position/lookAt, restored afterwards) or frame an entity. Use it to check what you built.",
        .input = ToolSchema()
                     .choice("view", "'scene' (default) or 'game'", {"scene", "game"})
                     .integer("maxWidth", "Scale down to at most this width in pixels (default 1024)")
                     .vec3("position", "Camera position for this picture")
                     .vec3("lookAt", "Point to look at for this picture")
                     .integer("entity", "Frame this entity instead"),
        .readOnly = true,
        .timeoutSeconds = 20,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                requireProject();
                if (!window_ || (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED))
                    throw ToolError("The editor window is minimized: nothing is rendered.");
                ScreenshotJob job;
                job.maxWidth = static_cast<uint32_t>(std::clamp<int64_t>(args.integer("maxWidth", 1024), 64, 4096));
                job.game = args.string("view", "scene") == "game";
                const bool moves = args.has("position") || args.has("lookAt") || args.has("entity");
                if (job.game && moves) throw ToolError("position / lookAt / entity move the Scene view's camera: the Game view shows the scene's camera entity.");
                if (moves) {
                    job.restoreCamera = true;
                    job.savedCamera = camera_;
                    if (args.has("entity")) {
                        const auto e = static_cast<EntityId>(args.integer("entity"));
                        World* world = viewedWorld();
                        if (!world || !world->alive(e)) throw ToolError("No entity " + std::to_string(e) + " in the viewed world.");
                        const ComponentId tid = world->registry().idOf(kTransformName);
                        if (const auto* t = tid != kInvalidComponent ? static_cast<const Transform*>(world->get(tid, e)) : nullptr)
                            camera_.focus(t->position, 15.0f);
                        focusOn(e);
                    }
                    if (args.has("position")) camera_.position = args.vec3("position");
                    if (args.has("lookAt")) {
                        const Vec3 d = args.vec3("lookAt") - camera_.position;
                        const float len = std::sqrt(lengthSq(d));
                        if (len > 1e-4f) {
                            camera_.yaw = std::atan2(-d.x, -d.z);
                            camera_.pitch = std::clamp(std::asin(d.y / len), -1.55f, 1.55f);
                        }
                    }
                }
                job.reply = call.defer();
                screenshots_.push_back(std::move(job));
                return ToolResult{};
            },
    });

    tools_.add({
        .name = "docs_list",
        .title = "List documentation",
        .description = "Pages of the engine's manual and of every package's manual (how scripting works, components, systems, "
                       "networking, physics, rendering, database, ...). Read one with docs_read.",
        .input = ToolSchema().choice("language", "Language of the pages (default 'en')", {"en", "pl"}),
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                json list = json::array();
                for (const DocPage& p : docPages(options_.engineDir, args.string("language", "en"))) list.push_back({{"id", p.id}, {"title", p.title}});
                return ToolResult::json({{"pages", std::move(list)}});
            },
    });

    tools_.add({
        .name = "docs_read",
        .title = "Read documentation",
        .description = "One page of the documentation (Markdown), by id from docs_list, e.g. 'manual/02-scripting' or "
                       "'packages/me.physics/index'.",
        .input = ToolSchema().string("id", "Page id", true).choice("language", "Language (default 'en')", {"en", "pl"}),
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                const std::string id = args.string("id");
                for (const DocPage& p : docPages(options_.engineDir, args.string("language", "en")))
                    if (p.id == id || p.id == id + "/index" || lowerCase(p.id) == lowerCase(id)) return ToolResult::text(readText(p.file));
                throw ToolError("No page '" + id + "' (docs_list shows the ids).");
            },
    });

    tools_.add({
        .name = "csharp_api_search",
        .title = "Search the C# API",
        .description =
            "Searches the engine's C# API reference (Engine.Managed and the packages' assemblies: World, EntityId, systems, "
            "Net, events, physics, database, ...) by name or words of the description. With an exact type name "
            "(e.g. 'MultiEngine.World') it returns that type with all its members and examples.",
        .input = ToolSchema().string("query", "Words or a name, e.g. 'raycast', 'Instantiate', 'MultiEngine.ServerSystem'", true)
                     .integer("limit", "At most this many results (default 25)"),
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                static std::mutex cacheMutex;
                static std::vector<ApiMember> cache;
                static fs::file_time_type cacheStamp{};
                std::lock_guard lock(cacheMutex);
                std::error_code ec;
                std::vector<fs::path> files;
                fs::file_time_type stamp{};
                for (const auto& e : fs::directory_iterator(options_.managedDir, ec)) {
                    const std::string name = pathToUtf8(e.path().filename());
                    if (e.path().extension() == ".xml" && (name.rfind("Engine.Managed", 0) == 0 || name.rfind("MultiEngine.", 0) == 0)) {
                        files.push_back(e.path());
                        stamp = std::max(stamp, fs::last_write_time(e.path(), ec));
                    }
                }
                if (files.empty()) throw ToolError("No C# documentation files next to Engine.Managed.dll: build the engine with build.bat.");
                if (cache.empty() || stamp != cacheStamp) {
                    cache.clear();
                    for (const fs::path& f : files) {
                        auto members = parseXmlDocs(f);
                        cache.insert(cache.end(), std::make_move_iterator(members.begin()), std::make_move_iterator(members.end()));
                    }
                    cacheStamp = stamp;
                }
                const std::string query = args.string("query");
                const std::string q = lowerCase(query);
                // an exact type: the type and its members
                for (const ApiMember& t : cache) {
                    if (t.id.rfind("T:", 0) != 0) continue;
                    const std::string typeName = t.id.substr(2);
                    const size_t dot = typeName.rfind('.');
                    if (lowerCase(typeName) != q && lowerCase(typeName.substr(dot == std::string::npos ? 0 : dot + 1)) != q) continue;
                    std::string out = "type " + t.name + " (" + t.assembly + ")\n" + t.text + "\n";
                    if (!t.example.empty()) out += "\nExample:\n" + t.example + "\n";
                    out += "\nMembers:\n";
                    for (const ApiMember& m : cache) {
                        if (m.id.size() < 3 || m.id[0] == 'T') continue;
                        const std::string rest = m.id.substr(2);
                        if (rest.rfind(typeName + ".", 0) != 0 || rest.find('.', typeName.size() + 1) < rest.find('(')) continue;
                        out += "- " + std::string(kindName(m.id)) + " " + readableName(rest.substr(typeName.size() + 1)) + ": " + m.text + "\n";
                        if (!m.example.empty()) out += "  Example:\n" + m.example + "\n";
                    }
                    return ToolResult::text(out);
                }
                // words: every word in the name or the text, names first
                std::vector<std::string> words;
                for (size_t i = 0; i < q.size();) {
                    const size_t j = q.find(' ', i);
                    std::string w = q.substr(i, j == std::string::npos ? std::string::npos : j - i);
                    if (!w.empty()) words.push_back(w);
                    if (j == std::string::npos) break;
                    i = j + 1;
                }
                std::vector<std::pair<int, const ApiMember*>> hits;
                for (const ApiMember& m : cache) {
                    const std::string name = lowerCase(m.name);
                    const std::string text = lowerCase(m.text);
                    int score = 0;
                    bool all = true;
                    for (const std::string& w : words) {
                        if (name.find(w) != std::string::npos) score += 3;
                        else if (text.find(w) != std::string::npos) score += 1;
                        else all = false;
                    }
                    if (all && score > 0) hits.push_back({score + (m.id[0] == 'T' ? 1 : 0), &m});
                }
                std::stable_sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                const size_t limit = static_cast<size_t>(std::clamp<int64_t>(args.integer("limit", 25), 1, 200));
                std::string out;
                for (size_t i = 0; i < hits.size() && i < limit; ++i) {
                    const ApiMember& m = *hits[i].second;
                    std::string text = m.text;
                    if (text.size() > 300) text = text.substr(0, 300) + "...";
                    out += std::string(kindName(m.id)) + " " + m.name + "\n  " + text + "\n";
                }
                if (out.empty()) return ToolResult::text("Nothing found for '" + query + "'.");
                return ToolResult::text(std::to_string(hits.size()) + " found" + (hits.size() > limit ? " (showing " + std::to_string(limit) + ")" : "") + ":\n" + out);
            },
    });
}

// ============================================================================ C# tools ([EditorTool])

void EditorApp::registerManagedTools() {
    for (const std::string& name : managedTools_) tools_.remove(name);
    managedTools_.clear();
#ifdef ME_WITH_DOTNET
    std::string answerText;
    {
        std::lock_guard lock(managedMutex_);
        if (!managedModule_) return;
        answerText = managedModule_->packageRequest("me.editor.tools", R"({"op":"list"})");
    }
    const json answer = json::parse(answerText, nullptr, false);
    if (!answer.is_object() || !answer.value("ok", false)) {
        if (answer.is_object() && answer.contains("error")) logWarn("C# editor tools: {}", answer.value("error", std::string()));
        return;
    }
    for (const json& t : answer.value("tools", json::array())) {
        ToolDesc d;
        d.name = t.value("name", std::string());
        d.title = t.value("title", d.name);
        d.description = t.value("description", std::string());
        d.input = ToolSchema::fromJson(t.value("inputSchema", json::object()));
        d.readOnly = t.value("readOnly", false);
        d.destructive = t.value("destructive", false);
        d.timeoutSeconds = 120;
        d.package = t.value("assembly", std::string("csharp"));
        const std::string name = d.name;
        d.handler = [this, name](const ToolArgs& args, ToolCall&) {
            std::string text;
            {
                std::lock_guard lock(managedMutex_);
                if (!managedModule_) throw ToolError("C# is not loaded (scripts_build).");
                text = managedModule_->packageRequest("me.editor.tools", json{{"op", "call"}, {"name", name}, {"arguments", args.all()}}.dump());
            }
            const json a = json::parse(text, nullptr, false);
            if (!a.is_object()) throw ToolError("The C# tool returned no answer.");
            if (!a.value("ok", false)) throw ToolError(a.value("error", std::string("The C# tool failed.")));
            if (a.contains("json")) return ToolResult::json(a["json"]);
            return ToolResult::text(a.value("text", std::string("Done.")));
        };
        if (!EditorToolRegistry::validName(name)) {
            logWarn("C# editor tool '{}': a name has 1-64 letters, digits, '_' or '-'", name);
            continue;
        }
        if (tools_.find(name) && tools_.find(name)->package != d.package) {
            logWarn("C# editor tool '{}' has the name of an existing tool and was skipped", name);
            continue;
        }
        tools_.add(std::move(d));
        managedTools_.push_back(name);
    }
#endif
}

}  // namespace me::editor
