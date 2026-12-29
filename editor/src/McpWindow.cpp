// AI assistants: the editor's MCP server (mcp/McpServer.h) and its window
// (Window > AI Assistants (MCP)): status, how to connect Claude Code / Claude Desktop / Cursor /
// VS Code, connected clients, which tools they may use, and what they did.
//
// Settings are per user (editor settings, "mcp"): enabled, port, read-only mode, switched-off tools.
#include <algorithm>
#include <cmath>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <ctime>
#include <fstream>
#include <iterator>

#include <imgui.h>

#include "AgentService.h"
#include "AiAssistantsPanel.h"
#include "EditorOptions.h"
#include "EditorSettings.h"
#include "ProjectTools.h"
#include "ToolRegistryImpl.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"
#include "me/editor/Widgets.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/core/Log.h"
#include "mcp/McpServer.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

// What every AI client is told when it connects (MCP "instructions").
const char* kInstructions =
    "This is the Multi Engine editor: a game engine for networked (MMO-style) games with an authoritative server, "
    "a C++ core and gameplay written only in C#.\n"
    "- The world is ECS: entities are ids with components (plain data structs); behaviour lives in C# systems. "
    "Components and network messages go to Scripts/Shared, server systems to Scripts/Server, client systems to Scripts/Client, "
    "editor extensions (MultiEngine.Editor: windows, menu items, inspectors) to Scripts/Editor. C# never goes into Assets/ and "
    "content (scenes, prefabs, models, ...) only into Assets/ (Scenes/, Prefabs/, Models/, Textures/, Materials/, ...): the file "
    "tools refuse other places.\n"
    "- Keep big scenes navigable with Hierarchy folders: 'folder' in scene_create_entities, scene_organize to move entities.\n"
    "- The editor edits a scene (a list of entities with component values). Server-side things (spawners, player starts) "
    "are entities with the ServerOnly component that server systems read; client-only things (the camera) have ClientOnly; "
    "level geometry that never moves and has no game data (rocks, buildings, trees, terrain) has Static (never replicated). "
    "Play mode runs a server and N clients inside the editor.\n"
    "- Controls are input actions (ProjectSettings/Input.json: maps, actions, bindings) that client systems read with "
    "Input.Action(\"Name\"); the camera is an entity with Camera + ClientOnly moved by a client system.\n"
    "- A new game: project_create. Its gameType and preset (the settings it starts with, by the kind of game) should fit what the user wants "
    "to make; ask when that is not clear. Every setting can be changed later.\n"
    "- Start with project_info; the project's AGENTS.md (if there is one) has its conventions. Read components_list before "
    "creating or changing entities. When project_info has engineUpdate, a newer engine release exists: engine_updates says what "
    "changed; tell the user when it matters for the work, and never update without being asked. Before writing C# for the first time, read docs_read('manual/02-scripting') and "
    "api_overview (the API of the packages this project uses, one line per type). Do not guess the engine's API: check a "
    "type or method the project does not use yet with csharp_api_search first.\n"
    "- Save tokens and time: csharp_outline / csharp_find / files_search before reading whole files; file_edit (only the "
    "changed parts) instead of rewriting files; csharp_check after every code change (about a second, no build), "
    "scripts_build only to load the code; scene_create_entities / scene_update_entities for many entities at once; "
    "play_run to test (runs play mode and reports errors, log and what changed) instead of polling.\n"
    "- Every scene change is one undo step (scene_undo). Save with scene_save when the user wants it kept. File tools "
    "(file_write, file_edit, file_move, file_delete) are undo steps of the Project window (scene_undo with history 'files').\n"
    "- Check your work: play_run, view_screenshot (the Scene view; view='game' for what the player sees), console_read.\n"
    "- The user may be doing something else (even playing a full-screen game): work without their screen, mouse or keyboard. "
    "editor_start (Engine.Tools mcp) runs an editor in the background - no window, no focus, no sound. When you are done with an editor "
    "you started, stop play mode and close it with editor_quit; a forgotten one closes itself after a while without tool calls (unsaved "
    "changes are kept: project_info restoredUnsaved), then editor_start starts it again. Never close the user's own editor without being asked. Read the editor as data "
    "first: editor_state (windows, dialogs with their buttons, tasks, new errors), editor_ui_tree (the widgets of a window, with "
    "paths), then act with editor_ui_action (click, setValue, select, key ... by path); wait with editor_wait instead of polling. "
    "Screenshots (editor_screenshot, view_screenshot) only to judge how something looks. In play mode: play_run with inputs, "
    "play_pointer for the mouse, ui_interact for the game's UI; a built game: game_build(run, background) and build_client_*.\n"
    "- engine_features lists what the engine can do, with its state in the project, what is missing and what it costs. Look at it when you "
    "set up how a game looks or performs or make its graphics menu, so that nothing useful is left out because you did not know of it. "
    "Choose freely: more features cost frame time, and leaving some out needs no explanation.\n"
    "- Units: metres, Y is up, angles in radians. Asset references accept project paths like 'Assets/Models/Tree.fbx'.\n"
    "- Packages (physics, rendering, database, version control, profiler, ...) add tools with their own prefixes.";


