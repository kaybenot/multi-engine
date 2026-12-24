#include "InstancesPanel.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <map>

#include <imgui.h>

#include "PlayService.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"
#include "me/editor/Widgets.h"
#include "me/replication/ServerAdmin.h"

namespace me::editor {

using nlohmann::json;

namespace {

std::string megabytes(size_t bytes) { return std::format("{:.1f} MB", static_cast<double>(bytes) / (1024.0 * 1024.0)); }

}  // namespace

void InstancesPanel::draw() {
    PlayService& play = context_.play;
    ImGui::SetNextWindowSize(ImVec2(560, 460), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Instances", "Instances").c_str(), &context_.editor.windowOpen("Instances"))) {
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
        if (!play.running()) {
            ui::emptyState(tr("No server is running"), tr("Press Play: the server of play mode and its map instances show up here."), ui::Icon::Server);
            ImGui::End();
            return;
        }
        ServerHost& server = play.session()->server();
        const json command = drawStatus(runAdminCommand(server, {{"command", "status"}}), true);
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
    else if (json command = drawStatus(d.status, false); !command.is_null()) d.queued.push_back(std::move(command));
    ImGui::End();
}

json InstancesPanel::drawStatus(const json& status, bool local) {
    PlayService& play = context_.play;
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
                    const bool viewed = local && play.viewsInstance(id);
                    const std::string label =
                        trf("{}{}  |  {} players  |  {} entities  |  {} awake cells  |  tick {:.2f} ms  |  {}", instance->value("name", std::string()),
                            locked ? tr(" (locked)") : "", players.size(), instance->value("entities", 0u), instance->value("awakeCells", 0u),
                            instance->value("tickMs", 0.0), megabytes(instance->value("bytes", size_t{0})));
                    const bool open = ImGui::TreeNodeEx("instance", ImGuiTreeNodeFlags_DefaultOpen | (viewed ? ImGuiTreeNodeFlags_Selected : 0), "%s",
                                                        label.c_str());
                    if (local) {
                        ImGui::SameLine();
                        if (ui::smallButton(tr("View"))) {
                            play.viewInstance(id);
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
                                    for (const auto& [name, duration] : durations)
                                        if (ImGui::MenuItem(name))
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

json InstancesPanel::runCommand(const json& command) {
    PlayService& play = context_.play;
    const bool dedicated = dedicated_.connected && (dedicated_.show || !play.running());
    if (dedicated) return adminRequest(dedicated_.host, static_cast<uint16_t>(dedicated_.port), dedicated_.token, command);
    if (play.running()) return runAdminCommand(play.session()->server(), command);
    return {{"ok", false},
            {"error", "No server is running: start play mode (play_start), or connect Window > Server > Instances to a dedicated server "
                      "(started with --admin-port)."}};
}

}  // namespace me::editor
