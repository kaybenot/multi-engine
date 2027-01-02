// The editor's own tools for AI assistants, part 2: the project, packages, settings, C# scripts,
// the console, play mode, game builds, the scene view camera / screenshots, documentation and
// the C# API reference, and the tools written in C# with [EditorTool].
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <thread>

#include <SDL3/SDL_video.h>
#include <imgui_internal.h>  // FindWindowByName

#include "EditorApp.h"
#include "EngineFeatures.h"
#include "ProjectLayout.h"
#include "LogBuffer.h"
#include "VendorInstall.h"
#include "me/editor/AssetDocument.h"
#include "me/core/EngineVersion.h"
#include "me/core/Log.h"
#include "me/netcode/NetworkSettings.h"
#include "me/packages/VendorFiles.h"
#include "me/rendering/RenderingSettings.h"
#include "me/replication/ClientHost.h"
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

// ---- Engine.Tools: the C# API and the documentation for AI tools (api, api-overview, docs list / read). The
// editor runs the same commands an assistant can run without the editor (managed/Engine.Tools/AiCommands.cs),
// so both give the same answers from one implementation.

// "Game UI: menus, HUDs, ..." -> "Game UI": what a package is for, in one line.
std::string firstSentence(const std::string& text) {
    size_t end = text.find(". ");
    const size_t colon = text.find(": ");
    if (colon != std::string::npos && colon > 20 && (end == std::string::npos || colon < end)) end = colon;
    std::string first = end == std::string::npos ? text : text.substr(0, end);
    while (!first.empty() && (first.back() == '.' || first.back() == ' ')) first.pop_back();
    if (first.size() > 160) first = first.substr(0, 157) + "...";
    return first;
}

// One argument on a command line (Windows rules: quotes, backslashes before a quote doubled).
std::string commandArg(const std::string& arg) {
    if (!arg.empty() && arg.find_first_of(" \t\"") == std::string::npos) return arg;
    std::string out = "\"";
    size_t backslashes = 0;
    for (char c : arg) {
        if (c == '\\') {
            ++backslashes;
            continue;
        }
        if (c == '"') out.append(backslashes * 2 + 1, '\\');
        else out.append(backslashes, '\\');
        backslashes = 0;
        out += c;
    }
    out.append(backslashes * 2, '\\');
    return out + "\"";
}

}  // namespace

std::string engineToolsCommand(const fs::path& engineDir, const std::vector<std::string>& args) {
    const fs::path tools = engineDir / "bin" / "tools";
    std::error_code ec;
    std::string command = fs::exists(tools / "Engine.Tools.exe", ec) ? quoted(tools / "Engine.Tools.exe") : "dotnet " + quoted(tools / "Engine.Tools.dll");
    for (const std::string& a : args) command += " " + commandArg(a);
    return command;
}

ToolResult EditorApp::runEngineTools(ToolCall& call, std::vector<std::string> args, std::function<ToolResult(int exitCode, const std::string& output)> format) {
    args.push_back("--engine");
    args.push_back(pathToUtf8(options_.engineDir));
    if (projectOpen_) {  // the project's packages: what it uses
        args.push_back("--project");
        args.push_back(pathToUtf8(project_.root));
    }
    const std::string command = engineToolsCommand(options_.engineDir, args);
    ToolReply reply = call.defer();
    std::thread([command, reply, format = std::move(format)] {  // (a second or so: the editor keeps drawing)
        std::string output;
        const int code = runCaptured(command, [&](std::string_view line) {
            output.append(line);
            output.push_back('\n');
        });
        try {
            reply.finish(format(code, output));
        } catch (const std::exception& e) {
            reply.finish(ToolResult::error(e.what()));
        }
    }).detach();
    return ToolResult{};
}

void EditorApp::refreshAiFiles() {
    if (!projectOpen_) return;
    // AGENTS.md: the generated part (engine version, game type, the packages the project uses and their docs)
    AiGuideFacts facts;
    facts.engineVersion = kEngineVersion;
    facts.gameType = project_.settings.player.gameType;
    facts.startMode = project_.settings.player.startMode;
    facts.playStartMode = project_.settings.player.playModeStart();
    facts.engineLogo = project_.settings.player.startScreen.engineLogo;
    std::vector<std::string> ids = packages_.enabledIds();
    std::sort(ids.begin(), ids.end());
    for (const std::string& id : ids) {
        const PackageManifest* m = PackageCatalog::instance().find(id);
        if (!m) continue;
        AiGuidePackage p{id, m->displayName.empty() ? id : m->displayName, firstSentence(m->description), {}};
        std::error_code ec;
        std::vector<std::string> pages;
        for (const auto& e : fs::directory_iterator(m->folder / "Documentation~" / "en", ec))
            if (e.path().extension() == ".md") pages.push_back("packages/" + id + "/" + pathToUtf8(e.path().stem()));
        std::sort(pages.begin(), pages.end(), [](const std::string& a, const std::string& b) {
            const bool ai = a.ends_with("/index"), bi = b.ends_with("/index");
            return ai != bi ? ai : a < b;  // the index first
        });
        p.docs = std::move(pages);
        facts.packages.push_back(std::move(p));
    }
    std::string error;
    if (updateAiGuide(project_.root, facts, &error)) logInfo("{}", tr("AGENTS.md: the generated part was updated (engine, game type, packages)."));
    else if (!error.empty()) logWarn("AGENTS.md: {}", error);
    // Library/AI/api-overview.md: the API of the packages the project uses, for assistants that read files
    // (also without the editor running). Written only when it changed.
    const fs::path overview = project_.libraryDir() / "AI" / "api-overview.md";
    const std::string command = engineToolsCommand(options_.engineDir, {"api-overview", "--out", pathToUtf8(overview), "--project",
                                                                        pathToUtf8(project_.root), "--engine", pathToUtf8(options_.engineDir)});
    std::thread([command] {
        std::string output;
        const int code = runCaptured(command, [&](std::string_view line) {
            output.append(line);
            output.push_back('\n');
        });
        if (code != 0) logWarn("Library/AI/api-overview.md was not written: {}", output);
    }).detach();
}

// ============================================================================ play_run

std::string EditorApp::applyPlayInput(const json& step) {
    if (!play_.running()) throw ToolError("Play mode is not running (play_start).");
    if (!step.is_object()) throw ToolError("An input step is an object: {\"action\": \"Player/Jump\", \"mode\": \"press\"}.");
    if (step.contains("pointer")) {  // a step of the simulated mouse (play_pointer's arguments)
        json pointer = step["pointer"];
        if (pointer.is_object() && !pointer.contains("client") && step.contains("client")) pointer["client"] = step["client"];
        return applyPointer(pointer);
    }
    const std::string mode = step.value("mode", std::string("press"));
    const int client = static_cast<int>(step.value("client", static_cast<int64_t>(game_.clientIndex())));
    if (client < 0 || client >= play_.session()->clientCount()) throw ToolError("client must be 0.." + std::to_string(play_.session()->clientCount() - 1));
    ClientHost& host = play_.session()->client(client);
    if (mode == "releaseAll") {
        host.releaseSimulated();
        return "client" + std::to_string(client) + ": released everything";
    }
    const std::string action = step.value("action", std::string());
    if (action.empty()) throw ToolError("Name the input action, e.g. 'Player/Jump' or 'Jump' (Project Settings > Input).");
    // the action must exist: a typo would otherwise silently do nothing
    bool known = false;
    if (const auto& maps = project_.settings.section("Input"); maps.is_object() && maps.contains("maps") && maps["maps"].is_array())
        for (const json& map : maps["maps"])
            if (map.is_object() && map.contains("actions") && map["actions"].is_array())
                for (const json& a : map["actions"]) {
                    const std::string name = a.value("name", std::string());
                    if (name == action || map.value("name", std::string()) + "/" + name == action) known = true;
                }
    if (!known) throw ToolError("No input action '" + action + "' (Project Settings > Input; use 'Map/Action' or 'Action').");
    const double seconds = step.value("seconds", mode == "press" ? 0.1 : 0.0);
    const float x = static_cast<float>(step.value("x", 1.0)), y = static_cast<float>(step.value("y", 0.0));
    const std::string who = "client" + std::to_string(client) + " " + action;
    // at most InputState::kSimulatedCount actions at once: a new one would push the oldest out unnoticed
    if (mode != "release") {
        const auto& held = host.simulatedActions();
        const bool already = std::any_of(held.begin(), held.end(), [&](const ClientHost::SimulatedHold& h) { return h.action == action; });
        if (!already && held.size() >= static_cast<size_t>(InputState::kSimulatedCount)) {
            std::string names;
            for (const auto& h : held) names += (names.empty() ? "" : ", ") + h.action;
            throw ToolError("client" + std::to_string(client) + " already holds " + std::to_string(held.size()) + " actions (" + names +
                            "), the most at once: release one first (mode 'release' or 'releaseAll').");
        }
    }
    if (mode == "press") {
        host.simulateAction(action, 1.0f, 0.0f, std::max(seconds, 0.05));
        return who + ": pressed";
    }
    if (mode == "hold") {
        host.simulateAction(action, 1.0f, 0.0f, seconds);
        return who + (seconds > 0 ? ": held for " + std::to_string(seconds) + " s" : ": held until released");
    }
    if (mode == "value") {
        host.simulateAction(action, x, y, seconds);
        return who + ": value (" + std::to_string(x) + ", " + std::to_string(y) + ")";
    }
    if (mode == "release") {
        host.releaseSimulated(action);
        return who + ": released";
    }
    throw ToolError("mode must be press, hold, release, value or releaseAll.");
}

