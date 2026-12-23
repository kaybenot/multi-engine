// The server's map instances in the editor: which world the Hierarchy / Scene view / Inspector show
// in play mode, Window > Server > Maps, where each test client starts, and the MCP tools for
// instances (Window > Server > Instances is InstancesPanel.h).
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

void EditorApp::drawPlayWorldItems() {
    if (!play_.running()) return;
    ImGui::TextDisabled("%s", tr("Server"));
    for (const auto& instance : play_.session()->server().instances()) {
        const bool current = play_.viewsInstance(instance->id());
        const std::string label = trf("{}  ({} players)", instance->name(), instance->clients().size());
        if (ImGui::Selectable(label.c_str(), current)) {
            play_.viewInstance(instance->id());
        }
    }
    if (play_.session()->clientCount() > 0) {
        ImGui::Separator();
        ImGui::TextDisabled("%s", tr("Clients"));
    }
    for (int i = 1; i < play_.worldCount(); ++i) {
        ClientHost* c = play_.client(i);
        std::string label = play_.worldName(i);
        if (c && !c->map().empty()) label += "  " + c->map() + "#" + std::to_string(c->instanceId());
        if (ImGui::Selectable(label.c_str(), i == play_.viewed())) play_.view(i);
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
    if (maps.maps().size() < 2 || play_.settings().clientCount <= 0) return;  // one map: nothing to choose
    if (!ImGui::TreeNode(tr("Where clients start"))) return;
    play_.settings().clientStartMaps.resize(static_cast<size_t>(play_.settings().clientCount));
    for (int i = 0; i < play_.settings().clientCount; ++i) {
        std::string& start = play_.settings().clientStartMaps[static_cast<size_t>(i)];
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
        .handler = [this, answer](const ToolArgs&, ToolCall&) { return answer(instances_.runCommand({{"command", "list_instances"}})); },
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
                return answer(instances_.runCommand(command));
            },
    });
    tools_.add({
        .name = "create_instance",
        .title = "Open a map instance",
        .description = std::string("Starts a new instance of a map (e.g. an arena of a Manual map) and returns its id. ") + kWhere,
        .input = ToolSchema().string("map", "The map's name (Project Settings > Maps)", true),
        .handler = [this, answer](const ToolArgs& args, ToolCall&) {
            return answer(instances_.runCommand({{"command", "create_instance"}, {"map", args.string("map")}}));
        },
    });
    tools_.add({
        .name = "close_instance",
        .title = "Close a map instance",
        .description = std::string("Closes a map instance; its players are disconnected (move them first with transfer_player). ") + kWhere,
        .input = ToolSchema().integer("instance", "The instance's id (list_instances)", true),
        .handler = [this, answer](const ToolArgs& args, ToolCall&) {
            return answer(instances_.runCommand({{"command", "close_instance"}, {"instance", args.integer("instance")}}));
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
        .handler = [this, answer](const ToolArgs&, ToolCall&) { return answer(instances_.runCommand({{"command", "sessions"}})); },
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
                return answer(instances_.runCommand(command));
            },
    });
    tools_.add({
        .name = "unban_account",
        .title = "Lift a ban",
        .description = std::string("Lifts the ban of an account (list_bans). Needs package me.auth. ") + kWhere,
        .input = ToolSchema().string("account", "The account id", true),
        .handler = [this, answer](const ToolArgs& args, ToolCall&) {
            return answer(instances_.runCommand({{"command", "unban"}, {"account", args.string("account")}}));
        },
    });
    tools_.add({
        .name = "list_bans",
        .title = "List bans",
        .description = std::string("Lists the server's bans: account, reason, until when (null: forever), who banned, whether it still holds. "
                                   "Needs package me.auth. ") +
                       kWhere,
        .readOnly = true,
        .handler = [this, answer](const ToolArgs&, ToolCall&) { return answer(instances_.runCommand({{"command", "bans"}})); },
    });
}

}  // namespace me::editor
