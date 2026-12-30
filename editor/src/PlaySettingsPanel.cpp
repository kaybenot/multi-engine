#include "PlaySettingsPanel.h"

#include <algorithm>
#include <cstdlib>

#include <imgui.h>

#include "BuildService.h"
#include "EditorSettings.h"
#include "MapService.h"
#include "PlayService.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Widgets.h"
#include "me/netcode/NetworkSettings.h"
#include "me/runtime/PlaySession.h"

namespace me::editor {

using nlohmann::json;

json PlaySettingsPanel::state() const {
    const PlayService& play = context_.play;
    return json{{"clients", play.settings().clientCount},
                {"startMaps", play.settings().clientStartMaps},
                {"latency", play.settings().network.latencyMs},
                {"jitter", play.settings().network.jitterMs},
                {"loss", play.settings().network.lossPercent},
                {"bandwidth", play.settings().network.kilobytesPerSecond},
                {"timeScale", play.timeScale()},
                {"streamingOverlay", play.streamingOverlay()},
                {"frameGraphs", play.frameGraphs()},
                {"gpuCosts", play.gpuCosts()},
                {"autoBuildScripts", context_.settings.autoBuildScripts}};
}

void PlaySettingsPanel::restore(const json& j) {
    PlayService& play = context_.play;
    play.settings().clientCount = j.value("clients", play.settings().clientCount);
    play.settings().clientStartMaps = j.value("startMaps", play.settings().clientStartMaps);
    play.settings().network = {.latencyMs = j.value("latency", 0.0), .jitterMs = j.value("jitter", 0.0), .lossPercent = j.value("loss", 0.0),
                               .kilobytesPerSecond = j.value("bandwidth", 0.0)};
    if (play.running()) play.session()->setNetworkConditions(play.settings().network);
    play.setTimeScale(j.value("timeScale", play.timeScale()));
    play.showStreamingOverlay(j.value("streamingOverlay", play.streamingOverlay()));
    play.showFrameGraphs(j.value("frameGraphs", play.frameGraphs()));
    play.showGpuCosts(j.value("gpuCosts", play.gpuCosts()));
    if (j.value("autoBuildScripts", context_.settings.autoBuildScripts) != context_.settings.autoBuildScripts) {
        context_.settings.autoBuildScripts = !context_.settings.autoBuildScripts;
        context_.editor.saveEditorSettings();
    }
}

bool PlaySettingsPanel::drawNetConditions(const char* id, NetConditions& c) {
    ImGui::PushID(id);
    struct Preset {
        const char* name;
        NetConditions c;
    };
    static const Preset kPresets[] = {
        {"LAN", {.latencyMs = 1, .jitterMs = 0, .lossPercent = 0}},
        {"Good (20 ms ping)", {.latencyMs = 10, .jitterMs = 3, .lossPercent = 0}},
        {"Average (80 ms ping)", {.latencyMs = 40, .jitterMs = 10, .lossPercent = 1}},
        {"Poor (150 ms ping)", {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2}},
        {"Bad (250 ms ping)", {.latencyMs = 125, .jitterMs = 40, .lossPercent = 5, .duplicatePercent = 1, .reorderPercent = 5}},
    };
    bool changed = false;
    if (ImGui::BeginCombo(tr("Preset"), tr("choose..."))) {
        for (const Preset& p : kPresets)
            if (ImGui::Selectable(tr(p.name))) {
                c = p.c;
                changed = true;
            }
        ImGui::EndCombo();
    }
    float latency = static_cast<float>(c.latencyMs), jitter = static_cast<float>(c.jitterMs), loss = static_cast<float>(c.lossPercent);
    float duplicate = static_cast<float>(c.duplicatePercent), reorder = static_cast<float>(c.reorderPercent);
    bool edited = ui::sliderFloat(tr("Latency"), &latency, 0, 500, "%.0f ms", 0, 60000, 1.0f);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", tr("One way: the ping is twice this."));
    edited |= ui::sliderFloat("Jitter", &jitter, 0, 200, "%.0f ms", 0, 10000, 1.0f);
    edited |= ui::sliderFloat(tr("Packet loss"), &loss, 0, 50, "%.1f %%", 0, 100, 0.1f);
    edited |= ui::sliderFloat(tr("Duplicates"), &duplicate, 0, 50, "%.1f %%", 0, 100, 0.1f);
    edited |= ui::sliderFloat(tr("Reordering"), &reorder, 0, 50, "%.1f %%", 0, 100, 0.1f);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        ImGui::SetTooltip("%s", tr("Unreliable packets held back by one more latency, so later ones overtake them."));
    float bandwidth = static_cast<float>(c.kilobytesPerSecond);
    edited |= ui::sliderFloat(tr("Bandwidth"), &bandwidth, 0, 500, bandwidth > 0.0f ? "%.0f KB/s" : tr("no limit"), 0, FLT_MAX, 1.0f);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        ImGui::SetTooltip("%s", tr("What the connection to a client carries. More waits in a queue (up to 300 ms), then packets are lost."));
    if (edited) {
        c = {.latencyMs = latency, .jitterMs = jitter, .lossPercent = loss, .duplicatePercent = duplicate, .reorderPercent = reorder,
             .kilobytesPerSecond = bandwidth};
        changed = true;
    }
    ImGui::PopID();
    return changed;
}

void PlaySettingsPanel::drawClientStartMaps() {
    const MapRegistry& maps = context_.maps.registry();
    if (maps.maps().size() < 2 || context_.play.settings().clientCount <= 0) return;  // one map: nothing to choose
    if (!ImGui::TreeNode(tr("Where clients start"))) return;
    context_.play.settings().clientStartMaps.resize(static_cast<size_t>(context_.play.settings().clientCount));
    for (int i = 0; i < context_.play.settings().clientCount; ++i) {
        std::string& start = context_.play.settings().clientStartMaps[static_cast<size_t>(i)];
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

void PlaySettingsPanel::draw() {
    PlayService& play = context_.play;
    if (!ImGui::Begin(windowTitle("Play settings", "PlaySettings").c_str())) {
        ImGui::End();
        return;
    }
    undoService().bind(undo_);
    const bool running = play.running();

    // A singleplayer game: one player on a local server (an in-memory network); clients and lag are for
    // testing what the game would do online, so they sit under "Advanced".
    const bool singleplayer = context_.editor.projectSettings().player.gameType == GameType::Singleplayer;
    ImGui::SeparatorText(tr("Session"));
    // Server settings belong to the project (game builds use them too).
    const NetworkSettings& net = context_.editor.projectSettings().get<NetworkSettings>();
    if (singleplayer)
        ui::hint(trf("Singleplayer: a local server, {} Hz, view distance {:.0f} m", net.local.tickRate, net.interestRadius).c_str());
    else
        ui::hint(trf("Server: {} Hz, view distance {:.0f} m", net.tickRate, net.interestRadius).c_str());
    if (ui::smallButton(tr("Project Settings..."))) {
        context_.showProjectSettings(singleplayer ? "Player" : "Network");
    }
    const bool advanced = !singleplayer || ImGui::CollapsingHeader(tr("Advanced: clients and simulated network"));
    if (!advanced) {
        ImGui::BeginDisabled(running);
        drawClientStartMaps();
        ImGui::EndDisabled();
    } else {
    ImGui::BeginDisabled(running);
    ui::sliderInt(tr("Clients"), &play.settings().clientCount, 0, 16, "%d", 0, 256);
    drawClientStartMaps();
    ImGui::EndDisabled();

    ImGui::SeparatorText(tr("Simulated network (live)"));
    if (drawNetConditions("all", play.settings().network) && play.running()) play.session()->setNetworkConditions(play.settings().network);
    if (play.running() && play.session()->clientCount() > 0 && ImGui::TreeNode(tr("Per client"))) {
        // a client of its own network: a 1v1v1 with three different pings
        for (int i = 0; i < play.session()->clientCount(); ++i) {
            ImGui::PushID(i);
            NetConditions own;
            bool custom = play.session()->clientNetworkConditions(i, own);
            ClientHost& client = play.session()->client(i);
            const std::string label = trf("Client {}", i + 1);
            if (ImGui::Checkbox(label.c_str(), &custom)) {
                if (custom) play.session()->setClientNetworkConditions(i, play.settings().network);
                else play.session()->clearClientNetworkConditions(i);
            }
            if (client.clockSynced()) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", trf("clock: rtt {:.0f} ms, jitter {:.1f} ms", client.clock().rttMs(), client.clock().jitterMs()).c_str());
            }
            if (custom) {
                ImGui::Indent();
                if (drawNetConditions(label.c_str(), own)) play.session()->setClientNetworkConditions(i, own);
                ImGui::Unindent();
            }
            ImGui::PopID();
        }
        ImGui::TreePop();
    }
    }  // advanced
    float timeScale = play.timeScale();
    if (ui::sliderFloat(tr("Time scale"), &timeScale, 0.1f, 4.0f, "x%.3f", 0.001f, 100.0f, 0.01f)) play.setTimeScale(timeScale);
    bool overlay = play.streamingOverlay();
    if (ImGui::Checkbox(tr("Streaming overlay (Game view)"), &overlay)) play.showStreamingOverlay(overlay);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        ImGui::SetTooltip("%s", tr("Open worlds: the cells loaded around the camera, their memory and loading times."));
    bool graphs = play.frameGraphs();
    if (ImGui::Checkbox(tr("Frame time graphs (Game view)"), &graphs)) play.showFrameGraphs(graphs);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        ImGui::SetTooltip("%s", tr("Where the time of each frame goes on the CPU and the GPU, and how even the movement is. The frames are the editor's, "
                                   "with its windows; a game build shows its own with F3, pressed twice."));
    bool costs = play.gpuCosts();
    if (ImGui::Checkbox(tr("Cost of every effect on the GPU (Game view)"), &costs)) play.showGpuCosts(costs);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        ImGui::SetTooltip("%s", tr("How many milliseconds each stage and effect of the picture takes on the graphics card. A game build shows it with F3, "
                                   "pressed three times."));

    if (running) {
        ImGui::SeparatorText(tr("Clients"));
        if (ui::button(tr("+ add client"))) play.session()->addClient();
        ImGui::SameLine();
        ImGui::BeginDisabled(play.session()->clientCount() == 0);
        if (ui::button(tr("- remove last"))) play.removeLastClient();
        ImGui::EndDisabled();
    }

    ImGui::SeparatorText("C#");
    ImGui::BeginDisabled(context_.build.scripts.job.running());
    if (ui::button(context_.build.scripts.job.running() ? tr("Building...") : tr("Build scripts (Ctrl+R)"))) context_.editor.buildScripts();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("automatically"), &context_.settings.autoBuildScripts)) context_.editor.saveEditorSettings();
    ui::hint(running ? tr("Playing: code changes reload live, component changes apply after Stop.")
                     : tr("Changed components appear in the inspector after the build."));
    ImGui::End();
}

}  // namespace me::editor