void EditorApp::updatePlayWatches() {
    if (playWatches_.empty()) return;
    for (size_t i = 0; i < playWatches_.size();) {
        PlayWatch& w = playWatches_[i];
        std::string reason;
        if (!play_.running()) {
            reason = "play mode stopped";
        } else {
            // the input sequence: every step whose time has come
            while (w.nextInput < w.inputs.size() && play_.session()->time() - w.startTime >= w.inputs[w.nextInput].at) {
                try {
                    applyPlayInput(w.inputs[w.nextInput].step);
                } catch (const ToolError& e) {
                    w.inputErrors.push_back("inputs[" + std::to_string(w.nextInput) + "]: " + e.what());
                }
                ++w.nextInput;
            }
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
            if (reason.empty() && play_.session()->time() - w.startTime >= w.seconds) reason = "time";
            if (reason.empty() && std::chrono::steady_clock::now() > w.wallDeadline) reason = play_.paused() ? "paused" : "too slow (wall clock limit)";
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
    if (!w.inputs.empty()) {
        out["inputsApplied"] = std::to_string(w.nextInput) + " / " + std::to_string(w.inputs.size());
        if (!w.inputErrors.empty()) out["inputErrors"] = w.inputErrors;
        if (play_.running())  // nothing stays held after the scenario
            for (int i = 0; i < play_.session()->clientCount(); ++i) play_.session()->client(i).releaseSimulated();
    }
    if (!warnings.empty()) out["warnings"] = warnings;
    if (!info.empty()) out["log"] = info;
    out["lastConsoleSeq"] = LogBuffer::instance().lastSeq();

    if (play_.running()) {
        out["seconds"] = play_.session()->time() - w.startTime;
        out["time"] = play_.session()->time();
        MapInstance* viewed = play_.viewedInstance();
        json worlds{{"server", viewed ? viewed->world().entityCount() : 0}};
        for (int i = 0; i < play_.session()->clientCount(); ++i) worlds["client" + std::to_string(i)] = play_.session()->client(i).world().entityCount();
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
    out["playing"] = play_.running();
    ToolResult r = ToolResult::json(out);
    w.reply.finish(std::move(r));
}

namespace {

// The project's settings with the engine's defaults for sections nobody has saved yet: a new project has no
// ProjectSettings/Rendering.json, and an assistant should still see what there is to set.
json settingsWithDefaults(const ProjectSettings& settings) {
    json all = settings.toJson();
    auto fill = [&]<class T>(const T& section) {
        json full = section.write();
        if (const json* saved = settings.findSection(T::kSection); saved && saved->is_object())
            for (const auto& [key, value] : saved->items())
                if (!full.contains(key)) full[key] = value;  // keys the engine does not know stay visible
        all[T::kSection] = std::move(full);
    };
    fill(settings.get<RenderingSettings>());
    fill(settings.get<NetworkSettings>());
    fill(settings.get<PredictionSettings>());
    return all;
}

}  // namespace

// ============================================================================ project

void EditorApp::registerProjectTools() {
    tools_.add({
        .name = "project_info",
        .title = "Project and editor state",
        .description =
            "Where things stand: the engine (version, folder, editorBuild: Debug or Release - a Debug editor is several times slower; "
            "engineRebuild: the result of the engine_rebuild that restarted this editor; engineUpdate: a newer release exists), "
            "restoredUnsaved: files with unsaved changes from an editor that closed itself for want of use, back and still unsaved, "
            "the open project (name, folder, startup scene, maps, game type: multiplayer / singleplayer / both, "
            "start mode), the scene being edited (file, unsaved changes, "
            "entity count, selection), play mode, the C# script build, enabled packages and the game build. Call it first.",
        .readOnly = true,
        .handler =
            [this](const ToolArgs&, ToolCall&) {
                json out;
                out["engineVersion"] = kEngineVersion;
                out["engineFolder"] = pathToUtf8(options_.engineDir);
                out["editorBuild"] = buildConfig();
                // the editor came back from engine_rebuild / Tools > Build Tools: how that build went
                if (lastRebuild_.happened) out["engineRebuild"] = engineRebuildJson();
                if (json update = engineUpdateJson(); !update.is_null()) out["engineUpdate"] = std::move(update);
                if (projectOpen_ && takenBack_.is_array() && !takenBack_.empty()) out["restoredUnsaved"] = takenBack_;
                out["editorLanguage"] = language();
                if (!projectOpen_) {
                    out["projectOpen"] = false;
                    out["recentProjects"] = settings_.recentProjects;
                    out["hint"] = "No project is open (the start screen): open a project with project_open.";
                    return ToolResult::json(out);
                }
                out["projectOpen"] = true;
                json mapNames = json::array();
                for (const MapDefinition& m : maps_.registry().maps()) mapNames.push_back(m.name);
                const MapDefinition* defaultMap = maps_.registry().defaultMap();
                out["project"] = {{"name", project_.name}, {"folder", pathToUtf8(project_.root)}, {"startupScene", maps_.startupScene()},
                                  {"maps", mapNames}, {"defaultMap", defaultMap ? defaultMap->name : std::string()},
                                  // Player > Game type and Start mode: where the server runs, how the client starts
                                  {"gameType", gameTypeName(project_.settings.player.gameType)},
                                  {"startMode", startModeName(project_.settings.player.startMode)},
                                  {"playStartMode", startModeName(project_.settings.player.playModeStart())}};
                json sceneInfo{{"file", edit_.file().empty() ? json(nullptr) : json(relativePath(edit_.file()))},
                               {"unsavedChanges", edit_.dirty()},
                               {"entities", edit_.world().entityCount()},
                               {"canUndo", edit_.canUndo()}};
                if (selection_.hasEntity()) sceneInfo["selectedEntity"] = selection_.primary();
                if (selection_.hasFile()) sceneInfo["selectedFile"] = relativePath(selection_.file());
                out["scene"] = std::move(sceneInfo);
                json play{{"running", play_.running()}};
                if (play_.running()) {
                    play["paused"] = play_.paused();
                    play["clients"] = play_.session()->clientCount();
                    play["time"] = play_.session()->time();
                    play["viewedWorld"] = play_.viewedKey();
                } else {
                    play["clientsOnStart"] = play_.settings().clientCount;
                }
                out["playMode"] = std::move(play);
                json scripts{{"building", build_.scripts.job.running()}, {"lastBuildFailed", build_.scripts.lastFailed}, {"outdated", scriptsOutdated()}};
#ifdef ME_WITH_DOTNET
                scripts["csharpLoaded"] = managedModule_ != nullptr;
#else
                scripts["csharpLoaded"] = false;
#endif
                out["scripts"] = std::move(scripts);
                json enabled = json::array();
                for (const std::string& id : packages_.enabledIds()) enabled.push_back(id);
                out["enabledPackages"] = std::move(enabled);
                out["gameBuild"] = {{"building", build_.game.job.running()}, {"runningProcesses", build_.running.size()}};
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
                     .choice("unsaved", "If there are unsaved changes: 'fail' (default), 'save' or 'discard'", {"fail", "save", "discard"}),
        .destructive = true,
        .timeoutSeconds = 180,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                const fs::path folder = pathFromUtf8(args.string("folder"));
                std::error_code ec;
                if (!fs::exists(folder, ec)) throw ToolError("The folder does not exist.");
                saveOrRefuseUnsaved(args.string("unsaved", "fail"));
                if (play_.running()) stopPlay();
                // opening takes many frames (progress screen): the answer comes when it is open
                ToolReply reply = call.defer();
                openProject(folder, [this, reply](bool ok) {
                        if (ok) reply.finish(ToolResult::json({{"project", project_.name}, {"folder", pathToUtf8(project_.root)}}));
                        else reply.finish(ToolResult::error(lastOpenError_.empty() ? std::string("The project could not be opened (see console_read).")
                                                                                   : "The project could not be opened: " + lastOpenError_));
                    });  // answers through reply (also when it cannot start)
                return ToolResult::text("");
            },
    });

    // the choices and what they are for come from the engine's file, the same one the dialog and Multi Engine Hub show
    const std::vector<ProjectPreset> presets = loadProjectPresets(options_.engineDir);
    std::vector<std::string> presetIds;
    std::string presetHelp = "The settings the project starts with, by the kind of game. Pick what fits what the user wants to make; everything can be "
                             "changed later with project_settings_set and packages_set_enabled. Default: standard.";
    for (const ProjectPreset& p : presets) {
        presetIds.push_back(p.id);
        presetHelp += "\n- " + p.id + ": " + p.what + " When: " + p.when;
    }
    if (presetIds.empty()) presetIds.push_back(kDefaultProjectPreset);
    tools_.add({
        .name = "project_create",
        .title = "Create project",
        .description = "Creates a new game project from the engine's template exactly like File > New Project (folder <parent>/<name>, "
                       "C# namespace from the name, AGENTS.md / CLAUDE.md for the game type) and opens it, closing the current one. "
                       "Choose gameType and preset by the game the user describes; the answer says which settings the preset changed. "
                       "With git = true (default) it also makes a git repository with a first commit, like the dialog's checkbox. The "
                       "engine's path is never written into the project (the editor keeps it in Library/Engine.props).",
        .input = ToolSchema()
                     .string("name", "Project name, e.g. 'MyGame' (the folder's name too)", true)
                     .string("parent", "Folder the project folder goes into (absolute path)", true)
                     .choice("gameType", "multiplayer (default), singleplayer or both", {"multiplayer", "singleplayer", "both"})
                     .choice("preset", presetHelp.c_str(), presetIds)
                     .boolean("git", "Create a git repository with a first commit (default true)")
                     .choice("unsaved", "If there are unsaved changes: 'fail' (default), 'save' or 'discard'", {"fail", "save", "discard"}),
        .destructive = true,
        .timeoutSeconds = 300,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                saveOrRefuseUnsaved(args.string("unsaved", "fail"));
                const std::string type = args.string("gameType", "multiplayer");
                const GameType gameType = type == "singleplayer" ? GameType::Singleplayer : type == "both" ? GameType::Both : GameType::Multiplayer;
                Project created;
                std::string error;
                if (!createProject(options_.engineDir, pathFromUtf8(args.string("parent")), args.string("name"), gameType, created, &error,
                                   args.string("preset", kDefaultProjectPreset)))
                    throw ToolError("Cannot create the project: " + error);
                json startedWith{{"id", args.string("preset", kDefaultProjectPreset)}};
                const std::vector<ProjectPreset> all = loadProjectPresets(options_.engineDir);
                if (const ProjectPreset* p = findProjectPreset(all, startedWith["id"].get<std::string>())) {
                    startedWith["what"] = p->what;
                    if (!p->settings.empty()) startedWith["settings"] = p->settings;
                    if (!p->packages.empty()) startedWith["packages"] = p->packages;
                    if (!p->files.empty()) startedWith["files"] = p->files;
                }
                logInfo("{}", trf("Project created: {}", pathToUtf8(created.root)));
                if (play_.running()) stopPlay();
                const bool git = args.boolean("git", true);
                ToolReply reply = call.defer();
                const fs::path root = created.root;
                openProject(created.root, [this, reply, git, type, root, startedWith](bool ok) {
                        if (!ok) {
                            reply.finish(ToolResult::error("Created, but it could not be opened (see console_read)."));
                            return;
                        }
                        if (git) initRepository(git_, root, options_.engineDir, true);
                        reply.finish(ToolResult::json({{"project", project_.name}, {"folder", pathToUtf8(project_.root)}, {"gameType", type},
                                                         {"preset", startedWith}, {"git", git}}));
                    });
                return ToolResult::text("");
            },
    });

    tools_.add({
        .name = "editor_quit",
        .title = "Close the editor",
        .description = "Closes the editor normally (like File > Exit): play mode stops, settings are saved and the next start shows "
                       "no 'did not close normally' recovery. Use it instead of killing the process, e.g. before rebuilding the engine. "
                       "Unsaved changes (the scene, scripts open in the code editor, windows that edit a file) need unsaved = 'save' or 'discard'. "
                       "Close an editor you started when you are done with it. The user's own editor (on their screen) stays open: it closes only with "
                       "userAsked = true, when the user asked you to close it.",
        .input = ToolSchema()
                     .choice("unsaved", "If there are unsaved changes: 'fail' (default), 'save' or 'discard'", {"fail", "save", "discard"})
                     .boolean("userAsked", "The user asked for their editor to be closed (needed only for an editor on their screen)"),
        .destructive = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                if (usersEditor() && !args.boolean("userAsked", false))
                    throw ToolError("This is the user's own editor (its window is on their screen): leave it open when you are done. Only when the user "
                                    "asked you to close it, call again with userAsked = true.");
                const std::string unsaved = args.string("unsaved", "fail");
                const bool anyUnsaved = (projectOpen_ && edit_.dirty()) || codeEditor_.hasUnsaved() || !AssetDocument::allUnsaved().empty();
                saveOrDiscardBeforeQuit(unsaved);
                quitAfter_ = 0.3f;  // the answer goes out first
                return ToolResult::json({{"closing", true}, {"saved", unsaved == "save" && anyUnsaved}});
            },
    });

    tools_.add({
        .name = "engine_features",
        .title = "What the engine can do",
        .description =
            "The engine's features (graphics, performance, and one line for every other package) with their state in the open project: "
            "'on', 'off' or 'unavailable' ('needs' says what is missing: a package that is off, libraries of a graphics card maker that were not "
            "downloaded, a graphics card), what each is for, when it makes sense and what it roughly costs (measured on an RTX 3070). Look at it "
            "when you set up how a game looks or performs, or its graphics menu ('playerCanChoose': the game's C# offers it to the player). It is a "
            "menu, not a to-do list: take what the game needs, leave the rest. With 'ids': also the settings with their values, components, C# and docs.",
        .input = ToolSchema()
                     .string("area", "Only this area: Graphics, Performance, Multiplayer, or a package category such as Audio or Gameplay")
                     .stringArray("ids", "Only these features, in detail, e.g. [\"msaa\", \"dlss\"]"),
        .readOnly = true,
        .timeoutSeconds = 120,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                requireProject();
                const std::string area = lowerCase(args.string("area", ""));
                const std::vector<std::string> ids = args.strings("ids");

                std::vector<EngineFeature> features;
                std::set<std::string> areas;
                std::vector<std::string> known;
                FeatureProject about;
                about.settings = settingsWithDefaults(project_.settings);
                about.enabledPackages = packages_.enabledIds();
                for (const PackageManifest& m : PackageCatalog::instance().packages()) {
                    FeatureFile file;
                    std::string error;
                    if (!readFeatureFile(m.folder, m.id, file, &error)) {
                        if (!error.empty()) logWarn("{}", error);
                        if (m.required) continue;  // what the engine is made of
                        EngineFeature f;  // its package.json says enough: used or not
                        f.id = f.package = m.id;
                        f.name = m.displayName;
                        f.area = m.category;
                        f.what = firstSentence(m.description);
                        file.features.push_back(std::move(f));
                    }
                    for (EngineFeature& f : file.features) {
                        areas.insert(f.area);
                        known.push_back(f.id);
                        if ((ids.empty() || std::find(ids.begin(), ids.end(), f.id) != ids.end()) && (area.empty() || lowerCase(f.area) == area))
                            features.push_back(std::move(f));
                    }
                    if (const VendorFiles& vendor = m.vendorFiles; !vendor.empty()) {
                        std::string platforms;
                        for (const std::string& p : vendor.platforms) platforms += (platforms.empty() ? "" : ", ") + p;
                        if (!vendorFilesInstalled(m.id, vendor))
                            about.packageProblems[m.id] =
                                vendor.name + " (" + std::to_string((vendor.downloadSize() + 999999) / 1000000) +
                                " MB) is not on this computer, and games built here go out without it. The user has to read and accept its license (" + vendor.license +
                                ") and download it: Package Manager > " + m.displayName + " > Vendor files, then restart the editor. Tell them." +
                                (platforms.empty() ? std::string() : " For games on: " + platforms + ".");
                        else if (!vendor.runsOn(native::platformFamily())) about.packageProblems[m.id] = "Runs on: " + platforms + ".";
                    }
                }
                for (const std::string& id : ids)
                    if (std::find(known.begin(), known.end(), id) == known.end()) throw ToolError("No feature '" + id + "' (engine_features without ids lists them).");
                if (features.empty()) {
                    std::string names;
                    for (const std::string& a : areas) names += (names.empty() ? "" : ", ") + a;
                    throw ToolError("Nothing in that area. Areas: " + names);
                }
                for (const UpscalingInfo::Entry& e : upscalingInfo().upscalers)
                    if (!e.available) about.upscalerProblems[e.id] = e.reason;
                const GraphicsInfo& graphics = graphicsInfo();
                about.graphicsKnown = graphics.backend != GraphicsInfo::Backend::None;
                about.rayTracing = graphics.rayTracing;
                about.surfaceCache = graphics.surfaceCache;

                FeatureScan scan;
                scan.root = project_.root;
                scan.defaultProfile = project_.settings.get<RenderingSettings>().defaultVolumeProfile;
                if (const AssetDatabase* assets = activeAssets())
                    for (const AssetInfo* a : assets->all())
                        if (a->path.extension() == ".volume") scan.profiles[a->id] = a->path;
                scan.openFile = edit_.editingCells() ? fs::path() : edit_.file();
                scan.openScene = edit_.save();
                // the project's files are read on a thread of their own: a large game has thousands
                ToolReply reply = call.defer();
                std::thread([reply, features = std::move(features), about = std::move(about), scan = std::move(scan), details = !ids.empty()] {
                    try {
                        const FeatureUsage usage = scanFeatureUsage(scan);
                        std::map<std::string, json> byArea;
                        for (const EngineFeature& f : features) {
                            json one = featureJson(f, about, usage, details);
                            for (const char* key : {"when", "cost"})
                                if (one[key] == "") one.erase(key);
                            json& list = byArea[f.area];
                            if (list.is_null()) list = json::array();
                            list.push_back(std::move(one));
                        }
                        json out;
                        out["qualityLevel"] = featureSetting(about.settings, "quality.name");  // the one 'quality.' settings are read from
                        out["features"] = byArea;
                        if (details)
                            out["howTo"] = "Settings: project_settings_set, section = the first part of the path. 'quality.x' is x of a level in Rendering's qualityLevels: "
                                           "{\"qualityLevels\": {\"High\": {\"x\": ...}}}, \"*\" for every level. Volume effects: {\"effects\": {\"ssgi\": {\"enabled\": true}}} in the "
                                           ".volume file the scene's Volume names (file_edit). "
                                           "Components: scene_create_entity / scene_update_entity.";
                        reply.finish(ToolResult::json(out));
                    } catch (const std::exception& e) {
                        reply.finish(ToolResult::error(e.what()));
                    }
                }).detach();
                return ToolResult{};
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
                    if (m.source == PackageSource::Project) {
                        const PackageSignatureCheck& sig = PackageCatalog::instance().signature(m);
                        p["signature"] = packageSignatureStatusName(sig.status);
                        if (!sig.error.empty()) p["signatureError"] = sig.error;
                    }
                    list.push_back(std::move(p));
                }
                return ToolResult::json({{"packages", std::move(list)}});
            },
    });

    tools_.add({
        .name = "packages_registry",
        .title = "Packages in the registry",
        .description = "Packages of the package registry (the engine's public one, free packages from GitHub, unless the project names "
                       "another): id, name, description, versions, the newest version for this engine, whether it is installed, and "
                       "'revokedKey' when its signing key is not trusted any more (it cannot be installed). "
                       "Install one with packages_install.",
        .input = ToolSchema().string("search", "Only packages whose id, name, description or keywords contain this"),
        .readOnly = true,
        .timeoutSeconds = 30,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                auto answer = [this](std::string search) {
                    const PackageManagerPanel::RegistryAnswer registry = packageManager_.registry();
                    if (!registry.error.empty()) return ToolResult::error("Cannot read the registry " + registry.url + ": " + registry.error);
                    std::transform(search.begin(), search.end(), search.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    auto hit = [&](std::string text) {
                        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        return text.find(search) != std::string::npos;
                    };
                    json list = json::array();
                    for (const RegistryPackage& r : registry.index.packages) {
                        bool match = search.empty() || hit(r.id) || hit(r.displayName) || hit(r.description);
                        for (const std::string& k : r.keywords) match |= hit(k);
                        if (!match) continue;
                        json versions = json::array();
                        for (const RegistryVersion& v : r.versions) versions.push_back({{"version", v.version}, {"engine", v.engine}});
                        const RegistryVersion* newest = r.newestFor(kEngineVersion);
                        const PackageManifest* installed = PackageCatalog::instance().find(r.id);
                        json p{{"id", r.id},          {"name", r.displayName}, {"description", r.description}, {"author", r.author},
                               {"category", r.category}, {"license", r.license}, {"repository", r.repository},  {"documentation", r.documentation},
                               {"signed", !r.publicKey.empty()}, {"versions", versions}};
                        p["newestForThisEngine"] = newest ? json(newest->version) : json(nullptr);
                        if (const RevokedPackageKey* key = findRevokedPackageKey(registry.index.revokedKeys, r.publicKey)) p["revokedKey"] = revokedPackageKeyText(*key);
                        if (installed) p["installed"] = installed->version;
                        list.push_back(std::move(p));
                    }
                    return ToolResult::json({{"registry", registry.url}, {"engine", kEngineVersion}, {"packages", std::move(list)}});
                };
                if (packageManager_.registryReady()) return answer(args.string("search", ""));
                ToolReply reply = call.defer();  // answered on the main thread when the index is loaded (PackageManagerPanel::updateInstall)
                packageManager_.whenRegistryLoaded([reply, answer, search = args.string("search", "")] { reply.finish(answer(search)); });
                return ToolResult{};
            },
    });

    tools_.add({
        .name = "packages_install",
        .title = "Install package from the registry",
        .description = "Installs (or updates) a package of the registry into the project's Packages/ folder: downloads the version's "
                       "archive from the package's GitHub Releases, checks its SHA-256 and the publisher's signature, then the editor "
                       "builds its C++ and C#. Without 'version' the newest one for this engine. Returns when it is installed.",
        .input = ToolSchema().string("id", "Package id (packages_registry lists them)", true).string("version", "A version (default: the newest for this engine)"),
        .destructive = true,
        .timeoutSeconds = 600,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                requireProject();
                std::string error;
                if (!packageManager_.installFromRegistry(args.string("id"), args.string("version", ""), &error)) throw ToolError(error);
                if (!packageManager_.installing()) return ToolResult::text("Installing " + args.string("id") + " from git (console_read shows how it went).");
                ToolReply reply = call.defer();
                packageManager_.whenInstalled([reply](bool ok, const std::string& status) {
                    ToolResult r = ToolResult::text(status + (ok ? " Its C++ and C# are building now (packages_build waits for the C++)." : ""));
                    r.isError = !ok;
                    reply.finish(std::move(r));
                });
                return ToolResult{};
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
        .name = "map_cells",
        .title = "Cells of an open-world map",
        .description =
            "The cells of a map with streaming on (Project Settings > Maps > Open world): its entities live per cell next to the "
            ".map file (Assets/Maps/<map>.cells/); clients stream them around the camera, far ones as HLOD meshes. action "
            "'info': the cells and their entity counts; 'add_scene': every entity of the open scene goes into its cell by "
            "position (the scene file stays as it is; usually a scene made only for this); 'open': edit all cells (or 'region' "
            "[x0, z0, x1, z1] in cell coordinates) in the scene view, scene_save writes them back; 'build_hlods': one merged, "
            "simplified mesh of every cell's static models (rebuild after changing the cells).",
        .input = ToolSchema()
                     .string("map", "The map's name (its .map file's name)", true)
                     .choice("action", "What to do", {"info", "add_scene", "open", "build_hlods"}, true)
                     .integerArray("region", "open: [x0, z0, x1, z1] in cells (default: all)")
                     .choice("unsaved", "open: if the open scene has unsaved changes: 'fail' (default), 'save' or 'discard'", {"fail", "save", "discard"}),
        .destructive = true,
        .timeoutSeconds = 600,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireEditMode();
                const MapDefinition* found = maps_.registry().find(args.string("map"));
                if (!found) throw ToolError("No map '" + args.string("map") + "' (project_settings_get section Maps).");
                const MapDefinition map = *found;
                if (!map.streaming.enabled) throw ToolError("Map '" + map.name + "' does not stream: set streaming.enabled in its .map file first.");
                if (map.cells.empty()) throw ToolError("Save the map first: its cells are kept next to its .map file.");
                const std::string action = args.string("action");
                const fs::path folder = project_.root / pathFromUtf8(map.cells);
                auto info = [&] {
                    CellIndex index;
                    index.read(folder);
                    json cells = json::array();
                    for (const CellIndex::Entry& e : index.cells)
                        cells.push_back({{"cell", {e.cell.x, e.cell.z}}, {"entities", e.entities}, {"hlod", e.hlod != 0}});
                    return json{{"map", map.name}, {"cellSize", map.streaming.cellSize}, {"folder", map.cells}, {"cells", cells},
                                {"editingCells", edit_.editingCells()}};
                };
                if (action == "info") return ToolResult::json(info());
                if (action == "build_hlods") {
                    if (!maps_.buildHlods(map)) throw ToolError("No HLODs were built (see console_read).");
                    return ToolResult::json(info());
                }
                if (action == "add_scene") {
                    if (edit_.editingCells()) throw ToolError("The cells are open: add a normal scene's entities (scene_open it first).");
                    if (!maps_.addSceneToCells(map)) throw ToolError("Nothing was added (see console_read).");
                    return ToolResult::json(info());
                }
                // open
                if (edit_.dirty()) {
                    const std::string unsaved = args.string("unsaved", "fail");
                    if (unsaved == "save") {
                        if (edit_.file().empty() || !scenes_.save()) throw ToolError("The open scene could not be saved: scene_save it first.");
                    } else if (unsaved != "discard") {
                        throw ToolError("The open scene has unsaved changes: call again with unsaved = 'save' or 'discard'.");
                    }
                }
                CellRegion region{};
                const bool hasRegion = args.has("region");
                if (hasRegion) {
                    const auto r = args.get("region").get<std::vector<int64_t>>();
                    if (r.size() != 4) throw ToolError("region is [x0, z0, x1, z1].");
                    region = {{static_cast<int32_t>(std::min(r[0], r[2])), static_cast<int32_t>(std::min(r[1], r[3]))},
                              {static_cast<int32_t>(std::max(r[0], r[2])), static_cast<int32_t>(std::max(r[1], r[3]))}};
                }
                if (!maps_.openCells(map, hasRegion ? &region : nullptr)) throw ToolError("The cells could not be opened (see console_read).");
                return ToolResult::json(info());
            },
    });

    tools_.add({
        .name = "scene_convert_to_foliage",
        .title = "Convert entities to foliage",
        .description = "Turns entities that all show the same model (trees, rocks, bushes) into one Foliage entity, like Hierarchy > "
                       "Convert to Foliage: their places, rotations and sizes go into a .foliage file under Assets/Foliage/ and the "
                       "renderer draws them as instances of one mesh (no entity each). The entities are removed. One undo step; "
                       "returns the new entity. Make the entities first (scene_create_entities with up to 1000 positions).",
        .input = ToolSchema().integerArray("ids", "Entities showing the same model (at least 2)", true),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireEditMode();
                std::vector<EntityId> ids;
                for (int64_t id : args.get("ids").get<std::vector<int64_t>>()) ids.push_back(static_cast<EntityId>(id));
                if (!editing_.convertToFoliage(ids)) throw ToolError("Foliage needs at least two entities that all show the same model.");
                return ToolResult::json({{"foliage", selection_.primary()}, {"from", ids.size()}});
            },
    });

    tools_.add({
        .name = "packages_import_sample",
        .title = "Import a package sample",
        .description = "Imports a sample of a package like Package Manager > package > Samples > Import: a copy under "
                       "Assets/Samples/<package>/<sample> (scenes, assets, and scripts that compile with the game; change it freely). "
                       "The packages the sample uses are switched on, and what it needs in Project Settings is added. "
                       "packages_list lists the packages; without 'sample' this lists the package's samples.",
        .input = ToolSchema().string("id", "Package id, e.g. 'me.netcode'", true).string("sample", "The sample's name, e.g. 'Chat'"),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                const PackageManifest* m = PackageCatalog::instance().find(args.string("id"));
                if (!m) throw ToolError("No package '" + args.string("id") + "' (packages_list shows them).");
                json list = json::array();
                for (const PackageSample& s : m->samples) list.push_back({{"name", s.name}, {"description", s.description}});
                if (!args.has("sample")) return ToolResult::json({{"package", m->id}, {"samples", list}});
                const std::string name = args.string("sample");
                for (const PackageSample& s : m->samples) {
                    if (s.name != name) continue;
                    const fs::path to = project_.assetsDir() / "Samples" / pathFromUtf8(m->displayName) / pathFromUtf8(s.name);
                    std::error_code ec;
                    if (fs::exists(to, ec)) throw ToolError(pathToUtf8(to.lexically_relative(project_.root)) + " is already imported: delete it first.");
                    packageManager_.importSample(*m, s);
                    if (!fs::exists(to, ec)) throw ToolError("The sample could not be copied (see console_read).");
                    return ToolResult::json({{"imported", pathToUtf8(to.lexically_relative(project_.root))}, {"scriptsBuilding", true}});
                }
                throw ToolError("No sample '" + name + "' in " + m->id + ": " + list.dump());
            },
    });

    tools_.add({
        .name = "project_settings_get",
        .title = "Get project settings",
        .description = "Project settings by section (Player, Network, Prediction, Physics, Rendering, Database, ...), as stored in "
                       "ProjectSettings/<Section>.json; Rendering (quality levels, shadows, render path, ...), Network and Prediction with the "
                       "defaults of what was never saved. engine_features says what is worth setting and what it costs.",
        .input = ToolSchema().string("section", "One section (default: all)"),
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                json all = settingsWithDefaults(project_.settings);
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
        .description = "Changes values of one project settings section (only the given keys; nested objects are merged; a key set to "
                       "null is removed). Other lists are replaced whole, but one of named objects takes an object by name: section 'Rendering', "
                       "{\"qualityLevels\": {\"High\": {\"antiAliasing\": \"msaa4\"}, \"*\": {\"textureMemoryMB\": 1024}}} changes the level High and then "
                       "every level, and keeps the rest. A new section (the game's own, e.g. 'Game': ProjectSettings/Game.json) is created. "
                       "The editor validates and applies them at once, like Edit > Project Settings. Packages are switched "
                       "with packages_set_enabled.",
        .input = ToolSchema()
                     .string("section", "Section, e.g. 'Network'", true)
                     .object("values", "Keys to change, e.g. {\"tickRate\": 30}", true),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                std::string section = args.string("section");
                json values = args.get("values");
                if (!values.is_object()) throw ToolError("'values' must be an object of keys to change.");
                json all = project_.settings.toJson();
                const json full = settingsWithDefaults(project_.settings);
                for (const auto& [name, value] : full.items())
                    if (lowerCase(name) == lowerCase(section)) section = name;
                if (!ProjectSettings::validSectionName(section))
                    throw ToolError("A section is a file of its name in ProjectSettings/: no folders or characters file names cannot have.");
                if (section == "Packages") throw ToolError("Use packages_set_enabled for packages.");
                json merged = all.contains(section) ? all[section] : json::object();
                if (section == "Player" && values.contains("icon") && values["icon"].is_string()) {  // a path or an asset id, as other tools take assets
                    const std::string text = values["icon"].get<std::string>();
                    const AssetInfo* icon = text.empty() ? nullptr : assets_.find(AssetDatabase::idFromString(text));
                    if (!text.empty() && !icon) icon = assets_.findByPath(projectPath(text, true));
                    if (!text.empty() && (!icon || icon->type != AssetType::Texture))
                        throw ToolError("Player.icon: '" + text + "' is not a picture under Assets/ (a path or an asset id; try assets_refresh).");
                    values["icon"] = icon ? AssetDatabase::idToString(icon->id) : std::string();
                }
                if (std::string error = patchSettings(merged, values, full.contains(section) ? full[section] : json::object()); !error.empty()) throw ToolError(error);
                // the engine's own sections are parsed from JSON; the others (packages', the game's) are kept as JSON: set as a
                // whole, so a key removed with null is gone (fromJson would merge it back)
                if (ProjectSettings().toJson().contains(section)) project_.settings.fromJson(json{{section, merged}});
                else project_.settings.section(section) = merged;
                saveProjectSettings();
                json after = project_.settings.toJson();
                return ToolResult::json({{section, after.contains(section) ? after[section] : merged}});
            },
    });
}

