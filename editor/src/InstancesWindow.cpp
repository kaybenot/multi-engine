// The server's map instances in the editor (play mode): which world the Hierarchy / Scene view /
// Inspector show, Window > Server > Maps and > Instances, and where each test client starts.
#include <algorithm>
#include <cstdlib>
#include <format>
#include <cstring>
#include <map>

#include "EditorApp.h"
#include "me/core/Log.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Widgets.h"

namespace me::editor {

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
    if (!session_) {
        ui::emptyState(tr("No server is running"), tr("Press Play: the server of play mode and its map instances show up here."), ui::Icon::Server);
        ImGui::End();
        return;
    }
    ServerHost& server = session_->server();
    const MapRegistry* maps = server.maps();
    ImGui::TextUnformatted(trf("Play mode server  |  tick {}  |  {} players  |  {} instances", server.currentTick(), server.clients().size(),
                               server.instances().size())
                               .c_str());
    ImGui::Separator();

    // Map -> its instances (maps without instances too: Manual ones are opened from here)
    std::map<std::string, std::vector<MapInstance*>> byMap;
    if (maps)
        for (const MapDefinition& m : maps->maps()) byMap[m.name];
    for (const auto& i : server.instances()) byMap[i->map()].push_back(i.get());

    MapInstanceId toClose = kNoMapInstance;
    struct Move {
        ClientId player = kNoClient;
        MapInstanceId to = kNoMapInstance;
    } move;
    ClientId toKick = kNoClient;
    if (ImGui::BeginChild("tree")) {
        for (auto& [mapName, instances] : byMap) {
            const MapDefinition* def = maps ? maps->find(mapName) : nullptr;
            ImGui::PushID(mapName.c_str());
            const std::string mapLabel = def ? trf("{}  ({})", mapName, instancingPolicyName(def->policy)) : mapName;
            const bool mapOpen = ImGui::TreeNodeEx("map", ImGuiTreeNodeFlags_DefaultOpen, "%s", mapLabel.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton(tr("+ instance"))) {
                MapInstance& opened = server.createInstance(mapName);
                logInfo("{}", trf("{}: opened", opened.name()));
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", tr("Start another instance of this map"));
            if (mapOpen) {
                for (MapInstance* instance : instances) {
                    ImGui::PushID(static_cast<int>(instance->id()));
                    const MapInstance::Stats& s = instance->stats();
                    const bool locked = server.locked(instance->id());
                    const std::vector<ClientId> players = instance->clients();
                    const bool viewed = viewedPlayWorld_ == 0 && viewedInstanceId_ == instance->id();
                    const std::string label =
                        trf("{}{}  |  {} players  |  {} entities  |  {} awake cells  |  tick {:.2f} ms  |  {}", instance->name(),
                            locked ? tr(" (locked)") : "", players.size(), instance->world().entityCount(), instance->simulation().awakeCount(),
                            s.tickMsAverage, megabytes(instance->world().approximateBytes()));
                    const bool open = ImGui::TreeNodeEx("instance", ImGuiTreeNodeFlags_DefaultOpen | (viewed ? ImGuiTreeNodeFlags_Selected : 0), "%s",
                                                        label.c_str());
                    ImGui::SameLine();
                    if (ImGui::SmallButton(tr("View"))) {
                        viewedPlayWorld_ = 0;
                        viewedInstanceId_ = instance->id();
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", tr("Show this instance in the Hierarchy, the Inspector and the Scene view"));
                    ImGui::SameLine();
                    if (ImGui::SmallButton(locked ? tr("Unlock") : tr("Lock"))) server.setLocked(instance->id(), !locked);
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", tr("A locked instance takes no new players; its players stay."));
                    ImGui::SameLine();
                    if (ImGui::SmallButton(tr("Close"))) toClose = instance->id();
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", tr("Close the instance (its players are disconnected)"));
                    if (open) {
                        for (ClientId player : players) {
                            ImGui::PushID(static_cast<int>(player));
                            const EntityId entity = instance->viewerOf(player);
                            ImGui::BulletText("%s", (entity != kInvalidEntity ? trf("Player {} (entity #{})", player, entity) : trf("Player {}", player)).c_str());
                            ImGui::SameLine();
                            if (ImGui::SmallButton(tr("Move to..."))) ImGui::OpenPopup("move");
                            if (ImGui::BeginPopup("move")) {
                                for (const auto& target : server.instances())
                                    if (target.get() != instance && ImGui::MenuItem(target->name().c_str())) move = {player, target->id()};
                                ImGui::EndPopup();
                            }
                            ImGui::SameLine();
                            if (ImGui::SmallButton(tr("Kick"))) toKick = player;
                            ImGui::PopID();
                        }
                        if (players.empty()) ImGui::TextDisabled("%s", tr("No players."));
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
    // after drawing: these change the lists above
    if (move.player != kNoClient && !server.transferTo(move.player, move.to)) logWarn("{}", tr("The player could not be moved there."));
    if (toKick != kNoClient) server.kick(toKick, "kicked from the editor");
    if (toClose != kNoMapInstance) server.closeInstance(toClose);
    ImGui::End();
}

}  // namespace me::editor
