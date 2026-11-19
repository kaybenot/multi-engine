// The Profiler window: record what the editor, the play-mode server and clients do every
// frame, look at one frame as a timeline and as a table of functions, compare counters.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

#include <SDL3/SDL_dialog.h>

#include "ProfilerEditor.h"
#include "me/editor/EditorUi.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"
#include "me/editor/Platform.h"
#include "me/profiler/Recorder.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

ImU32 zoneColor(const std::string& name) {
    // stable pleasant colours per name
    uint32_t h = 2166136261u;
    for (char c : name) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
    float hue = static_cast<float>(h % 360) / 360.0f;
    float r, g, b;
    ImGui::ColorConvertHSVtoRGB(hue, 0.45f, 0.75f, r, g, b);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 1.0f));
}

std::string formatMs(double ms) { return ms >= 1.0 ? std::format("{:.2f} ms", ms) : std::format("{:.0f} us", ms * 1000.0); }

}  // namespace

// ============================================================================ recording + files

void ProfilerEditor::startRecording() {
    live_ = true;
    loadedFile_.clear();
    selected_ = -1;
    followLatest_ = true;
    profiler::Recorder::instance().setSource("Editor");
    profiler::Recorder::instance().start("Editor", static_cast<uint32_t>(maxFrames_));
}

void ProfilerEditor::stopRecording() {
    profiler::Recorder::instance().stop();
    capture_ = profiler::Recorder::instance().snapshot();
    if (selected_ < 0 || selected_ >= static_cast<int>(capture_.frames.size())) selected_ = static_cast<int>(capture_.frames.size()) - 1;
}

void ProfilerEditor::openFileDialog(bool save, bool chromeTrace) {
    static const SDL_DialogFileFilter meprof{"Profiler capture", "meprof"};
    static const SDL_DialogFileFilter trace{"Chrome trace", "json"};
    pendingDialogKind_ = !save ? 0 : chromeTrace ? 2 : 1;
    auto callback = [](void* userdata, const char* const* files, int) {
        auto* self = static_cast<ProfilerEditor*>(userdata);
        if (!files || !files[0]) return;
        std::lock_guard lock(self->dialogMutex_);
        self->dialogResults_.push_back({self->pendingDialogKind_, files[0]});
    };
    std::string location = pathToUtf8(context_->project().root / "Library" / "Profiles");
    std::error_code ec;
    fs::create_directories(context_->project().root / "Library" / "Profiles", ec);
    if (!save) SDL_ShowOpenFileDialog(callback, this, nullptr, &meprof, 1, location.c_str(), false);
    else SDL_ShowSaveFileDialog(callback, this, nullptr, chromeTrace ? &trace : &meprof, 1, location.c_str());
}

void ProfilerEditor::handleDialogResults() {
    std::vector<DialogResult> results;
    {
        std::lock_guard lock(dialogMutex_);
        results.swap(dialogResults_);
    }
    for (const DialogResult& r : results) {
        fs::path file = pathFromUtf8(r.path);
        std::string error;
        if (r.kind == 0) {
            profiler::Capture loaded;
            if (!profiler::Capture::load(file, loaded, &error)) {
                logError("{}", error);
                continue;
            }
            profiler::Recorder::instance().stop();
            capture_ = std::move(loaded);
            live_ = false;
            loadedFile_ = pathToUtf8(file.filename());
            selected_ = capture_.frames.empty() ? -1 : 0;
            followLatest_ = false;
            logInfo("{}", trf("Capture opened: {} ({} frames)", loadedFile_, capture_.frames.size()));
        } else {
            if (r.kind == 1 && file.extension() != ".meprof") file += ".meprof";
            if (r.kind == 2 && file.extension() != ".json") file += ".json";
            bool ok = r.kind == 1 ? capture_.save(file, &error) : capture_.exportChromeTrace(file, &error);
            if (ok) logInfo("{}", trf("Saved: {}", pathToUtf8(file)));
            else logError("{}", error);
        }
    }
}

// ============================================================================ window

