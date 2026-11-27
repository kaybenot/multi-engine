// The server's map instances in the editor: which world the Hierarchy / Scene view / Inspector show
// in play mode, Window > Server > Maps and > Instances (play mode, or a dedicated server through its
// admin channel), where each test client starts, and the MCP tools for instances.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <cstring>
#include <future>
#include <map>

#include "EditorApp.h"
#include "me/core/Log.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/Widgets.h"
#include "me/replication/ServerAdmin.h"

namespace me::editor {

using nlohmann::json;

namespace {

std::string megabytes(size_t bytes) { return std::format("{:.1f} MB", static_cast<double>(bytes) / (1024.0 * 1024.0)); }

}  // namespace

MapInstance* EditorApp::viewedInstance() {
    if (!session_) return nullptr;
    ServerHost& server = session_->server();
    if (MapInstance* chosen = server.instance(viewedInstanceId_)) return chosen;
    MapInstance* first = server.defaultInstance();  // the chosen one was closed (or none chosen yet)
    viewedInstanceId_ = first ? first->id() : kNoMapInstance;
    return first;
}

void EditorApp::drawPlayWorldItems() {
    if (!session_) return;
    ImGui::TextDisabled("%s", tr("Server"));
    for (const auto& instance : session_->server().instances()) {
        const bool current = viewedPlayWorld_ == 0 && viewedInstanceId_ == instance->id();
        const std::string label = trf("{}  ({} players)", instance->name(), instance->clients().size());
        if (ImGui::Selectable(label.c_str(), current)) {
            viewedPlayWorld_ = 0;
            viewedInstanceId_ = instance->id();
        }
    }
    if (session_->clientCount() > 0) {
        ImGui::Separator();
        ImGui::TextDisabled("%s", tr("Clients"));
    }
    for (int i = 1; i < playWorldCount(); ++i) {
        ClientHost* c = playClient(i);
        std::string label = playWorldName(i);
        if (c && !c->map().empty()) label += "  " + c->map() + "#" + std::to_string(c->instanceId());
        if (ImGui::Selectable(label.c_str(), i == viewedPlayWorld_)) viewedPlayWorld_ = i;
    }
}

void EditorApp::drawMapsWindow() {
    if (!ImGui::Begin(windowTitle("Maps", "Maps").c_str(), &windowOpen("Maps"))) {
        ImGui::End();
        return;
    }
    undoService().bind(*settingsUndo_);  // the same as Project Settings > Maps
    if (!projectOpen_) ImGui::TextDisabled("%s", tr("No project is open."));
    else drawMapsSettings();  // the same page as Project Settings > Maps
    ImGui::End();
}

void EditorApp::drawClientStartMaps() {
    const MapRegistry& maps = projectMaps();
    if (maps.maps().size() < 2 || playSettings_.clientCount <= 0) return;  // one map: nothing to choose
    if (!ImGui::TreeNode(tr("Where clients start"))) return;
    playSettings_.clientStartMaps.resize(static_cast<size_t>(playSettings_.clientCount));
    for (int i = 0; i < playSettings_.clientCount; ++i) {
        std::string& start = playSettings_.clientStartMaps[static_cast<size_t>(i)];
        const size_t hash = start.rfind('#');
        std::string map = hash == std::string::npos ? start : start.substr(0, hash);
        int instance = hash == std::string::npos ? 0 : std::atoi(start.c_str() + hash + 1);
        ImGui::PushID(i);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
        if (ImGui::BeginCombo(trf("Client {}", i).c_str(), map.empty() ? tr("(the open scene's map)") : map.c_str())) {
            if (ImGui::Selectable(tr("(the open scene's map)"), map.empty())) map.clear();
            for (const MapDefinition& m : maps.maps())
                if (ImGui::Selectable(m.name.c_str(), m.name == map)) map = m.name;
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(map.empty());
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5);
        ImGui::InputInt("##instance", &instance, 1, 1);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", tr("Which instance of the map: 0 = as the map's policy decides, 2 = its second instance (opened if needed)."));
        ImGui::EndDisabled();
        instance = std::clamp(instance, 0, 99);
        start = map.empty() ? std::string() : instance > 0 ? map + "#" + std::to_string(instance) : map;
        ImGui::PopID();
    }
    ImGui::TreePop();
}

void EditorApp::drawInstancesWindow() {
    if (!ImGui::Begin(windowTitle("Instances", "Instances").c_str(), &windowOpen("Instances"))) {
        ImGui::End();
        return;
    }
    undoService().bindNone();  // a running server: its admin commands (kick, ban, ...) cannot be undone
    // Which server: play mode's, or a dedicated server through its admin channel.
    int source = dedicated_.show ? 1 : 0;
    const char* sources[] = {tr("Play mode"), tr("Dedicated server")};
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    if (ImGui::Combo(tr("Server"), &source, sources, 2)) dedicated_.show = source == 1;
    if (!dedicated_.show) {
        if (!session_) {
            ui::emptyState(tr("No server is running"), tr("Press Play: the server of play mode and its map instances show up here."), ui::Icon::Server);
            ImGui::End();
            return;
        }
        ServerHost& server = session_->server();
        const json command = drawServerStatus(runAdminCommand(server, {{"command", "status"}}), true);
        if (!command.is_null())  // after drawing: it changes the lists above
            if (const json answer = runAdminCommand(server, command); !answer.value("ok", false)) logWarn("{}", answer.value("error", std::string()));
        ImGui::End();
        return;
    }

    DedicatedServer& d = dedicated_;
    ImGui::BeginDisabled(d.connected);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    ImGui::InputText(tr("Address"), d.host, sizeof(d.host));
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    if (ImGui::InputInt(tr("Admin port"), &d.port)) d.port = std::clamp(d.port, 1, 65535);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    ImGui::InputText(tr("Token"), d.token, sizeof(d.token), ImGuiInputTextFlags_Password);
    ImGui::EndDisabled();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", tr("A dedicated server started with --admin-port N. Its token is in admin.token next to the server (or the ME_ADMIN_TOKEN environment variable it was started with)."));
    ImGui::PopTextWrapPos();
    if (ui::button(d.connected ? tr("Disconnect") : tr("Connect"))) {
        d.connected = !d.connected;
        d.status = nullptr;
        d.error.clear();
        d.queued.clear();
        d.nextPoll = {};
    }
    // The request on its way, then the next one: commands from the buttons first, the status every second.
    if (d.request.valid() && d.request.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const json answer = d.request.get();
        const bool ok = answer.value("ok", false);
        if (d.requestIsStatus) {
            if (ok) d.status = answer;
            d.error = ok ? std::string() : answer.value("error", std::string());
        } else {
            if (!ok) logWarn("{}", answer.value("error", std::string()));
            d.nextPoll = {};  // show what it changed
        }
    }
    const auto now = std::chrono::steady_clock::now();
    if (d.connected && !d.request.valid()) {
        json command;
        d.requestIsStatus = false;
        if (!d.queued.empty()) {
            command = d.queued.front();
            d.queued.erase(d.queued.begin());
        } else if (now >= d.nextPoll) {
            command = {{"command", "status"}};
            d.requestIsStatus = true;
            d.nextPoll = now + std::chrono::seconds(1);
        }
        if (!command.is_null())
            d.request = std::async(std::launch::async, [host = std::string(d.host), port = static_cast<uint16_t>(d.port), token = std::string(d.token), command] {
                return adminRequest(host, port, token, command);
            });
    }
    ImGui::Separator();
    if (!d.connected) ImGui::TextDisabled("%s", tr("Not connected."));
    else if (!d.error.empty()) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", d.error.c_str());
    else if (d.status.is_null()) ImGui::TextDisabled("%s", tr("Connecting..."));
    else if (json command = drawServerStatus(d.status, false); !command.is_null()) d.queued.push_back(std::move(command));
    ImGui::End();
}

json EditorApp::drawServerStatus(const json& status, bool local) {
    json command;
    ImGui::TextUnformatted(trf("{}  |  tick {}  |  {} players  |  {} instances  |  {} threads", local ? tr("Play mode server") : tr("Dedicated server"),
                               status.value("tick", 0u), status.value("players", 0u), status["instances"].size(), status.value("threads", 1u))
                               .c_str());
    ImGui::Separator();

    // Map -> its instances (maps without instances too: Manual ones are opened from here)
    std::map<std::string, std::string> policies;
    std::map<std::string, std::vector<const json*>> byMap;
    for (const json& m : status["maps"]) {
        policies[m.value("name", std::string())] = m.value("policy", std::string());
        byMap[m.value("name", std::string())];
    }
    for (const json& i : status["instances"]) byMap[i.value("map", std::string())].push_back(&i);

    if (ImGui::BeginChild("tree")) {
        for (const auto& [mapName, instances] : byMap) {
            ImGui::PushID(mapName.c_str());
            auto policy = policies.find(mapName);
            const std::string mapLabel = policy != policies.end() ? trf("{}  ({})", mapName, policy->second) : mapName;
            const bool mapOpen = ImGui::TreeNodeEx("map", ImGuiTreeNodeFlags_DefaultOpen, "%s", mapLabel.c_str());
            ImGui::SameLine();
            if (ui::smallButton(tr("+ instance"))) command = {{"command", "create_instance"}, {"map", mapName}};
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", tr("Start another instance of this map"));
            if (mapOpen) {
                for (const json* instance : instances) {
                    const uint32_t id = instance->value("id", 0u);
                    const bool locked = instance->value("locked", false);
                    const json& players = (*instance)["players"];
                    ImGui::PushID(static_cast<int>(id));
                    const bool viewed = local && viewedPlayWorld_ == 0 && viewedInstanceId_ == id;
                    const std::string label =
                        trf("{}{}  |  {} players  |  {} entities  |  {} awake cells  |  tick {:.2f} ms  |  {}", instance->value("name", std::string()),
                            locked ? tr(" (locked)") : "", players.size(), instance->value("entities", 0u), instance->value("awakeCells", 0u),
                            instance->value("tickMs", 0.0), megabytes(instance->value("bytes", size_t{0})));
                    const bool open = ImGui::TreeNodeEx("instance", ImGuiTreeNodeFlags_DefaultOpen | (viewed ? ImGuiTreeNodeFlags_Selected : 0), "%s",
                                                        label.c_str());
                    if (local) {
                        ImGui::SameLine();
                        if (ui::smallButton(tr("View"))) {
                            viewedPlayWorld_ = 0;
                            viewedInstanceId_ = id;
                        }
                        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                            ImGui::SetTooltip("%s", tr("Show this instance in the Hierarchy, the Inspector and the Scene view"));
                    }
                    ImGui::SameLine();
                    if (ui::smallButton(locked ? tr("Unlock") : tr("Lock"))) command = {{"command", "lock_instance"}, {"instance", id}, {"locked", !locked}};
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", tr("A locked instance takes no new players; its players stay."));
                    ImGui::SameLine();
                    if (ui::smallButton(tr("Close"))) command = {{"command", "close_instance"}, {"instance", id}};
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", tr("Close the instance (its players are disconnected)"));
                    if (open) {
                        for (const json& p : players) {
                            const uint32_t player = p.value("id", 0u), entity = p.value("entity", 0u);
                            ImGui::PushID(static_cast<int>(player));
                            ImGui::BulletText("%s", (entity != kInvalidEntity ? trf("Player {} (entity #{})", player, entity) : trf("Player {}", player)).c_str());
                            // Who the player is (package me.auth): name, account, provider.
                            const std::string account = p.value("accountId", std::string());
                            if (!account.empty()) {
                                // The name, unless it only repeats the label (dev accounts are "Player N" by default).
                                const std::string name = p.value("displayName", std::string());
                                if (!name.empty() && name != "Player " + std::to_string(player) && name != trf("Player {}", player)) {
                                    ImGui::SameLine();
                                    ImGui::TextUnformatted(name.c_str());
                                }
                                ImGui::SameLine();
                                ImGui::TextDisabled("%s  (%s)", account.c_str(), p.value("provider", std::string()).c_str());
                            }
                            ImGui::SameLine();
                            if (ui::smallButton(tr("Move to..."))) ImGui::OpenPopup("move");
                            if (ImGui::BeginPopup("move")) {
                                for (const json& target : status["instances"])
                                    if (target.value("id", 0u) != id && ImGui::MenuItem(target.value("name", std::string()).c_str()))
                                        command = {{"command", "transfer_player"}, {"player", player}, {"instance", target.value("id", 0u)}};
                                ImGui::EndPopup();
                            }
                            ImGui::SameLine();
                            if (ui::smallButton(tr("Kick"))) command = {{"command", "kick"}, {"player", player}, {"reason", "kicked from the editor"}};
                            if (!account.empty()) {
                                ImGui::SameLine();
                                if (ui::smallButton(tr("Ban..."))) ImGui::OpenPopup("ban");
                                if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                                    ImGui::SetTooltip("%s", tr("Bans the account (package me.auth) and kicks it. The console's unban, or the MCP tool unban_account, lifts it."));
                                if (ImGui::BeginPopup("ban")) {
                                    ImGui::TextDisabled("%s", account.c_str());
                                    const std::pair<const char*, const char*> durations[] = {
                                        {tr("1 hour"), "1h"}, {tr("1 day"), "1d"}, {tr("7 days"), "7d"}, {tr("30 days"), "30d"}, {tr("Forever"), ""}};
                                    for (const auto& [label, duration] : durations)
                                        if (ImGui::MenuItem(label))
                                            command = {{"command", "ban"}, {"player", player}, {"duration", duration}, {"reason", "banned from the editor"}, {"by", "editor"}};
                                    ImGui::EndPopup();
                                }
                            }
                            ImGui::PopID();
                        }
                        if (players.empty()) ImGui::TextDisabled("%s", tr("No players."));
                        // what the packages' systems say about the instance (HostSystem::describe): one line each
                        if (const auto systems = instance->find("systems"); systems != instance->end() && systems->is_object())
                            for (const auto& [name, entry] : systems->items()) {
                                const std::string title = entry.value("title", name);
                                std::string line = tr(title.c_str());
                                for (const json& v : entry.value("values", json::array())) {
                                    if (!v.is_array() || v.size() != 2 || !v[0].is_string() || !v[1].is_number()) continue;
                                    const std::string what = v[0].get<std::string>();
                                    const double x = v[1].get<double>();
                                    line += "  |  " + std::string(tr(what.c_str())) + " " +
                                            (x == std::floor(x) && std::abs(x) < 1e15 ? std::to_string(static_cast<long long>(x)) : std::format("{:.2f}", x));
                                }
                                ImGui::TextDisabled("%s", line.c_str());
                            }
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }
                if (instances.empty()) ImGui::TextDisabled("%s", tr("Not running."));
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    return command;
}

json EditorApp::runServerCommand(const json& command) {
    const bool dedicated = dedicated_.connected && (dedicated_.show || !session_);
    if (dedicated) return adminRequest(dedicated_.host, static_cast<uint16_t>(dedicated_.port), dedicated_.token, command);
    if (session_) return runAdminCommand(session_->server(), command);
    return {{"ok", false},
            {"error", "No server is running: start play mode (play_start), or connect Window > Server > Instances to a dedicated server "
                      "(started with --admin-port)."}};
}

// ---------------------------------------------------------------- MCP tools

void EditorApp::registerServerTools() {
    auto answer = [](json result) {
        if (!result.value("ok", false)) return ToolResult::error(result.value("error", std::string("failed")));
        result.erase("ok");
        return ToolResult::json(std::move(result));
    };
    constexpr const char* kWhere =
        "The server is play mode's, or the dedicated server that Window > Server > Instances is connected to (its admin channel) "
        "when that window shows it or play mode is not running.";

    tools_.add({
        .name = "list_instances",
        .title = "List map instances",
        .description = std::string("Lists the running map instances of the server: per instance its id, map, players (id and their entity), "
                                   "whether it is locked, entities, awake simulation cells, average tick time (ms) and memory (bytes); also the "
                                   "maps with their instancing policy and the number of threads ticking instances. ") +
                       kWhere + " Use the ids with transfer_player and close_instance.",
        .readOnly = true,
        .handler = [this, answer](const ToolArgs&, ToolCall&) { return answer(runServerCommand({{"command", "list_instances"}})); },
    });
    tools_.add({
        .name = "transfer_player",
        .title = "Move a player",
        .description = std::string("Moves a player to another map (its instancing policy picks the instance) or to a given instance. The "
                                   "player's entity goes along and the client loads the map. ") +
                       kWhere,
        .input = ToolSchema()
                     .integer("player", "The player's id (list_instances)", true)
                     .string("map", "A map's name: its policy picks or opens the instance")
                     .integer("instance", "An instance's id instead of a map")
                     .string("spawn", "A spawn point of the map (default: its first one)"),
        .handler =
            [this, answer](const ToolArgs& args, ToolCall&) {
                json command{{"command", "transfer_player"}, {"player", args.integer("player")}, {"spawn", args.string("spawn", "")}};
                if (args.has("instance")) command["instance"] = args.integer("instance");
                else if (args.has("map")) command["map"] = args.string("map");
                else throw ToolError("Give 'map' or 'instance'.");
                return answer(runServerCommand(command));
            },
    });
    tools_.add({
        .name = "create_instance",
        .title = "Open a map instance",
        .description = std::string("Starts a new instance of a map (e.g. an arena of a Manual map) and returns its id. ") + kWhere,
        .input = ToolSchema().string("map", "The map's name (Project Settings > Maps)", true),
        .handler = [this, answer](const ToolArgs& args, ToolCall&) {
            return answer(runServerCommand({{"command", "create_instance"}, {"map", args.string("map")}}));
        },
    });
    tools_.add({
        .name = "close_instance",
        .title = "Close a map instance",
        .description = std::string("Closes a map instance; its players are disconnected (move them first with transfer_player). ") + kWhere,
        .input = ToolSchema().integer("instance", "The instance's id (list_instances)", true),
        .handler = [this, answer](const ToolArgs& args, ToolCall&) {
            return answer(runServerCommand({{"command", "close_instance"}, {"instance", args.integer("instance")}}));
        },
    });

    // Accounts (package me.auth): who plays as whom, bans.
    tools_.add({
        .name = "list_sessions",
        .title = "List signed-in players",
        .description = std::string("Lists who plays as which account: player id, account id (\"steam:7656...\", \"me:<id>\", \"dev:1\"), display "
                                   "name and the provider that verified it; also how many are being verified and which sign-in providers the "
                                   "server takes. Needs package me.auth. ") +
                       kWhere,
        .readOnly = true,
        .handler = [this, answer](const ToolArgs&, ToolCall&) { return answer(runServerCommand({{"command", "sessions"}})); },
    });
    tools_.add({
        .name = "ban_account",
        .title = "Ban an account",
        .description = std::string("Bans an account (by account id, or the account of a connected player) and kicks it where it plays. "
                                   "Without a duration the ban is forever. Bans are kept by the server (Saved/Auth/bans.json, or the "
                                   "game's own store). Needs package me.auth. ") +
                       kWhere,
        .input = ToolSchema()
                     .string("account", "The account id, e.g. \"steam:76561198000000000\"")
                     .integer("player", "A connected player's id instead (list_sessions)")
                     .string("duration", "How long: 30m, 12h, 7d, 4w (empty: forever)")
                     .string("reason", "Why (shown to the player)"),
        .handler =
            [this, answer](const ToolArgs& args, ToolCall&) {
                json command{{"command", "ban"}, {"duration", args.string("duration", "")}, {"reason", args.string("reason", "")}, {"by", "AI assistant"}};
                if (args.has("account")) command["account"] = args.string("account");
                else if (args.has("player")) command["player"] = args.integer("player");
                else throw ToolError("Give 'account' or 'player'.");
                return answer(runServerCommand(command));
            },
    });
    tools_.add({
        .name = "unban_account",
        .title = "Lift a ban",
        .description = std::string("Lifts the ban of an account (list_bans). Needs package me.auth. ") + kWhere,
        .input = ToolSchema().string("account", "The account id", true),
        .handler = [this, answer](const ToolArgs& args, ToolCall&) {
            return answer(runServerCommand({{"command", "unban"}, {"account", args.string("account")}}));
        },
    });
    tools_.add({
        .name = "list_bans",
        .title = "List bans",
        .description = std::string("Lists the server's bans: account, reason, until when (null: forever), who banned, whether it still holds. "
                                   "Needs package me.auth. ") +
                       kWhere,
        .readOnly = true,
        .handler = [this, answer](const ToolArgs&, ToolCall&) { return answer(runServerCommand({{"command", "bans"}})); },
    });
}

}  // namespace me::editor