// ============================================================================ scripts, console, play mode, builds, view, docs

// The simulated network of play mode (the Play settings popup): from the tools, applied at once while it runs.
void EditorApp::applyNetworkArgs(const ToolArgs& args) {
    if (!args.has("latencyMs") && !args.has("jitterMs") && !args.has("lossPercent")) return;
    auto& n = play_.settings().network;
    if (args.has("latencyMs")) n.latencyMs = std::clamp(args.number("latencyMs"), 0.0, 2000.0);
    if (args.has("jitterMs")) n.jitterMs = std::clamp(args.number("jitterMs"), 0.0, 1000.0);
    if (args.has("lossPercent")) n.lossPercent = std::clamp(args.number("lossPercent"), 0.0, 100.0);
    if (play_.running()) play_.session()->setNetworkConditions(n);
}

void EditorApp::registerPlayTools() {
    tools_.add({
        .name = "shader_warmup_status",
        .title = "Shader warm-up status",
        .description =
            "The pipeline cache and the shader warm-up (docs/design/pipeline-cache.md): whether a warm-up runs and how far, the "
            "persistent cache (Library/ShaderCache: status, size), pipeline statistics (made, during gameplay, compiling, cache "
            "hits) and the latest pipelines compiled while the game was played (name, key, ms, the code that asked) - each is a "
            "possible stutter that the warm-up does not cover yet. Also the number of keys recorded in ProjectSettings/PipelineKeys.txt.",
        .input = ToolSchema().boolean("all", "List the latest pipelines of any phase, not only those made during gameplay"),
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                if (!scene_) throw ToolError("No renderer.");
                rhi::Device& device = scene_->device();
                const rhi::PipelineStats st = device.pipelineStats();
                const rhi::PipelineCacheInfo cache = device.pipelineCacheInfo();
                json recent = json::array();
                for (const rhi::PipelineEvent& e : device.recentPipelines(!args.boolean("all", false)))
                    recent.push_back({{"name", e.name},
                                      {"key", std::format("{:016x}", e.key)},
                                      {"ms", std::round(e.ms * 100.0) / 100.0},
                                      {"frame", e.frame},
                                      {"phase", rhi::pipelinePhaseName(e.phase)},
                                      {"background", e.background},
                                      {"waited", e.waited},
                                      {"cacheHit", e.cacheHit},
                                      {"createdAt", e.createdAt}});
                const render::ShaderWarmup* w = playWarmup_ ? playWarmup_->warmup() : projectSettings_.warmup() ? projectSettings_.warmup()->warmup() : nullptr;
                const size_t keys = projectOpen_ ? render::readPipelineKeys(project_.settingsDir() / "PipelineKeys.txt").size() : 0;
                return ToolResult::json({{"warmup", {{"running", w && w->running()}, {"progress", w ? w->progress() : 1.0f}, {"status", w ? w->status() : ""}}},
                                         {"phase", rhi::pipelinePhaseName(device.pipelinePhase())},
                                         {"cache", {{"enabled", cache.enabled}, {"loaded", cache.loaded}, {"firstLaunch", cache.firstLaunch},
                                                    {"status", cache.status}, {"path", cache.path}, {"loadedBytes", cache.loadedBytes},
                                                    {"savedBytes", cache.savedBytes}}},
                                         {"pipelines", {{"created", st.created}, {"background", st.background}, {"duringGameplay", st.duringGameplay},
                                                        {"pending", st.pending}, {"waits", st.waits}, {"cacheHits", st.cacheHits},
                                                        {"cacheMisses", st.cacheMisses}, {"compileMs", std::round(st.compileMs)}}},
                                         {"recordedKeys", keys},
                                         {"recent", recent}});
            },
    });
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
                if (!build_.scripts.job.running()) startScriptBuild();
                if (!build_.scripts.job.running()) throw ToolError("The build could not start (see console_read).");
                if (!args.boolean("wait", true)) return ToolResult::text("Building...");
                const auto maxWarnings = static_cast<size_t>(std::clamp<int64_t>(args.integer("maxWarnings", 20), 0, 500));
                ToolReply reply = call.defer();
                build_.scripts.waiters.push_back([this, reply, maxWarnings](bool ok) {
                    std::vector<std::string> raw;
                    {
                        raw = build_.scripts.messages();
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
        json out{{"running", play_.running()}};
        if (!play_.running()) return out;
        json worlds = json::array({"server"});
        for (int i = 0; i < play_.session()->clientCount(); ++i) worlds.push_back("client" + std::to_string(i));
        out["paused"] = play_.paused();
        out["time"] = play_.session()->time();
        out["worlds"] = std::move(worlds);
        out["serverEntities"] = play_.viewedInstance() ? play_.viewedInstance()->world().entityCount() : 0;
        out["network"] = {{"latencyMs", play_.settings().network.latencyMs}, {"jitterMs", play_.settings().network.jitterMs}, {"lossPercent", play_.settings().network.lossPercent}};
        out["viewedWorld"] = play_.viewedKey();
        out["gameClient"] = game_.clientIndex();
        // each client's prediction of its own character: how often the server disagreed (corrections, the last one's
        // size), commands not confirmed yet, steps the root motion of an action drove (rootMotion.drive)
        json clients = json::array();
        for (int i = 0; i < play_.session()->clientCount(); ++i) {
            const ClientHost& c = play_.session()->client(i);
            const ClientHost::PredictionStats& p = c.predictionStats();
            clients.push_back({{"world", "client" + std::to_string(i)},
                               {"predictedEntity", c.predictedEntity()},
                               {"prediction",
                                {{"corrections", p.corrections},
                                 {"lastError", p.lastError},
                                 {"unacknowledged", p.unacknowledged},
                                 {"drivenSteps", p.drivenSteps}}}});
        }
        out["clients"] = std::move(clients);
        return out;
    };

    tools_.add({
        .name = "play_start",
        .title = "Start play mode",
        .description =
            "Starts play mode: a server and N clients in the editor, connected through a simulated network, running the edited "
            "scene and the game's C# code (scripts are built first if they changed). Inspect the worlds with "
            "scene_list_entities(world='server'|'client0'), watch console_read, look with view_screenshot.",
        .input = ToolSchema()
                     .integer("clients", "Number of clients (default: as set in the editor)")
                     .number("latencyMs", "Simulated network: one-way delay in ms (default: as set in the editor)")
                     .number("jitterMs", "Simulated network: random extra delay in ms")
                     .number("lossPercent", "Simulated network: packets lost, 0 to 100"),
        .timeoutSeconds = 600,
        .handler =
            [this, playStatus](const ToolArgs& args, ToolCall& call) {
                requireProject();
                if (play_.running()) return ToolResult::json(playStatus());
                if (args.has("clients")) play_.settings().clientCount = static_cast<int>(std::clamp<int64_t>(args.integer("clients"), 0, 16));
                applyNetworkArgs(args);
                if (!build_.scripts.job.running() && scriptsOutdated()) startScriptBuild();
                startPlay();
                if (play_.running()) return ToolResult::json(playStatus());
                if (!build_.scripts.playAfter) throw ToolError("Play mode could not start (see console_read).");
                ToolReply reply = call.defer();  // waiting for the script build
                build_.scripts.waiters.push_back([this, reply, playStatus](bool ok) {
                    if (play_.running()) reply.finish(ToolResult::json(playStatus()));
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
                if (!play_.running()) return ToolResult::text("Play mode was not running.");
                stopPlay();
                return ToolResult::text("Stopped.");
            },
    });

    tools_.add({
        .name = "play_status",
        .title = "Play mode status",
        .description = "Whether play mode runs, its worlds (server, client0, ...), time and pause state, and every client's "
                       "prediction of its character (corrections, lastError in m, unacknowledged commands, drivenSteps: steps "
                       "the root motion of an action moved).",
        .readOnly = true,
        .handler = [playStatus](const ToolArgs&, ToolCall&) { return ToolResult::json(playStatus()); },
    });

    tools_.add({
        .name = "play_control",
        .title = "Pause / step / view",
        .description = "Controls running play mode: pause or resume, advance one frame while paused, change the time scale, "
                       "choose which world the Scene view and the Hierarchy show (and the scene tools' 'server' world: any "
                       "map instance, see list_instances), and which client the Game view shows (view_screenshot captures either).",
        .input = ToolSchema()
                     .boolean("paused", "Pause (true) or resume (false)")
                     .boolean("step", "Advance one frame (while paused)")
                     .number("timeScale", "Game speed, 1 = normal")
                     .string("view", "World in the Scene view: 'server' or 'client0', 'client1', ...")
                     .integer("instance", "Which map instance 'server' is (an id from list_instances; also switches the view to it)")
                     .integer("gameClient", "Client in the Game view (0, 1, ...): its camera, and it gets the keyboard / mouse")
                     .number("latencyMs", "Simulated network: one-way delay in ms")
                     .number("jitterMs", "Simulated network: random extra delay in ms")
                     .number("lossPercent", "Simulated network: packets lost, 0 to 100"),
        .handler =
            [this, playStatus](const ToolArgs& args, ToolCall&) {
                requireProject();
                if (!play_.running()) throw ToolError("Play mode is not running (play_start).");
                if (args.has("paused")) play_.setPaused(args.boolean("paused", play_.paused()));
                if (args.boolean("step", false)) play_.stepOnce();
                if (args.has("timeScale")) play_.setTimeScale(static_cast<float>(std::clamp(args.number("timeScale"), 0.0, 10.0)));
                if (args.has("view")) {
                    const std::string view = args.string("view");
                    if (view == "server") play_.view(0);
                    else if (view.rfind("client", 0) == 0 && std::atoi(view.c_str() + 6) < play_.session()->clientCount())
                        play_.view(1 + std::atoi(view.c_str() + 6));
                    else throw ToolError("view must be 'server' or 'client0'..'client" + std::to_string(play_.session()->clientCount() - 1) + "'");
                }
                applyNetworkArgs(args);
                if (args.has("instance")) {
                    const auto id = static_cast<MapInstanceId>(args.integer("instance"));
                    if (!play_.session()->server().instance(id)) throw ToolError("No map instance " + std::to_string(id) + " (list_instances).");
                    play_.viewInstance(id);
                }
                if (args.has("gameClient")) {
                    const int64_t client = args.integer("gameClient");
                    if (client < 0 || client >= play_.session()->clientCount())
                        throw ToolError("gameClient must be 0.." + std::to_string(play_.session()->clientCount() - 1));
                    game_.showClient(static_cast<int>(client));
                }
                return ToolResult::json(playStatus());
            },
    });

    tools_.add({
        .name = "net_simulate",
        .title = "Simulated network per client",
        .description =
            "Play mode's simulated network (docs/design/realtime-interactions.md): sets the conditions between the server and "
            "every client, or one client (`client`), from a preset or values; `clear` gives a client back the shared ones. "
            "Returns each client's conditions and what it measures: round trip, its jitter, clock sync, and the delay D of "
            "every high-fidelity group it sees (Engaged / Observing).",
        .input = ToolSchema()
                     .integer("client", "Only this client (0, 1, ...); left out: everyone")
                     .string("preset", "lan | good (20 ms ping) | average (80 ms) | poor (150 ms) | bad (250 ms, duplicates, reordering)")
                     .number("latencyMs", "One-way delay in ms")
                     .number("jitterMs", "Random extra delay, +/- ms")
                     .number("lossPercent", "Packets lost, 0 to 100")
                     .number("duplicatePercent", "Packets delivered twice, 0 to 100")
                     .number("reorderPercent", "Packets held back behind later ones, 0 to 100")
                     .number("kilobytesPerSecond", "What the connection to the client carries (0: no limit); more queues up, then gets lost")
                     .boolean("clear", "With `client`: back to the shared conditions"),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                if (!play_.running()) throw ToolError("Play mode is not running (play_start).");
                const int count = play_.session()->clientCount();
                const int only = args.has("client") ? static_cast<int>(args.integer("client")) : -1;
                if (args.has("client") && (only < 0 || only >= count)) throw ToolError("client must be 0.." + std::to_string(count - 1));
                NetConditions c = play_.settings().network;
                if (only >= 0) play_.session()->clientNetworkConditions(only, c);
                if (args.has("preset")) {
                    const std::string p = args.string("preset");
                    if (p == "lan") c = {.latencyMs = 1};
                    else if (p == "good") c = {.latencyMs = 10, .jitterMs = 3};
                    else if (p == "average") c = {.latencyMs = 40, .jitterMs = 10, .lossPercent = 1};
                    else if (p == "poor") c = {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2};
                    else if (p == "bad") c = {.latencyMs = 125, .jitterMs = 40, .lossPercent = 5, .duplicatePercent = 1, .reorderPercent = 5};
                    else throw ToolError("preset must be lan, good, average, poor or bad");
                }
                if (args.has("latencyMs")) c.latencyMs = std::clamp(args.number("latencyMs"), 0.0, 2000.0);
                if (args.has("jitterMs")) c.jitterMs = std::clamp(args.number("jitterMs"), 0.0, 1000.0);
                if (args.has("lossPercent")) c.lossPercent = std::clamp(args.number("lossPercent"), 0.0, 100.0);
                if (args.has("duplicatePercent")) c.duplicatePercent = std::clamp(args.number("duplicatePercent"), 0.0, 100.0);
                if (args.has("reorderPercent")) c.reorderPercent = std::clamp(args.number("reorderPercent"), 0.0, 100.0);
                if (args.has("kilobytesPerSecond")) c.kilobytesPerSecond = std::max(args.number("kilobytesPerSecond"), 0.0);
                const bool change = args.has("preset") || args.has("latencyMs") || args.has("jitterMs") || args.has("lossPercent") ||
                                    args.has("duplicatePercent") || args.has("reorderPercent") || args.has("kilobytesPerSecond");
                if (only >= 0 && args.boolean("clear", false)) play_.session()->clearClientNetworkConditions(only);
                else if (only >= 0 && change) play_.session()->setClientNetworkConditions(only, c);
                else if (change) {
                    play_.settings().network = c;
                    play_.session()->setNetworkConditions(c);
                    for (int i = 0; i < count; ++i) play_.session()->clearClientNetworkConditions(i);
                }
                json clients = json::array();
                for (int i = 0; i < count; ++i) {
                    NetConditions n = play_.settings().network;
                    const bool own = play_.session()->clientNetworkConditions(i, n);
                    ClientHost& client = play_.session()->client(i);
                    json groups = json::array();
                    for (const ClientGroup& g : client.groupViews().groups())
                        groups.push_back({{"group", g.id},
                                          {"tier", g.tier == ViewTier::Engaged ? "Engaged" : "Observing"},
                                          {"delayMs", static_cast<double>(client.groupViews().groupDelay(g.id)) * 1e-3}});
                    clients.push_back({{"client", i},
                                       {"own", own},
                                       {"latencyMs", n.latencyMs},
                                       {"jitterMs", n.jitterMs},
                                       {"lossPercent", n.lossPercent},
                                       {"duplicatePercent", n.duplicatePercent},
                                       {"reorderPercent", n.reorderPercent},
                                       {"kilobytesPerSecond", n.kilobytesPerSecond},
                                       {"measuredRttMs", client.clock().rttMs()},
                                       {"measuredJitterMs", client.clock().jitterMs()},
                                       {"clockSynced", client.clock().synced()},
                                       {"groups", std::move(groups)}});
                }
                return ToolResult::json({{"clients", std::move(clients)}});
            },
    });

    tools_.add({
        .name = "net_telemetry",
        .title = "What the server measured of each player",
        .description =
            "In play mode: per player of a map instance, what the server measured (docs/design/realtime-interactions.md, stage 8): "
            "round trip, loss, how late its inputs arrive, inputs clamped (too old / from the future), over a channel's rate, "
            "refused by the game's validators, view delays cut down to what its lag allows, its clock's rate and whether it is "
            "suspected of running fast, interactions it judged and how many at the limit; and the instance's aggregates "
            "(means, 95th percentiles, sums, suspects). `file` also writes it there (JSON).",
        .input = ToolSchema()
                     .integer("instance", "The map instance's id (default: the first)")
                     .string("file", "Also write the JSON to this file (relative to the project)"),
        .readOnly = false,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                if (!play_.running()) throw ToolError("Play mode is not running (play_start).");
                MapInstance* instance = play_.session()->server().defaultInstance();
                if (args.has("instance")) instance = play_.session()->server().instance(static_cast<MapInstanceId>(args.integer("instance")));
                if (!instance) throw ToolError("No such map instance (list_instances).");
                json out = instance->telemetryJson();
                if (args.has("file")) {
                    const std::filesystem::path file = project_.root / std::filesystem::path(args.string("file"));
                    std::error_code ec;
                    std::filesystem::create_directories(file.parent_path(), ec);
                    std::ofstream f(file, std::ios::binary);
                    if (!f) throw ToolError("Cannot write " + args.string("file"));
                    f << out.dump(2);
                }
                return ToolResult::json(out);
            },
    });

    tools_.add({
        .name = "play_input",
        .title = "Simulate player input",
        .description =
            "Plays the player for one client of running play mode: presses, holds or releases an input action (Project Settings > "
            "Input: 'Player/Jump' or just 'Jump') or holds an axis / Vector2 value, as if the player did it with a key or a stick "
            "(the Game view does not need focus, any client works). mode 'press': a short press (0.1 s); 'hold': held for "
            "'seconds' (0 = until released; longer than an action's hold time completes a Hold interaction, e.g. Interact); "
            "'value': x (and y for Vector2) for 'seconds', e.g. Move x=0 y=1 for 2 s walks forward; 'release'; 'releaseAll'. "
            "To test a whole scenario in one call give play_run a list of timed 'inputs' instead.",
        .input = ToolSchema()
                     .string("action", "Input action, 'Map/Action' or 'Action' (not needed for releaseAll)")
                     .choice("mode", "What to do (default press)", {"press", "hold", "value", "release", "releaseAll"})
                     .integer("client", "Client index 0, 1, ... (default: the client in the Game view)")
                     .number("seconds", "press / hold / value: how long (press default 0.1, hold / value default 0 = until released)")
                     .number("x", "value: X (axis value, stick right; default 1)")
                     .number("y", "value: Y (stick up; default 0)"),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                const std::string done = applyPlayInput(args.all());
                json held = json::array();
                const int client = static_cast<int>(args.integer("client", game_.clientIndex()));
                const ClientHost& host = play_.session()->client(client);
                for (const auto& h : host.simulatedActions())
                    held.push_back({{"action", h.action}, {"x", h.x}, {"y", h.y}, {"secondsLeft", h.until > 0 ? json(std::max(0.0, h.until - host.clientTime())) : json("until released")}});
                return ToolResult::json({{"done", done}, {"held", held}});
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
            "'untilCount' entities. 'inputs' plays the player meanwhile: timed play_input steps, e.g. [{\"at\": 0.5, \"action\": \"Move\", \"mode\": \"value\", \"y\": 1, \"seconds\": 2}, {\"at\": 3, \"action\": \"Interact\", \"mode\": \"hold\", \"seconds\": 0.6}] "
            "(walk forward for 2 s, then hold Interact); every held action is released when the run ends. Use it instead of "
            "polling play_status / console_read.",
        .input = ToolSchema()
                     .number("seconds", "Game time to run (default 5, at most 300)")
                     .string("untilLog", "Stop as soon as a log line contains this text (case-insensitive)")
                     .string("untilComponent", "Stop as soon as this many entities have this component (see untilCount)")
                     .integer("untilCount", "For untilComponent (default 1)")
                     .string("world", "World for untilComponent: 'server' (default), 'client0', ...")
                     .boolean("stopOnError", "Stop at the first error in the console (default true)")
                     .boolean("stop", "Stop play mode afterwards (default false: it keeps running for scene_list_entities etc.)")
                     .integer("clients", "Number of clients when play mode has to start")
                     .integer("logLines", "How many of the last log lines to return (default 30)")
                     .property("inputs",
                               {{"type", "array"},
                                {"description", "Timed player input during the run: play_input's arguments plus 'at' (seconds after the start)"},
                                {"items",
                                 {{"type", "object"},
                                  {"properties",
                                   {{"at", {{"type", "number"}}},
                                    {"action", {{"type", "string"}}},
                                    {"mode", {{"type", "string"}, {"enum", {"press", "hold", "value", "release", "releaseAll"}}}},
                                    {"client", {{"type", "integer"}}},
                                    {"seconds", {{"type", "number"}}},
                                    {"x", {{"type", "number"}}},
                                    {"y", {{"type", "number"}}}}},
                                  {"required", {"at"}}}}}),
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
                if (args.has("inputs")) {
                    const json& inputs = args.get("inputs");
                    if (!inputs.is_array()) throw ToolError("inputs is a list of {at, action, mode, ...}.");
                    for (const json& step : inputs) {
                        if (!step.is_object() || !step.contains("at") || !step["at"].is_number()) throw ToolError("Every input needs 'at' (seconds).");
                        watch.inputs.push_back({std::max(0.0, step["at"].get<double>()), step});
                    }
                    std::stable_sort(watch.inputs.begin(), watch.inputs.end(), [](const auto& a, const auto& b) { return a.at < b.at; });
                }
                watch.reply = call.defer();

                // starts watching once play mode runs (now, or after the script build)
                auto begin = [this](PlayWatch w) {
                    play_.setPaused(false);
                    w.startTime = play_.session()->time();
                    const double speed = std::max(static_cast<double>(play_.timeScale()), 0.05);
                    w.wallDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<int64_t>((w.seconds / speed + 30.0) * 1000.0));
                    if (MapInstance* viewed = play_.viewedInstance()) w.countsBefore = componentCounts(viewed->world());
                    playWatches_.push_back(std::move(w));
                };
                if (play_.running()) {
                    begin(std::move(watch));
                    return ToolResult{};
                }
                if (args.has("clients")) play_.settings().clientCount = static_cast<int>(std::clamp<int64_t>(args.integer("clients"), 0, 16));
                if (!build_.scripts.job.running() && scriptsOutdated()) startScriptBuild();
                startPlay();
                if (play_.running()) {
                    begin(std::move(watch));
                    return ToolResult{};
                }
                if (!build_.scripts.playAfter) {
                    watch.reply.finish(ToolResult::error("Play mode could not start (see console_read)."));
                    return ToolResult{};
                }
                build_.scripts.waiters.push_back([this, begin, watch](bool ok) mutable {
                    if (play_.running()) begin(std::move(watch));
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
            "(if the game has one) and the clients (separate processes). background (default: true when the editor itself runs in "
            "the background): no windows at all - the server without a console (its output: game_log), the clients hidden, drawing "
            "offscreen, silent, at a lower priority, each with an automation endpoint the build_client_* tools use (status, input, "
            "pointer, UI, screenshots). game_stop ends them. Web: a site for browsers (Builds/Web/<Game>); an installed engine needs no "
            "other tools for it. run = true serves it on this computer only (the address: console_read) and opens the browser, unless "
            "background.",
        .input = ToolSchema()
                     .boolean("run", "Start the server and clients afterwards (default false)")
                     .choice("platform", "Target platform (default: as set in Build Settings)", {"Windows", "Linux", "macOS", "Web"})
                     .boolean("serverOnly", "Only the dedicated server")
                     .boolean("background", "run: without windows, for testing (default: as the editor runs)"),
        .timeoutSeconds = 1800,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                requireEditMode();
                if (build_.game.job.running()) throw ToolError("A game build is already running.");
                if (args.has("platform")) {
                    const std::string want = lowerCase(args.string("platform"));
                    const auto& platforms = gamePlatforms();
                    bool found = false;
                    for (size_t i = 0; i < platforms.size(); ++i)
                        if (lowerCase(platforms[i].name) == want) {
                            build_.game.target = static_cast<int>(i);
                            found = true;
                        }
                    if (!found) throw ToolError("Unknown platform '" + args.string("platform") + "'.");
                }
                if (args.has("serverOnly")) build_.game.serverOnly = args.boolean("serverOnly", false);
                if (edit_.dirty()) {  // the build takes what is on disk
                    if (edit_.file().empty()) throw ToolError("The scene is unsaved and has no file: scene_save with a path first.");
                    if (!scenes_.save()) throw ToolError("The scene could not be saved.");
                }
                for (AssetDocument* d : AssetDocument::allUnsaved())
                    if (!d->save()) throw ToolError("The window " + d->name() + " has unsaved changes and could not be saved (see console_read).");
                build_.game.inBackground = args.boolean("background", options_.background);
                startGameBuild(args.boolean("run", false));
                if (!build_.game.busy()) throw ToolError("The build did not start" + (build_.game.error.empty() ? std::string() : ": " + build_.game.error) + " (see console_read).");
                ToolReply reply = call.defer();
                build_.game.waiters.push_back([this, reply](bool ok) {
                    if (!ok) {
                        reply.finish(ToolResult::error("The game build failed: " + (build_.game.error.empty() ? std::string("see console_read") : build_.game.error)));
                        return;
                    }
                    reply.finish(ToolResult::json({{"ok", true}, {"folder", pathToUtf8(project_.buildsDir())}, {"runningProcesses", build_.running.size()}}));
                });
                return ToolResult{};
            },
    });

    tools_.add({
        .name = "game_stop",
        .title = "Stop running game",
        .description = "Stops the game server and clients started by game_build(run = true) or Build And Run (also those running in the "
                       "background).",
        .handler =
            [this](const ToolArgs&, ToolCall&) {
                const size_t count = build_.running.size();
                stopGame();
                return ToolResult::text("Stopped " + std::to_string(count) + " process(es).");
            },
    });

    tools_.add({
        .name = "editor_focus_window",
        .title = "Show an editor window",
        .description = "Opens an editor window and brings its tab to the front (on the next frame), e.g. before a screenshot or to show "
                       "the user something. Ids: Viewport (Scene view), Game, Hierarchy, Inspector, Content (Project), Console, Network, "
                       "PlaySettings, ProjectSettings, BuildSettings, PackageManager, InputActions, Events, Prefs, Maps, Instances, "
                       "CodeEditor, Preferences, AiAssistants, and the ids of package windows.",
        .input = ToolSchema().string("id", "Window id, e.g. 'Inspector'", true),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                const std::string id = args.string("id");
                if (id.empty() || id.size() > 64) throw ToolError("Give a window id, e.g. 'Inspector'.");
                // Every window asks whether it is open, so the ones there are are known; a document's own window (a shader
                // graph) is only there while it is open.
                const bool document = !settings_.windows.contains(id) && ImGui::FindWindowByName(("###" + id).c_str());
                if (id != "Viewport" && !document && !settings_.windows.contains(id)) {
                    std::string known = "Viewport";
                    for (const auto& [name, open] : settings_.windows) known += ", " + name;
                    throw ToolError("No window '" + id + "'. Windows: " + known);
                }
                if (id != "Viewport" && !document) windowOpen(id) = true;  // the Scene view is always there
                focusTabRequest_ = id;
                return ToolResult::text("Window " + id + " is shown from the next frame.");
            },
    });

    tools_.add({
        .name = "view_pick",
        .title = "Pick in the scene view",
        .description = "What is at a point of the Scene view, or inside a rectangle (box selection), exactly as a click or a drag of the "
                       "mouse would pick it: models by their mesh (a rectangle: by the center of their bounds), lights, cameras and "
                       "entities without a model by their icon; locked entities are skipped. Coordinates are 0..1 across the view "
                       "(0,0 = top left). Selects what it found unless select = false.",
        .input = ToolSchema()
                     .number("x", "Point (or the rectangle's first corner), 0..1 from the left", true)
                     .number("y", "0..1 from the top", true)
                     .number("x2", "The rectangle's other corner (optional: without it, a point)")
                     .number("y2", "")
                     .boolean("select", "Select what was found (default true)"),
        .readOnly = false,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                if (sceneView_.size().x <= 1 || sceneView_.size().y <= 1) throw ToolError("The Scene view is not on screen.");
                auto at = [&](double x, double y) { return sceneView_.pointAt(static_cast<float>(x), static_cast<float>(y)); };
                const ImVec2 a = at(args.number("x"), args.number("y"));
                std::vector<EntityId> found;
                if (args.has("x2") && args.has("y2")) {
                    const ImVec2 b = at(args.number("x2"), args.number("y2"));
                    found = sceneView_.entitiesInRect(ImVec2(std::min(a.x, b.x), std::min(a.y, b.y)), ImVec2(std::max(a.x, b.x), std::max(a.y, b.y)));
                } else {
                    if (const EntityId hit = sceneView_.pickWithIcons(a); hit != kInvalidEntity) found.push_back(hit);
                }
                if (args.boolean("select", true)) {
                    if (play_.running()) selection_.setPrimary(found.empty() ? kInvalidEntity : found.back());
                    else managedSelect(found);
                }
                json list = json::array();
                World* world = viewedWorld();
                for (EntityId e : found) {
                    const Name* n = world && world->alive(e) ? world->get<Name>(e) : nullptr;
                    list.push_back({{"id", e}, {"name", n ? std::string(n->text) : std::string()}});
                }
                return ToolResult::json({{"entities", list}});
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
                if (args.has("position")) sceneView_.camera().position = args.vec3("position");
                if (args.has("lookAt")) {
                    const Vec3 d = args.vec3("lookAt") - sceneView_.camera().position;
                    const float len = std::sqrt(lengthSq(d));
                    if (len > 1e-4f) {
                        sceneView_.camera().yaw = std::atan2(-d.x, -d.z);
                        sceneView_.camera().pitch = std::clamp(std::asin(d.y / len), -1.55f, 1.55f);
                    }
                }
                const Vec3 f = sceneView_.camera().forward();
                return ToolResult::json({{"position", {sceneView_.camera().position.x, sceneView_.camera().position.y, sceneView_.camera().position.z}},
                                         {"forward", {f.x, f.y, f.z}},
                                         {"yaw", sceneView_.camera().yaw},
                                         {"pitch", sceneView_.camera().pitch}});
            },
    });

    tools_.add({
        .name = "view_screenshot",
        .title = "Screenshot of the scene or game view",
        .description =
            "A PNG picture of the Scene view (the edited scene, or the play mode world shown in it, from the editor's camera, "
            "without editor overlays) or of the Game view (view = 'game': what the player sees through the scene's camera entity; "
            "in play mode the camera of the client in the Game view). Scene view pictures can come from another camera "
            "(position/lookAt, restored afterwards) or frame an entity. A view that is a tab behind another one is brought to the "
            "front first. Use it to check what you built.",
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
                // a minimized or hidden window (the background) draws offscreen while the screenshot waits
                ScreenshotJob job;
                job.maxWidth = static_cast<uint32_t>(std::clamp<int64_t>(args.integer("maxWidth", 1024), 64, 4096));
                job.game = args.string("view", "scene") == "game";
                const bool moves = args.has("position") || args.has("lookAt") || args.has("entity");
                if (job.game && moves) throw ToolError("position / lookAt / entity move the Scene view's camera: the Game view shows the scene's camera entity.");
                if (moves) {
                    job.restoreCamera = true;
                    job.frames = 20;  // clouds, SSGI, TAA gather over frames: at a new place the first ones are streaky and noisy
                    job.savedCamera = sceneView_.camera();
                    if (args.has("entity")) {
                        const auto e = static_cast<EntityId>(args.integer("entity"));
                        World* world = viewedWorld();
                        if (!world || !world->alive(e)) throw ToolError("No entity " + std::to_string(e) + " in the viewed world.");
                        const ComponentId tid = world->registry().idOf(kTransformName);
                        if (const auto* t = tid != kInvalidComponent ? static_cast<const Transform*>(world->get(tid, e)) : nullptr)
                            sceneView_.camera().focus(t->position, 15.0f);
                        sceneView_.focusOn(e);
                    }
                    if (args.has("position")) sceneView_.camera().position = args.vec3("position");
                    if (args.has("lookAt")) {
                        const Vec3 d = args.vec3("lookAt") - sceneView_.camera().position;
                        const float len = std::sqrt(lengthSq(d));
                        if (len > 1e-4f) {
                            sceneView_.camera().yaw = std::atan2(-d.x, -d.z);
                            sceneView_.camera().pitch = std::clamp(std::asin(d.y / len), -1.55f, 1.55f);
                        }
                    }
                }
                job.reply = call.defer();
                screenshots_.push_back(std::move(job));
                return ToolResult{};
            },
    });

    // The C# API and the documentation: Engine.Tools answers (the same commands work without the editor).
    auto failed = [](int code, const std::string& output) {
        return ToolResult::error("Engine.Tools failed (exit code " + std::to_string(code) + "): " + output +
                                 (output.empty() ? "is the engine built? (build.bat writes bin/tools/Engine.Tools.dll)" : ""));
    };

    tools_.add({
        .name = "docs_list",
        .title = "List documentation",
        .description = "Pages of the engine's manual, tutorials and every package's manual (how scripting works, components, systems, "
                       "networking, single-player games, physics, rendering, database, ...). Read one with docs_read. Pages of packages "
                       "the project does not use are marked packageDisabled. Without the editor: Engine.Tools docs list.",
        .readOnly = true,
        .timeoutSeconds = 60,
        .handler =
            [this, failed](const ToolArgs& args, ToolCall& call) {
                return runEngineTools(call, {"docs", "list", "--json"},
                                      [failed](int code, const std::string& output) {
                                          if (code != 0) return failed(code, output);
                                          const json pages = json::parse(output, nullptr, false);
                                          if (!pages.is_object()) return ToolResult::error("Engine.Tools: not JSON: " + output);
                                          return ToolResult::json(pages);
                                      });
            },
    });

    tools_.add({
        .name = "docs_read",
        .title = "Read documentation",
        .description = "One page of the documentation (Markdown), by id from docs_list, e.g. 'manual/02-scripting' or "
                       "'packages/me.physics/index'. Without the editor: Engine.Tools docs read <id>.",
        .input = ToolSchema().string("id", "Page id", true),
        .readOnly = true,
        .timeoutSeconds = 60,
        .handler =
            [this, failed](const ToolArgs& args, ToolCall& call) {
                return runEngineTools(call, {"docs", "read", args.string("id")},
                                      [failed](int code, const std::string& output) {
                                          if (code == 1) return ToolResult::error(output);  // no such page
                                          if (code != 0) return failed(code, output);
                                          return ToolResult::text(output);
                                      });
            },
    });

    tools_.add({
        .name = "csharp_api_search",
        .title = "Search the C# API",
        .description =
            "Searches the engine's C# API reference (Engine.Managed and the assemblies of the packages this project uses: World, "
            "EntityId, systems, Net, Session, SaveGames, events, physics, database, ...) by name or words of the description. With an "
            "exact type name (e.g. 'MultiEngine.World' or 'World') it returns that type with all its members and examples. Every result "
            "names its package; includeDisabled also searches packages the project does not use (marked '(package X is disabled)'). "
            "Check an API here before using a type or method the project does not use yet. Without the editor: Engine.Tools api <query>.",
        .input = ToolSchema()
                     .string("query", "Words or a name, e.g. 'raycast', 'Instantiate', 'MultiEngine.ServerSystem'", true)
                     .integer("limit", "At most this many results (default 25)")
                     .boolean("includeDisabled", "Also packages the project does not use (default false)"),
        .readOnly = true,
        .timeoutSeconds = 60,
        .handler =
            [this, failed](const ToolArgs& args, ToolCall& call) {
                std::vector<std::string> command = {"api", args.string("query"), "--limit",
                                                    std::to_string(std::clamp<int64_t>(args.integer("limit", 25), 1, 200))};
                if (args.boolean("includeDisabled", false)) command.push_back("--all");
                return runEngineTools(call, std::move(command), [failed](int code, const std::string& output) {
                    return code == 0 ? ToolResult::text(output) : failed(code, output);
                });
            },
    });

    tools_.add({
        .name = "api_overview",
        .title = "Overview of the C# API",
        .description =
            "A map of the engine's C# API for this project: one line per public type (what it is for), grouped by package (only the "
            "packages the project uses) and namespace, a few thousand tokens. Read it once to know what exists; then csharp_api_search "
            "for a type's members and examples. 'filter' narrows it to a package ('me.physics', 'core') or a namespace "
            "('MultiEngine.Editor'). The same text is in Library/AI/api-overview.md of the project (kept up to date by the editor) and "
            "comes from Engine.Tools api-overview without the editor.",
        .input = ToolSchema().string("filter", "A package id or a namespace (default: everything the project uses)"),
        .readOnly = true,
        .timeoutSeconds = 60,
        .handler =
            [this, failed](const ToolArgs& args, ToolCall& call) {
                std::vector<std::string> command = {"api-overview"};
                if (args.has("filter") && !args.string("filter").empty()) command.push_back(args.string("filter"));
                return runEngineTools(call, std::move(command), [failed](int code, const std::string& output) {
                    return code == 0 ? ToolResult::text(output) : failed(code, output);
                });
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