std::string timeOfDay(std::chrono::system_clock::time_point t) {
    const std::time_t tt = std::chrono::system_clock::to_time_t(t);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &tt);
#else
    localtime_r(&tt, &tm);
#endif
    char buf[16];
    std::strftime(buf, sizeof(buf), "%H:%M:%S", &tm);
    return buf;
}

void copyButton(const char* id, const std::string& text) {
    ImGui::PushID(id);
    if (ui::smallButton(tr("Copy"))) ImGui::SetClipboardText(text.c_str());
    ImGui::PopID();
}

void codeBlock(const char* id, const std::string& text) {
    ImGui::PushID(id);
    const float lines = static_cast<float>(std::count(text.begin(), text.end(), '\n') + 1);
    std::string copy = text;
    ImGui::InputTextMultiline("##code", copy.data(), copy.size() + 1, ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * (lines + 1.0f)),
                              ImGuiInputTextFlags_ReadOnly);
    ImGui::PopID();
}

}  // namespace

json& mcpSettings(EditorSettings& settings) {
    json& all = settings.modules;
    if (!all.is_object()) all = json::object();
    json& s = all["mcp"];
    if (!s.is_object()) s = json::object();
    return s;
}

AiAssistantsPanel::AiAssistantsPanel(PanelContext& context, EditorToolRegistry& tools) : Panel(context), tools_(tools) {}
AiAssistantsPanel::~AiAssistantsPanel() = default;

void AiAssistantsPanel::startServer() {
    const json& s = mcpSettings(context_.settings);
    if (!server_) server_ = std::make_unique<mcp::McpServer>(tools_, kInstructions);
    server_->setPrompts(mcp::McpServer::loadPrompts(context_.options.engineDir / "templates" / "prompts"));
    server_->stop();
    error_.clear();
    applyOptions();
    // the editor's own folder (mcp.json: the bridge's default) and the list of running editors (the bridge picks the one
    // with a given project, docs/design/agent-mode.md)
    std::vector<fs::path> files{context_.options.userDir / "mcp.json"};
    if (!context_.options.sharedUserDir.empty()) files.push_back(context_.options.sharedUserDir / "instances" / (std::to_string(currentProcessId()) + ".json"));
    server_->setDiscoveryFiles(std::move(files), discoveryInfo());
    if (!s.value("enabled", true) && !context_.options.background) return;  // an editor in the background is there for its assistant
    // the background: any free port (several editors may run), never the user's editor's
    const int port = context_.options.background ? 0 : std::clamp(s.value("port", static_cast<int>(mcp::kDefaultPort)), 1, 65535);
    if (!server_->start(static_cast<uint16_t>(port), !context_.options.background, &error_)) {
        logWarn("{}", trf("AI assistants (MCP): the server could not start: {}", error_));
        return;
    }
    logInfo("{}", trf("AI assistants (MCP): {}", server_->url()));
}

