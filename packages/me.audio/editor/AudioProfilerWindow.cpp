#include "AudioProfilerWindow.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <imgui.h>

#include "AudioUi.h"
#include "me/audio/Plugin.h"
#include "me/editor/Colors.h"
#include "me/editor/CurveEditor.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"

namespace me::editor {
using namespace me::audio;

namespace {

std::string eventName(EditorContext& context, AssetId id) {
    if (const AssetInfo* info = context.assets().find(id)) return pathToUtf8(info->path.stem());
    return tr("(preview)");
}

}  // namespace

void AudioProfilerWindow::sample() {
    if (paused_) return;
    const double now = ImGui::GetTime();
    if (now - lastSample_ < 1.0 / 30.0) return;  // 8 seconds of history at 30 samples a second
    lastSample_ = now;
    AudioEngine& engine = AudioEngine::instance();
    stats_ = engine.stats();
    instances_ = engine.instanceInfos();
    buses_ = engine.busInfos();
    at_ = (at_ + 1) % kHistory;
    mixMs_.push(stats_.mixMs, at_);
    voices_.push(static_cast<float>(stats_.voices), at_);
    virtual_.push(static_cast<float>(stats_.virtualInstances), at_);
    cacheMb_.push(static_cast<float>(stats_.cacheBytes) / (1024.0f * 1024.0f), at_);
    for (const BusInfo& b : buses_) busDb_[b.name].push(std::max(-60.0f, ui::toDb(std::max(b.peak[0], b.peak[1]))), at_);
}

void AudioProfilerWindow::plot(const char* label, const Series& series, float scaleMax, const char* overlayText, float lineAt) const {
    const ImVec2 size(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 3.2f);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::PlotLines(label, series.values, kHistory, (at_ + 1) % kHistory, overlayText, 0.0f, scaleMax, size);
    if (lineAt >= 0.0f && lineAt <= scaleMax) {  // a limit: the block's length, the voice budget
        const float y = p0.y + size.y * (1.0f - lineAt / scaleMax);
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p0.x, y), ImVec2(p0.x + size.x, y), ui::color(ui::Role::Bad, 0.7f));
    }
}