void ProfilerEditor::drawProfiler(bool& open) {
    ImGui::SetNextWindowSize(ImVec2(1000, 600), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Profiler", "Profiler").c_str(), &open)) {
        ImGui::End();
        return;
    }
    ::me::editor::undoService().bindNone();  // measurements and how they are shown
    drawToolbar();
    if (capture_.frames.empty()) {
        ImGui::Spacing();
        ImGui::TextWrapped("%s", tr("Press Record and use the editor or play the game: every frame is recorded with the time of each part of the engine (server ticks, clients, physics, C# systems, rendering) and counters (draw calls, entities, GPU time). Captures from game builds (F9 in the client, --profile on the server) open with Open."));
        ImGui::End();
        return;
    }
    drawFrameGraph();
    if (selected_ < 0 || selected_ >= static_cast<int>(capture_.frames.size())) selected_ = static_cast<int>(capture_.frames.size()) - 1;
    const profiler::Frame& frame = capture_.frames[static_cast<size_t>(selected_)];

    ImGui::Text("%s", trf("Frame {} of {}: {}", selected_ + 1, capture_.frames.size(), formatMs(frame.milliseconds())).c_str());
    ImGui::SameLine();
    ImGui::Checkbox(tr("follow latest"), &followLatest_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    ImGui::SliderInt(tr("frames in table"), &rangeFrames_, 1, std::max(1, std::min(300, static_cast<int>(capture_.frames.size()))));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The table shows the average over this many frames, ending with the selected one."));

    if (ImGui::BeginTabBar("views")) {
        if (ImGui::BeginTabItem(tr("Timeline"))) {
            drawTimeline(frame);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Hierarchy"))) {
            const size_t count = static_cast<size_t>(std::clamp(rangeFrames_, 1, selected_ + 1));
            drawHierarchy(static_cast<size_t>(selected_) + 1 - count, count);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Counters"))) {
            drawCounters(frame);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

void ProfilerEditor::drawToolbar() {
    profiler::Recorder& rec = profiler::Recorder::instance();
    const bool recording = rec.recording();
    if (!recording) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.18f, 0.16f, 1));
        if (ImGui::Button(tr("Record"))) startRecording();
        ImGui::PopStyleColor();
    } else {
        if (ImGui::Button(tr("Stop"))) stopRecording();
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1, 0.35f, 0.3f, 1), "%s", tr("REC"));
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(recording);
    if (ImGui::Button(tr("Clear"))) {
        rec.clear();
        capture_ = {};
        live_ = true;
        loadedFile_.clear();
        selected_ = -1;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Open..."))) openFileDialog(false, false);
    ImGui::SameLine();
    ImGui::BeginDisabled(capture_.frames.empty());
    if (ImGui::Button(tr("Save..."))) openFileDialog(true, false);
    ImGui::SameLine();
    if (ImGui::Button(tr("Export for Perfetto..."))) openFileDialog(true, true);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Chrome trace format: open it in ui.perfetto.dev or chrome://tracing."));
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110);
    if (ImGui::DragInt(tr("frames kept"), &maxFrames_, 10.0f, 60, 100000, "%d", ImGuiSliderFlags_AlwaysClamp)) {
        context_->packageSettings("me.profiler")["maxFrames"] = maxFrames_;
        context_->saveEditorSettings();
    }
    ImGui::SameLine();
    if (!live_) ImGui::TextDisabled("%s", trf("file: {}  ({}, {})", loadedFile_, capture_.source, capture_.created).c_str());
    else if (!capture_.frames.empty()) ImGui::TextDisabled("%s", trf("{} frames, {} zones", capture_.frames.size(), capture_.zones.size()).c_str());
}