json AiAssistantsPanel::discoveryInfo() const {
    return {{"engine", pathToUtf8(context_.options.engineDir)},
            {"project", context_.project() ? pathToUtf8(context_.editor.project().root) : std::string()},
            {"projectName", context_.project() ? context_.editor.project().name : std::string()},
            {"background", context_.options.background},
            {"build", host_.buildConfig},
            {"userDir", pathToUtf8(context_.options.userDir)}};
}

void AiAssistantsPanel::updateDiscovery() {
    if (server_) server_->setDiscoveryExtra(discoveryInfo());
}

void AiAssistantsPanel::applyOptions() {
    if (!server_) return;
    const json& s = mcpSettings(context_.settings);
    mcp::McpServer::Options o;
    o.readOnly = s.value("readOnly", false);
    for (const json& name : s.value("disabledTools", json::array()))
        if (name.is_string()) o.disabledTools.insert(name.get<std::string>());
    server_->setOptions(std::move(o));
}

void AiAssistantsPanel::stopServer() {
    if (server_) server_->stop();
}

void AiAssistantsPanel::draw() {
    const Project& project = context_.editor.project();
    bool& open = context_.editor.windowOpen("AiAssistants", false);
    ImGui::SetNextWindowSize(ImVec2(720, 560), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("AI Assistants (MCP)", "AiAssistants").c_str(), &open)) {
        ImGui::End();
        return;
    }
    undoService().bindShared("preferences");  // the options are editor preferences
    json& s = mcpSettings(context_.settings);
    const bool running = server_ && server_->running();
    const std::string url = running ? server_->url() : std::string();

    // ---- status + settings
    if (running) {
        ImGui::TextColored(ui::colorVec(ui::Role::Good), "%s", tr("Running"));
        ImGui::SameLine();
        ImGui::TextUnformatted(url.c_str());
        ImGui::SameLine();
        copyButton("url", url);
    } else {
        ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", s.value("enabled", true) ? tr("Not running") : tr("Off"));
        if (!error_.empty()) {
            ImGui::SameLine();
            ImGui::TextWrapped("%s", error_.c_str());
        }
    }
    ImGui::TextWrapped("%s", tr("AI assistants (Claude, Cursor, VS Code, ...) connect to the editor through the Model Context Protocol and "
                                "use its tools: the scene, components, scripts, play mode, builds, screenshots, documentation and the "
                                "tools of the enabled packages. Only programs on this computer can connect."));
    bool enabled = s.value("enabled", true);
    if (ImGui::Checkbox(tr("Enabled"), &enabled)) {
        s["enabled"] = enabled;
        context_.editor.saveEditorSettings();
        startServer();
    }
    ImGui::SameLine(0, 24);
    int port = s.value("port", static_cast<int>(mcp::kDefaultPort));
    ImGui::SetNextItemWidth(110);
    if (ImGui::InputInt(tr("Port"), &port, 0, 0, ImGuiInputTextFlags_EnterReturnsTrue)) {
        s["port"] = std::clamp(port, 1024, 65535);
        context_.editor.saveEditorSettings();
        startServer();
    }
    ImGui::SameLine(0, 24);
    bool readOnly = s.value("readOnly", false);
    if (ImGui::Checkbox(tr("Read-only"), &readOnly)) {
        s["readOnly"] = readOnly;
        context_.editor.saveEditorSettings();
        applyOptions();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Assistants may look at everything but change nothing (only tools marked read-only are offered)."));

    // ---- the background mode (docs/design/agent-mode.md)
    if (ImGui::CollapsingHeader(tr("Background mode"))) {
        ImGui::TextWrapped("%s", tr("An assistant can start its own editor in the background (editor.exe --background, or the tool editor_start of "
                                    "Engine.Tools mcp): no window, no focus taken, no sound, offscreen frames at a limited rate and a lower "
                                    "process priority, so you can keep working or playing meanwhile."));
        if (context_.options.background) {
            ImGui::TextColored(ui::colorVec(ui::Role::Good), "%s", tr("This editor runs in the background."));
            ImGui::SameLine();
            if (ui::smallButton(tr("Hide the window"))) host_.hideWindow();
        }
        bool changed = false;
        int active = s.value("backgroundActiveFps", 30), idle = s.value("backgroundIdleFps", 8), unfocused = s.value("unfocusedFps", 0);
        bool muted = s.value("backgroundMuted", true);
        ImGui::SetNextItemWidth(160);
        if (ImGui::SliderInt(tr("Frames per second while busy"), &active, 5, 120)) s["backgroundActiveFps"] = active, changed = true;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Background: while play mode runs, a task works or the assistant calls tools."));
        ImGui::SetNextItemWidth(160);
        if (ImGui::SliderInt(tr("Frames per second while idle"), &idle, 1, 30)) s["backgroundIdleFps"] = idle, changed = true;
        if (ImGui::Checkbox(tr("Silent in the background"), &muted)) s["backgroundMuted"] = muted, changed = true;
        ImGui::SetNextItemWidth(160);
        if (ImGui::SliderInt(tr("Limit while this window has no focus"), &unfocused, 0, 60, unfocused == 0 ? tr("no limit") : "%d fps"))
            s["unfocusedFps"] = unfocused, changed = true;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("A normal editor too: fewer frames while you work in another program (0 = as many as the display shows)."));
        // the user's own preferences count (EditorApp::readQuitLimits), so an assistant's editor only shows them
        ImGui::BeginDisabled(context_.options.background);
        float quitIdle = context_.options.background ? static_cast<float>(context_.agent.quitLimits.idle) : s.value("backgroundQuitMinutes", 10.0f);
        float quitGone = context_.options.background ? static_cast<float>(context_.agent.quitLimits.disconnected) : s.value("backgroundQuitDisconnectedMinutes", 3.0f);
        ImGui::SetNextItemWidth(160);
        if (ImGui::SliderFloat(tr("Close after minutes without use"), &quitIdle, 0, 60, quitIdle <= 0 ? tr("never") : "%.0f min"))
            s["backgroundQuitMinutes"] = std::max(0.0f, std::round(quitIdle)), changed = true;
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", tr("An assistant's editor in the background closes itself when the assistant has not called a tool for this long. Play mode "
                                       "does not keep it open, builds and bakes do. Unsaved changes are kept and come back when the project is opened again. "
                                       "Your own editor, or one whose window is on screen, never closes itself. Ctrl+click: a longer time."));
        ImGui::SetNextItemWidth(160);
        if (ImGui::SliderFloat(tr("Close after minutes without a connected assistant"), &quitGone, 0, 60, quitGone <= 0 ? tr("never") : "%.0f min"))
            s["backgroundQuitDisconnectedMinutes"] = std::max(0.0f, std::round(quitGone)), changed = true;
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", tr("When every assistant that used the background's editor has disconnected."));
        ImGui::EndDisabled();
        if (changed) {
            context_.editor.saveEditorSettings();
            context_.agent.settingsChanged(context_.options.background, context_.options.activeFps, context_.options.idleFps, s);
        }
    }

    if (ImGui::BeginTabBar("##mcpTabs")) {
        // ---- connecting
        if (ImGui::BeginTabItem(tr("Connect"))) {
            const std::string endpoint = running ? url : "http://127.0.0.1:" + std::to_string(s.value("port", static_cast<int>(mcp::kDefaultPort))) + "/mcp";
            ImGui::SeparatorText("Claude Code");
            const std::string claudeCode = "claude mcp add --transport http multi-engine " + endpoint;
            ImGui::TextWrapped("%s", tr("Run once in a terminal (any folder), then /mcp in Claude Code shows the editor's tools:"));
            codeBlock("cc", claudeCode);
            copyButton("cc", claudeCode);
            if (context_.project()) {
                ImGui::SameLine();
                if (ui::smallButton(tr("Write .mcp.json into the project"))) {
                    const fs::path file = project.root / ".mcp.json";
                    json config = json::object();
                    {
                        std::ifstream in(file);
                        if (in) config = json::parse(in, nullptr, false);
                    }
                    if (!config.is_object()) config = json::object();
                    config["mcpServers"]["multi-engine"] = {{"type", "http"}, {"url", endpoint}};
                    std::ofstream out(file, std::ios::binary | std::ios::trunc);
                    out << config.dump(2) << "\n";
                    logInfo("{}", trf("Written: {}", pathToUtf8(file)));
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", tr("Claude Code started in the project folder then finds the editor by itself (project-scoped MCP server)."));
                ImGui::SameLine();
                if (ui::smallButton(tr("Write AGENTS.md and CLAUDE.md"))) {
                    std::string error;
                    const GameType gameType = project.settings.player.gameType;
                    const auto written = writeAiGuide(context_.options.engineDir, project.root, project.name, gameType, &error);
                    if (!written.empty()) host_.refreshAiFiles();  // its generated part
                    if (!error.empty()) logError("{}", error);
                    for (const fs::path& f : written) logInfo("{}", trf("Written: {}", pathToUtf8(f)));
                    if (written.empty() && error.empty()) logInfo("{}", tr("AGENTS.md and CLAUDE.md are already in the project (kept as they are)."));
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", tr("A short guide to the engine and this project that AI assistants read at the start (Claude Code: "
                                               "CLAUDE.md, Cursor / Codex / others: AGENTS.md), so they need fewer questions and tool calls. "
                                               "Existing files are not overwritten. New projects get them already."));
            }

            ImGui::SeparatorText(tr("Claude Desktop and other programs that start a server (stdio)"));
            using ordered = nlohmann::ordered_json;  // "command" before "args", as people write it
            fs::path tool = (context_.options.engineDir / "bin" / "tools" / "Engine.Tools.exe").lexically_normal();
            tool.make_preferred();
            std::error_code ec;
            ordered server;
            if (fs::exists(tool, ec)) {
                server = {{"command", pathToUtf8(tool)}, {"args", {"mcp"}}};
            } else {
                fs::path dll = (context_.options.engineDir / "bin" / "tools" / "Engine.Tools.dll").lexically_normal();
                dll.make_preferred();
                server = {{"command", "dotnet"}, {"args", {pathToUtf8(dll), "mcp"}}};
            }
            const std::string desktop = ordered{{"mcpServers", {{"multi-engine", server}}}}.dump(2);
            ImGui::TextWrapped("%s", tr("Add this to claude_desktop_config.json (Claude Desktop: Settings > Developer > Edit Config) and restart "
                                        "it. The bridge finds the running editor by itself:"));
            codeBlock("cd", desktop);
            copyButton("cd", desktop);

            ImGui::SeparatorText(tr("Cursor, VS Code, other clients (HTTP)"));
            const std::string cursor = ordered{{"mcpServers", {{"multi-engine", {{"url", endpoint}}}}}}.dump(2);
            const std::string vscode = ordered{{"servers", {{"multi-engine", {{"type", "http"}, {"url", endpoint}}}}}}.dump(2);
            ImGui::TextUnformatted(".cursor/mcp.json");
            codeBlock("cu", cursor);
            copyButton("cu", cursor);
            ImGui::TextUnformatted(".vscode/mcp.json");
            codeBlock("vs", vscode);
            copyButton("vs", vscode);
            ImGui::EndTabItem();
        }

        // ---- clients
        if (ImGui::BeginTabItem(tr("Clients"))) {
            const auto sessions = running ? server_->sessions() : std::vector<mcp::McpServer::SessionInfo>{};
            if (sessions.empty()) ImGui::TextDisabled("%s", tr("No assistant has connected yet."));
            if (!sessions.empty() && ImGui::BeginTable("##sessions", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
                ImGui::TableSetupColumn(tr("Client"));
                ImGui::TableSetupColumn(tr("Connected"), ImGuiTableColumnFlags_WidthFixed, 80);
                ImGui::TableSetupColumn(tr("Last request"), ImGuiTableColumnFlags_WidthFixed, 90);
                ImGui::TableSetupColumn(tr("Tool calls"), ImGuiTableColumnFlags_WidthFixed, 70);
                ImGui::TableHeadersRow();
                for (const auto& session : sessions) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::Text("%s%s", session.client.c_str(), session.streaming ? "  *" : "");
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", trf("protocol {}", session.protocol).c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(timeOfDay(session.started).c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(timeOfDay(session.lastSeen).c_str());
                    ImGui::TableNextColumn();
                    ImGui::Text("%d", session.calls);
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }

        // ---- tools
        if (ImGui::BeginTabItem(tr("Tools"))) {
            static char filter[64] = {};
            ImGui::SetNextItemWidth(220);
            ImGui::InputTextWithHint("##toolFilter", tr("Filter"), filter, sizeof(filter));
            const auto list = tools_.list();
            ImGui::SameLine();
            ImGui::TextDisabled("%s", trf("{} tools", list.size()).c_str());
            json& disabled = s["disabledTools"];
            if (!disabled.is_array()) disabled = json::array();
            std::string f = filter;
            std::transform(f.begin(), f.end(), f.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ImGui::BeginTable("##tools", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV, ImVec2(0, 0))) {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn(tr("Tool"), ImGuiTableColumnFlags_WidthFixed, 220);
                ImGui::TableSetupColumn(tr("From"), ImGuiTableColumnFlags_WidthFixed, 150);
                ImGui::TableSetupColumn(tr("What it does"));
                ImGui::TableHeadersRow();
                for (const auto& tool : list) {
                    std::string name = tool->name;
                    std::string lowerName = name;
                    std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (!f.empty() && lowerName.find(f) == std::string::npos && tool->package.find(f) == std::string::npos) continue;
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    bool on = std::find(disabled.begin(), disabled.end(), json(name)) == disabled.end();
                    ImGui::PushID(name.c_str());
                    if (ImGui::Checkbox(name.c_str(), &on)) {
                        if (on) disabled.erase(std::remove(disabled.begin(), disabled.end(), json(name)), disabled.end());
                        else disabled.push_back(name);
                        context_.editor.saveEditorSettings();
                        applyOptions();
                    }
                    ImGui::PopID();
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled("%s", tool->package.c_str());
                    ImGui::TableNextColumn();
                    if (tool->readOnly) ImGui::TextColored(ui::colorVec(ui::Role::Info), "%s", tr("[read]"));
                    else if (tool->destructive) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", tr("[changes/deletes]"));
                    else ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("[changes]"));
                    ImGui::SameLine();
                    ImGui::TextWrapped("%s", tool->description.c_str());
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }

        // ---- activity
        if (ImGui::BeginTabItem(tr("Activity"))) {
            const auto calls = tools_.recentCalls();
            if (calls.empty()) ImGui::TextDisabled("%s", tr("No tool calls yet."));
            if (!calls.empty() && ImGui::BeginTable("##calls", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV)) {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn(tr("Time"), ImGuiTableColumnFlags_WidthFixed, 64);
                ImGui::TableSetupColumn(tr("Client"), ImGuiTableColumnFlags_WidthFixed, 120);
                ImGui::TableSetupColumn(tr("Tool"), ImGuiTableColumnFlags_WidthFixed, 170);
                ImGui::TableSetupColumn("ms", ImGuiTableColumnFlags_WidthFixed, 50);
                ImGui::TableSetupColumn(tr("Result"));
                ImGui::TableHeadersRow();
                for (auto it = calls.rbegin(); it != calls.rend(); ++it) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(timeOfDay(it->when).c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled("%s", it->caller.c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextColored(it->ok ? ui::colorVec(ui::Role::Text) : ui::colorVec(ui::Role::Bad), "%s", it->tool.c_str());
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", it->arguments.c_str());
                    ImGui::TableNextColumn();
                    ImGui::Text("%.0f", it->milliseconds);
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(it->summary.c_str());
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

}  // namespace me::editor