void AudioProfilerWindow::drawWindow(EditorContext& context, bool& open) {
    ImGui::SetNextWindowSize(ImVec2(820, 560), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin((std::string(tr("Audio Profiler")) + "###AudioProfiler").c_str(), &open)) {
        ImGui::End();
        return;
    }
    ::me::editor::undoService().bindNone();  // nothing here is an edit of the project
    sample();
    const AudioStats& st = stats_;
    if (!lateKnown_) lateAtOpen_ = st.lateBlocks, lateKnown_ = true;
    if (const double now = ImGui::GetTime(); !paused_ && now - lastCosts_ >= 0.5) {
        lastCosts_ = now;
        costs_.clear();
        for (CostInfo& c : AudioEngine::instance().costs()) costs_[c.id] = std::move(c);
    }
    auto percent = [&](float ms) { return st.blockMs > 0.0f ? 100.0f * ms / st.blockMs : 0.0f; };
    ImGui::Checkbox(tr("Pause"), &paused_);
    ImGui::SameLine();
    ImGui::Checkbox(tr("Show in the scene"), &overlay_);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Every playing 3D sound in the Scene and Game views: where it is and how far it reaches (dim: virtual)."));
    ImGui::SameLine();
    if (!st.running) {
        ImGui::TextDisabled("%s", tr("Audio is off: it starts with the first sound."));
    } else {
        ImGui::TextDisabled("%s", trf("{} - {} Hz, blocks of {} ({:.1f} ms) - {}", st.silent ? std::string(tr("no device")) : st.device, st.sampleRate, st.frameSize,
                                      st.blockMs, st.spatializer).c_str());
    }

    // ---- over time
    if (ImGui::BeginTable("graphs", 2, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextColumn();
        char text[128];
        std::snprintf(text, sizeof(text), "%s",
                      trf("Mixing a block: {:.2f} ms (worst of the last second {:.2f}) of {:.1f}, {} late", st.mixMs, st.mixPeakMs, st.blockMs, st.lateBlocks - lateAtOpen_).c_str());
        plot("##mix", mixMs_, std::max(st.blockMs, 1.0f), text, st.blockMs);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Time the audio thread takes per block. At the red line it takes as long as the block lasts: sound breaks up. Late: blocks that took longer than they last since the window opened."));
        std::snprintf(text, sizeof(text), "%s", trf("Decoded sounds: {} in {:.1f} of {:.0f} MB ({} loading)", st.cachedSounds, static_cast<double>(st.cacheBytes) / 1048576.0,
                                                    static_cast<double>(st.cacheBudget) / 1048576.0, st.loadingSounds).c_str());
        plot("##cache", cacheMb_, std::max(1.0f, static_cast<float>(st.cacheBudget) / 1048576.0f), text);
        ImGui::TableNextColumn();
        std::snprintf(text, sizeof(text), "%s", trf("Voices mixed: {} of {} ({} through the spatializer)", st.voices, st.maxVoices, st.spatialVoices).c_str());
        plot("##voices", voices_, static_cast<float>(std::max(1, st.maxVoices)), text, static_cast<float>(st.maxVoices));
        std::snprintf(text, sizeof(text), "%s", trf("Events playing: {}, of them virtual: {}", st.instances, st.virtualInstances).c_str());
        plot("##virtual", virtual_, static_cast<float>(std::max(8, st.instances)), text);
        ImGui::EndTable();
    }
    if (st.decodedByCaller > 0)
        ui::helpBox(trf("{} sound files were decoded on a thread that plays sounds (synchronous loading).", st.decodedByCaller).c_str(), 1);

    // ---- buses
    if (ImGui::CollapsingHeader(tr("Bus levels"), ImGuiTreeNodeFlags_DefaultOpen)) {
        const float fs = ImGui::GetFontSize();
        const int columns = std::max(1, static_cast<int>(ImGui::GetContentRegionAvail().x / (fs * 12.0f)));
        if (ImGui::BeginTable("buses", columns, ImGuiTableFlags_SizingStretchSame)) {
            for (const BusInfo& b : buses_) {
                ImGui::TableNextColumn();
                const auto it = busDb_.find(b.name);
                if (it == busDb_.end()) continue;
                const float peak = std::max(b.peak[0], b.peak[1]);
                char text[96];
                if (peak <= 1e-6f) std::snprintf(text, sizeof(text), "%s  -inf", b.name.c_str());
                else std::snprintf(text, sizeof(text), "%s  %+.1f dB%s", b.name.c_str(), ui::toDb(peak), b.audible ? "" : "  (muted)");
                // -60 .. +6 dB drawn as 0 .. 66
                Series shifted;
                for (int i = 0; i < kHistory; ++i) shifted.values[i] = it->second.values[i] + 60.0f;
                ImGui::PushID(b.name.c_str());
                plot("##bus", shifted, 66.0f, text, 60.0f);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }

    // ---- what each event costs, by track and effect
    if (ImGui::CollapsingHeader(tr("Cost by track and effect"))) {
        ui::hint(tr("Milliseconds of the audio thread per block (and the share of the block's time), measured while this window is open. A track's time is its instrument and effects; the event's also counts its clips and its own effects."));
        auto row = [&](const char* name, float ms, const char* extra) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name);
            ImGui::TableNextColumn();
            ImGui::Text("%.3f ms", ms);
            ImGui::TableNextColumn();
            const float share = std::min(1.0f, percent(ms) / 100.0f);
            ImGui::ProgressBar(share, ImVec2(-FLT_MIN, 0), trf("{:.1f}%", percent(ms)).c_str());
            ImGui::TableNextColumn();
            if (extra) ImGui::TextDisabled("%s", extra);
        };
        if (costs_.empty()) ImGui::TextDisabled("%s", tr("Nothing is mixed now."));
        else if (ImGui::BeginTable("costs", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn(tr("Event, track, effect"), ImGuiTableColumnFlags_WidthStretch, 3.0f);
            ImGui::TableSetupColumn(tr("Time"), ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn(tr("Of a block"), ImGuiTableColumnFlags_WidthStretch, 2.0f);
            ImGui::TableSetupColumn(tr("Voices"), ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableHeadersRow();
            std::vector<const CostInfo*> sorted;
            for (const auto& [id, c] : costs_) sorted.push_back(&c);
            std::sort(sorted.begin(), sorted.end(), [](const CostInfo* a, const CostInfo* b) { return a->ms > b->ms; });
            for (const CostInfo* c : sorted) {
                const std::string name = eventName(context, c->event);
                row(name.c_str(), c->ms, nullptr);
                for (const CostInfo::Track& t : c->tracks) {
                    if (t.ms <= 0.0f && t.elements.empty()) continue;
                    const std::string trackName = "    " + t.name;
                    const std::string voices = t.voices >= 0 ? trf("{} voices", t.voices) : std::string();
                    row(trackName.c_str(), t.ms, voices.empty() ? nullptr : voices.c_str());
                    for (const CostInfo::Element& e : t.elements) {
                        const PluginFactory* f = findPlugin(e.plugin);
                        const std::string label = "        " + std::string(f ? tr(f->info->name) : e.plugin.c_str());
                        row(label.c_str(), e.ms, nullptr);
                    }
                }
                for (const CostInfo::Element& e : c->chain) {
                    const PluginFactory* f = findPlugin(e.plugin);
                    const std::string label = "    " + std::string(f ? tr(f->info->name) : e.plugin.c_str()) + " " + tr("(event)");
                    row(label.c_str(), e.ms, nullptr);
                }
            }
            ImGui::EndTable();
        }
    }
    // ---- what plays
    ImGui::SeparatorText(trf("Playing events ({})", instances_.size()).c_str());
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
    audioui::inputText(tr("Filter"), filter_);
    std::string lowerFilter = filter_;
    std::transform(lowerFilter.begin(), lowerFilter.end(), lowerFilter.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const ImGuiTableFlags flags = ImGuiTableFlags_Sortable | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable;
    if (ImGui::BeginTable("instances", 9, flags)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(tr("Event"), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(tr("State"));
        ImGui::TableSetupColumn(tr("Heard at"), ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending);
        ImGui::TableSetupColumn(tr("Distance"));
        ImGui::TableSetupColumn(tr("Priority"));
        ImGui::TableSetupColumn(tr("Voices"));
        ImGui::TableSetupColumn(tr("Bus"));
        ImGui::TableSetupColumn(tr("Timeline"));
        ImGui::TableSetupColumn(tr("Cost"));
        ImGui::TableHeadersRow();
        std::vector<const InstanceInfo*> rows;
        for (const InstanceInfo& i : instances_) rows.push_back(&i);
        if (const ImGuiTableSortSpecs* sort = ImGui::TableGetSortSpecs(); sort && sort->SpecsCount > 0) {
            const int column = sort->Specs[0].ColumnIndex;
            const bool descending = sort->Specs[0].SortDirection == ImGuiSortDirection_Descending;
            std::stable_sort(rows.begin(), rows.end(), [&](const InstanceInfo* a, const InstanceInfo* b) {
                auto key = [&](const InstanceInfo* i) -> double {
                    switch (column) {
                        case 1: return i->virtualized ? 0.0 : 1.0;
                        case 2: return i->audibility;
                        case 3: return i->distance;
                        case 4: return i->priority;
                        case 5: return i->voices;
                        case 7: return i->timeline;
                        case 8: {
                            const auto c = costs_.find(i->id);
                            return c != costs_.end() ? c->second.ms : 0.0;
                        }
                        default: return static_cast<double>(i->id);
                    }
                };
                return descending ? key(a) > key(b) : key(a) < key(b);
            });
        }
        for (const InstanceInfo* i : rows) {
            const std::string name = eventName(context, i->event);
            if (!lowerFilter.empty()) {
                std::string lower = name;
                std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (lower.find(lowerFilter) == std::string::npos) continue;
            }
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name.c_str());
            ImGui::TableNextColumn();
            if (i->paused) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("paused"));
            else if (i->stopping) ImGui::TextDisabled("%s", tr("fading out"));
            else if (i->virtualized) ImGui::TextDisabled("%s", tr("virtual"));
            else ImGui::TextColored(ui::colorVec(ui::Role::Good), "%s", !i->positioned ? tr("2D") : i->spatialized ? tr("3D (spatializer)") : tr("3D (panner)"));
            ImGui::TableNextColumn();
            if (i->audibility <= 1e-6f) ImGui::TextDisabled("-inf");
            else ImGui::Text("%+.1f dB", ui::toDb(i->audibility));
            ImGui::TableNextColumn();
            if (i->positioned) ImGui::Text("%.1f m", i->distance);
            else ImGui::TextDisabled("-");
            ImGui::TableNextColumn();
            ImGui::Text("%d", i->priority);
            ImGui::TableNextColumn();
            ImGui::Text("%d", i->voices);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(i->bus.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%.2f s", i->timeline);
            ImGui::TableNextColumn();
            if (const auto c = costs_.find(i->id); c != costs_.end()) {
                ImGui::Text("%.3f ms", c->second.ms);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", trf("{:.1f}% of a block's time", percent(c->second.ms)).c_str());
            } else {
                ImGui::TextDisabled("-");
            }
        }
        ImGui::EndTable();
    }

    ImGui::End();
}

void AudioProfilerWindow::drawOverlay(EditorContext& context, const SceneOverlay& view, Owner world) {
    sample();
    for (const InstanceInfo& i : instances_) {
        if (!i.positioned || (world && i.owner != world)) continue;
        const float alpha = i.virtualized ? 0.35f : 0.9f;
        auto circle = [&](float radius, ImU32 color) {
            if (radius <= 0.0f) return;
            constexpr int kSegments = 40;
            for (int s = 0; s < kSegments; ++s) {
                const float a0 = 6.2831853f * static_cast<float>(s) / kSegments, a1 = 6.2831853f * static_cast<float>(s + 1) / kSegments;
                view.line(i.position + Vec3{std::cos(a0) * radius, 0, std::sin(a0) * radius}, i.position + Vec3{std::cos(a1) * radius, 0, std::sin(a1) * radius},
                          color, 1.0f);
            }
        };
        circle(i.minDistance, ui::color(ui::Role::Loop, alpha));
        circle(i.cullDistance > 0.0f ? i.cullDistance : i.maxDistance, ui::color(ui::Role::Loop, alpha * 0.5f));
        ImVec2 at;
        if (!view.project(i.position, at)) continue;
        const ImU32 dot = ui::color(i.virtualized ? ui::Role::TextDim : ui::Role::Good, alpha);
        view.draw->AddCircleFilled(at, 4.0f, dot);
        const std::string name = eventName(context, i.event);
        view.draw->AddText(ImVec2(at.x + 7.0f, at.y - ImGui::GetFontSize() * 0.5f), ui::color(ui::Role::Text, alpha), name.c_str());
    }
}

}  // namespace me::editor