void ProfilerEditor::drawFrameGraph() {
    // which value the bars show
    const char* current = graphCounter_ < 0 ? tr("Frame time") : capture_.names[static_cast<size_t>(graphCounter_)].c_str();
    ImGui::SetNextItemWidth(180);
    if (ImGui::BeginCombo("##graph", current)) {
        if (ImGui::Selectable(tr("Frame time"), graphCounter_ < 0)) graphCounter_ = -1;
        std::vector<int> counters;
        for (const auto& c : capture_.counters)
            if (std::find(counters.begin(), counters.end(), static_cast<int>(c.name)) == counters.end()) counters.push_back(static_cast<int>(c.name));
        for (int c : counters)
            if (ImGui::Selectable(capture_.names[static_cast<size_t>(c)].c_str(), graphCounter_ == c)) graphCounter_ = c;
        ImGui::EndCombo();
    }
    const size_t n = capture_.frames.size();
    std::vector<float> values(n);
    float maxValue = graphCounter_ < 0 ? 33.4f : 1.0f;
    for (size_t i = 0; i < n; ++i) {
        const profiler::Frame& f = capture_.frames[i];
        values[i] = graphCounter_ < 0 ? static_cast<float>(f.milliseconds()) : static_cast<float>(capture_.counter(f, static_cast<uint32_t>(graphCounter_)));
        maxValue = std::max(maxValue, values[i]);
    }
    const float height = 90.0f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    ImGui::InvisibleButton("graph", ImVec2(width, height));
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height), IM_COL32(25, 25, 30, 255));
    auto yOf = [&](float v) { return origin.y + height - (v / maxValue) * (height - 4.0f); };
    if (graphCounter_ < 0)
        for (float ms : {16.67f, 33.33f}) {
            float y = yOf(ms);
            draw->AddLine(ImVec2(origin.x, y), ImVec2(origin.x + width, y), IM_COL32(255, 255, 255, 40));
            draw->AddText(ImVec2(origin.x + 2, y - 13), IM_COL32(255, 255, 255, 90), ms < 20 ? "60 FPS" : "30 FPS");
        }
    const float barWidth = width / static_cast<float>(std::max<size_t>(n, 1));
    for (size_t i = 0; i < n; ++i) {
        float x0 = origin.x + barWidth * static_cast<float>(i);
        float x1 = std::max(x0 + 1.0f, x0 + barWidth - (barWidth > 3 ? 1.0f : 0.0f));
        ImU32 color = IM_COL32(90, 170, 240, 255);
        if (graphCounter_ < 0) color = values[i] > 33.4f ? IM_COL32(235, 90, 80, 255) : values[i] > 16.7f ? IM_COL32(240, 190, 70, 255) : IM_COL32(90, 200, 120, 255);
        if (static_cast<int>(i) == selected_) color = IM_COL32(255, 255, 255, 255);
        draw->AddRectFilled(ImVec2(x0, yOf(values[i])), ImVec2(x1, origin.y + height), color);
    }
    if (ImGui::IsItemHovered() && n > 0) {
        size_t i = static_cast<size_t>(std::clamp((ImGui::GetMousePos().x - origin.x) / barWidth, 0.0f, static_cast<float>(n - 1)));
        ImGui::SetTooltip("%s", trf("Frame {}: {}", i + 1, graphCounter_ < 0 ? formatMs(values[i]) : std::format("{:.2f}", values[i])).c_str());
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            selected_ = static_cast<int>(i);
            followLatest_ = false;
        }
    }
}

