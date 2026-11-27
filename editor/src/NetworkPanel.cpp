#include "NetworkPanel.h"

#include <algorithm>
#include <iterator>

#include <imgui.h>

#include "PlayService.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"
#include "me/replication/ClientHost.h"

namespace me::editor {

void NetworkPanel::reset() {
    lastReliable_ = lastUnreliable_ = 0;
    std::fill(std::begin(reliableKBs_), std::end(reliableKBs_), 0.0f);
    std::fill(std::begin(unreliableKBs_), std::end(unreliableKBs_), 0.0f);
}

void NetworkPanel::sample(float dt) {
    timer_ += dt;
    if (timer_ < 1.0f) return;
    timer_ -= 1.0f;
    MapInstance* viewed = context_.play.viewedInstance();
    if (!viewed) return;
    const auto& s = viewed->stats();
    if (viewed->id() != instance_) {  // another instance: its own counters
        instance_ = viewed->id();
        lastReliable_ = s.reliableBytes;
        lastUnreliable_ = s.unreliableBytes;
    }
    reliableKBs_[offset_] = static_cast<float>(s.reliableBytes - lastReliable_) / 1024.0f;
    unreliableKBs_[offset_] = static_cast<float>(s.unreliableBytes - lastUnreliable_) / 1024.0f;
    offset_ = (offset_ + 1) % kHistory;
    lastReliable_ = s.reliableBytes;
    lastUnreliable_ = s.unreliableBytes;
}

void NetworkPanel::draw() {
    PlayService& play = context_.play;
    if (!ImGui::Begin(windowTitle("Network", "Network").c_str())) {
        ImGui::End();
        return;
    }
    undoService().bindNone();  // statistics
    if (!play.running()) {
        ImGui::TextDisabled("%s", tr("Statistics appear in play mode."));
        ImGui::End();
        return;
    }
    static const MapInstance::Stats none{};
    const auto& s = play.viewedInstance() ? play.viewedInstance()->stats() : none;
    float lastR = reliableKBs_[(offset_ + kHistory - 1) % kHistory];
    float lastU = unreliableKBs_[(offset_ + kHistory - 1) % kHistory];
    ImGui::TextUnformatted(trf("Server: tick {}  |  sent: {:.1f} kB/s reliable, {:.1f} kB/s unreliable  |  snapshots cut by budget: {}",
                               play.session()->server().currentTick(), lastR, lastU, s.snapshotsTruncated)
                               .c_str());
    float maxValue = 1.0f;
    for (float v : unreliableKBs_) maxValue = std::max(maxValue, v);
    for (float v : reliableKBs_) maxValue = std::max(maxValue, v);
    float plotWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    ImGui::PlotLines("##unrel", unreliableKBs_, kHistory, offset_, tr("unreliable kB/s"), 0, maxValue * 1.1f, ImVec2(plotWidth, 60));
    ImGui::SameLine();
    ImGui::PlotLines("##rel", reliableKBs_, kHistory, offset_, tr("reliable kB/s"), 0, maxValue * 1.1f, ImVec2(plotWidth, 60));

    if (ImGui::BeginTable("clients", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn(tr("Client"));
        ImGui::TableSetupColumn(tr("Player"));
        ImGui::TableSetupColumn(tr("Sees entities"));
        ImGui::TableSetupColumn(tr("Snapshots (applied / discarded)"));
        ImGui::TableSetupColumn(tr("Received"));
        ImGui::TableSetupColumn(tr("Server tick / render tick"));
        ImGui::TableSetupColumn(tr("Prediction (corrections / waiting)"));
        ImGui::TableHeadersRow();
        for (int c = 0; c < play.session()->clientCount(); ++c) {
            ClientHost& client = play.session()->client(c);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%d", c);
            ImGui::TableNextColumn();
            ImGui::Text("%u%s", client.id(), client.connected() ? "" : tr(" (connecting...)"));
            ImGui::TableNextColumn();
            ImGui::Text("%zu", client.world().entityCount());
            ImGui::TableNextColumn();
            ImGui::Text("%llu / %llu", static_cast<unsigned long long>(client.stats().snapshotsApplied),
                        static_cast<unsigned long long>(client.stats().snapshotsDiscarded));
            ImGui::TableNextColumn();
            ImGui::Text("%.1f kB", client.stats().bytesReceived / 1024.0);
            ImGui::TableNextColumn();
            ImGui::Text("%u / %.1f", client.latestServerTick(), client.renderTick());
            ImGui::TableNextColumn();
            if (client.predictedEntity() != kInvalidEntity) {
                const auto& ps = client.predictionStats();
                ImGui::Text("%llu / %u", static_cast<unsigned long long>(ps.corrections), ps.unacknowledged);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", trf("Corrections: the server disagreed with the prediction and the client replayed its inputs.\nWaiting: inputs not yet confirmed (about the round trip time x 60).\nLast correction: {:.3f} m", ps.lastError).c_str());
            } else {
                ImGui::TextDisabled("-");
            }
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

}  // namespace me::editor