void ProfilerEditor::drawTimeline(const profiler::Frame& frame) {
    const double frameNs = static_cast<double>(std::max<uint64_t>(1, frame.end - frame.start));
    // lanes: threads with zones in this frame, each as deep as its deepest zone
    std::vector<int> depth(capture_.threads.size() + 1, -1);
    for (uint32_t i = 0; i < frame.zoneCount; ++i) {
        const profiler::Zone& z = capture_.zones[frame.firstZone + i];
        if (z.thread < depth.size()) depth[z.thread] = std::max(depth[z.thread], static_cast<int>(z.depth));
    }
    const float rowH = ImGui::GetTextLineHeight() + 4.0f;
    const float labelW = 150.0f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = std::max(100.0f, ImGui::GetContentRegionAvail().x - labelW);
    float totalH = 0;
    for (int d : depth)
        if (d >= 0) totalH += (static_cast<float>(d) + 1.0f) * rowH + 6.0f;
    totalH = std::max(totalH, rowH);

    ImGui::BeginChild("timeline", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    const ImVec2 o = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("area", ImVec2(labelW + width, totalH + 20));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    (void)origin;

    // zoom (wheel, around the mouse) and pan (drag)
    const float visible = 1.0f / timelineZoom_;
    if (hovered && ImGui::GetIO().MouseWheel != 0) {
        float mouseT = timelineOffset_ + std::clamp((ImGui::GetMousePos().x - o.x - labelW) / width, 0.0f, 1.0f) * visible;
        timelineZoom_ = std::clamp(timelineZoom_ * (ImGui::GetIO().MouseWheel > 0 ? 1.25f : 0.8f), 1.0f, 2000.0f);
        float newVisible = 1.0f / timelineZoom_;
        timelineOffset_ = mouseT - (mouseT - timelineOffset_) * (newVisible / visible);
    }
    if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) timelineOffset_ -= ImGui::GetIO().MouseDelta.x / width / timelineZoom_;
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        timelineZoom_ = 1.0f;
        timelineOffset_ = 0.0f;
    }
    timelineOffset_ = std::clamp(timelineOffset_, 0.0f, 1.0f - 1.0f / timelineZoom_);
    auto xOf = [&](uint64_t t) {
        double rel = static_cast<double>(t - frame.start) / frameNs;
        return o.x + labelW + static_cast<float>((rel - timelineOffset_) * timelineZoom_) * width;
    };

    // time ruler
    const float rulerY = o.y;
    const double visibleMs = frameNs / 1e6 / timelineZoom_;
    // grid every 1, 2 or 5 x 10^n ms, about 5..10 lines
    double step = std::pow(10.0, std::floor(std::log10(std::max(visibleMs, 1e-6) / 8.0)));
    if (visibleMs / step > 40) step *= 5;
    else if (visibleMs / step > 16) step *= 2;
    const double startMs = timelineOffset_ * frameNs / 1e6;
    for (double t = std::ceil(startMs / step) * step; t < startMs + visibleMs; t += step) {
        float x = o.x + labelW + static_cast<float>((t - startMs) / visibleMs) * width;
        draw->AddLine(ImVec2(x, rulerY), ImVec2(x, rulerY + totalH + 18), IM_COL32(255, 255, 255, 18));
        draw->AddText(ImVec2(x + 2, rulerY), IM_COL32(170, 170, 170, 255), formatMs(t).c_str());
    }

    float y = o.y + 18.0f;
    const profiler::Zone* hoveredZone = nullptr;
    draw->PushClipRect(ImVec2(o.x, o.y), ImVec2(o.x + labelW + width, o.y + totalH + 20), true);
    for (size_t t = 0; t < depth.size(); ++t) {
        if (depth[t] < 0) continue;
        const float laneH = (static_cast<float>(depth[t]) + 1.0f) * rowH;
        draw->AddRectFilled(ImVec2(o.x, y), ImVec2(o.x + labelW - 4, y + laneH), IM_COL32(40, 40, 48, 255));
        const std::string& threadName = t < capture_.threads.size() ? capture_.threads[t] : std::string("?");
        draw->AddText(ImVec2(o.x + 4, y + 2), IM_COL32(220, 220, 220, 255), threadName.c_str());
        draw->PushClipRect(ImVec2(o.x + labelW, y), ImVec2(o.x + labelW + width, y + laneH), true);
        for (uint32_t i = 0; i < frame.zoneCount; ++i) {
            const profiler::Zone& z = capture_.zones[frame.firstZone + i];
            if (z.thread != t) continue;
            float x0 = xOf(z.start), x1 = std::max(xOf(z.end), x0 + 1.0f);
            if (x1 < o.x + labelW || x0 > o.x + labelW + width) continue;
            float zy = y + static_cast<float>(z.depth) * rowH;
            const std::string& name = capture_.names[z.name];
            draw->AddRectFilled(ImVec2(x0, zy), ImVec2(x1, zy + rowH - 2), zoneColor(name), ::me::editor::ui::rounding(::me::editor::ui::Shape::Grab));
            if (x1 - x0 > 30.0f) {
                std::string text = name + "  " + formatMs(static_cast<double>(z.duration()) / 1e6);
                draw->PushClipRect(ImVec2(std::max(x0, o.x + labelW), zy), ImVec2(x1, zy + rowH), true);
                draw->AddText(ImVec2(std::max(x0, o.x + labelW) + 3, zy + 1), IM_COL32(15, 15, 15, 255), text.c_str());
                draw->PopClipRect();
            }
            ImVec2 m = ImGui::GetMousePos();
            if (hovered && m.x >= x0 && m.x <= x1 && m.y >= zy && m.y < zy + rowH) hoveredZone = &z;
        }
        draw->PopClipRect();
        y += laneH + 6.0f;
    }
    draw->PopClipRect();
    if (hoveredZone) {
        double ms = static_cast<double>(hoveredZone->duration()) / 1e6;
        ImGui::SetTooltip("%s\n%s  (%.1f %% %s)", capture_.names[hoveredZone->name].c_str(), formatMs(ms).c_str(), 100.0 * ms / (frameNs / 1e6),
                          tr("of the frame"));
    }
    ::me::editor::ui::hint(tr("Wheel: zoom   drag: move   double-click: whole frame"));
    ImGui::EndChild();
}

void ProfilerEditor::drawHierarchy(size_t firstFrame, size_t count) {
    std::vector<profiler::ZoneStats> stats = profiler::summarize(capture_, firstFrame, count);
    double frameMs = 0;
    for (size_t i = firstFrame; i < firstFrame + count && i < capture_.frames.size(); ++i) frameMs += capture_.frames[i].milliseconds();
    const double perFrame = 1.0 / static_cast<double>(std::max<size_t>(count, 1));
    frameMs *= perFrame;
    if (!ImGui::BeginTable("zones", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Sortable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("Name"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(tr("Calls"), ImGuiTableColumnFlags_WidthFixed, 60);
    ImGui::TableSetupColumn(tr("Total"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending, 90);
    ImGui::TableSetupColumn(tr("Self"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 90);
    ImGui::TableSetupColumn(tr("Max"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 90);
    ImGui::TableSetupColumn(tr("% of frame"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 80);
    ImGui::TableHeadersRow();
    if (ImGuiTableSortSpecs* sort = ImGui::TableGetSortSpecs(); sort && sort->SpecsCount > 0) {
        const ImGuiTableColumnSortSpecs& s = sort->Specs[0];
        const bool asc = s.SortDirection == ImGuiSortDirection_Ascending;
        std::sort(stats.begin(), stats.end(), [&](const profiler::ZoneStats& a, const profiler::ZoneStats& b) {
            auto key = [&](const profiler::ZoneStats& z) -> double {
                switch (s.ColumnIndex) {
                    case 1: return z.calls;
                    case 3: return z.selfMs;
                    case 4: return z.maxMs;
                    default: return z.totalMs;
                }
            };
            if (s.ColumnIndex == 0) return asc ? capture_.names[a.name] < capture_.names[b.name] : capture_.names[a.name] > capture_.names[b.name];
            return asc ? key(a) < key(b) : key(a) > key(b);
        });
    }
    for (const profiler::ZoneStats& z : stats) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(capture_.names[z.name].c_str());
        ImGui::TableNextColumn();
        ImGui::Text("%.1f", z.calls * perFrame);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(formatMs(z.totalMs * perFrame).c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(formatMs(z.selfMs * perFrame).c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(formatMs(z.maxMs).c_str());
        ImGui::TableNextColumn();
        ImGui::Text("%.1f %%", frameMs > 0 ? 100.0 * z.totalMs * perFrame / frameMs : 0.0);
    }
    ImGui::EndTable();
}

void ProfilerEditor::drawCounters(const profiler::Frame& frame) {
    if (frame.counterCount == 0) {
        ImGui::TextDisabled("%s", tr("No counters in this frame."));
        return;
    }
    if (!ImGui::BeginTable("counters", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) return;
    ImGui::TableSetupColumn(tr("Counter"));
    ImGui::TableSetupColumn(tr("Value"));
    ImGui::TableHeadersRow();
    std::vector<uint32_t> seen;
    for (uint32_t i = frame.counterCount; i-- > 0;) {  // newest value of each counter
        const profiler::CounterValue& c = capture_.counters[frame.firstCounter + i];
        if (std::find(seen.begin(), seen.end(), c.name) != seen.end()) continue;
        seen.push_back(c.name);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(capture_.names[c.name].c_str());
        ImGui::TableNextColumn();
        if (c.value == std::floor(c.value)) ImGui::Text("%.0f", c.value);
        else ImGui::Text("%.3f", c.value);
    }
    ImGui::EndTable();
}

}  // namespace me::editor
