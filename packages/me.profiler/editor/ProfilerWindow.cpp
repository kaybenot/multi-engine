// The Profiler window: record what the editor, the play-mode server and clients do every
// frame, look at one frame as a timeline and as a table of functions, compare counters.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <cstring>
#include <format>
#include <fstream>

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

std::string formatMs(double ms) {
    const double a = std::abs(ms);
    return a >= 1.0 ? std::format("{:.2f} ms", ms) : std::format("{:.0f} us", ms * 1000.0);
}

std::string formatBytes(double b) {
    if (b >= 1024.0 * 1024.0) return std::format("{:.1f} MB", b / (1024.0 * 1024.0));
    if (b >= 1024.0) return std::format("{:.1f} KB", b / 1024.0);
    return std::format("{:.0f} B", b);
}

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
        if (r.kind == 3) {  // B of a comparison
            if (!profiler::Capture::load(file, compareFile_, &error)) logError("{}", error);
            else compareFileName_ = pathToUtf8(file.filename());
            continue;
        }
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
    if (ImGui::Button(tr("Next slowest"))) {
        // the slowest frames, one after another
        std::vector<size_t> order(capture_.frames.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return capture_.frames[a].milliseconds() > capture_.frames[b].milliseconds(); });
        slowestCursor_ = order.empty() ? 0 : slowestCursor_ % static_cast<int>(std::min<size_t>(order.size(), 10));
        if (!order.empty()) selected_ = static_cast<int>(order[static_cast<size_t>(slowestCursor_++)]);
        followLatest_ = false;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Jumps through the 10 slowest frames of the capture."));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160);
    ImGui::InputTextWithHint("##search", tr("Search zones"), search_, sizeof search_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    ImGui::DragFloat("##threshold", &thresholdMs_, 0.01f, 0.0f, 100.0f, tr("> %.2f ms"));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Only zones longer than this (timeline and tables)."));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    ImGui::SliderInt(tr("frames in table"), &rangeFrames_, 1, std::max(1, std::min(300, static_cast<int>(capture_.frames.size()))));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The table shows the average over this many frames, ending with the selected one."));

    if (ImGui::BeginTabBar("views")) {
        if (ImGui::BeginTabItem(tr("Timeline"))) {
            drawTimeline(frame);
            ImGui::EndTabItem();
        }
        const size_t count = static_cast<size_t>(std::clamp(rangeFrames_, 1, selected_ + 1));
        const size_t first = static_cast<size_t>(selected_) + 1 - count;
        if (ImGui::BeginTabItem(tr("Hierarchy"))) {
            drawHierarchy(first, count);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Inverted"))) {
            drawInverted(first, count);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Compare"))) {
            drawCompare();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Counters"))) {
            drawCounters(frame);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Functions (samples)"))) {
            drawSamples(first, count);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Modules"))) {
            drawModules();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Memory"))) {
            drawMemory();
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
    if (ImGui::Button(tr("Remote..."))) ImGui::OpenPopup("remote");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Record a running game client or dedicated server (started with --remote-profiler, or with Project Settings > Player > Remote profiler) and read its performance statistics"));
    if (ImGui::BeginPopup("remote")) {
        drawRemote();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(capture_.frames.empty());
    if (ImGui::Button(tr("Save..."))) openFileDialog(true, false);
    ImGui::SameLine();
    if (ImGui::Button(tr("Export for Perfetto..."))) openFileDialog(true, true);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Chrome trace format: open it in ui.perfetto.dev or chrome://tracing."));
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!profiler::Recorder::samplingAvailable());
    bool sampling = rec.sampling();
    if (ImGui::Checkbox(tr("C++ sampling"), &sampling)) {
        rec.setSampling(sampling);
        context_->packageSettings("me.profiler")["sampling"] = sampling;
        context_->saveEditorSettings();
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", profiler::Recorder::samplingAvailable()
                                    ? tr("While recording, the call stacks of the engine's threads 1000 times a second: the Functions view shows every C++ function by the time it took, without zones (names from the PDB files; the main thread gets about 5-12% slower while it runs)")
                                    : tr("Sampling is only available on Windows x64"));
    ImGui::SameLine();
    // deep profiling: the project's scripts rebuilt with a zone in every method (Library/DeepProfile.props)
    const fs::path deepProps = context_->project().root / "Library" / "DeepProfile.props";
    std::error_code deepEc;
    bool deep = fs::exists(deepProps, deepEc);
    if (ImGui::Checkbox(tr("Deep C# profiling"), &deep)) {
        if (deep) {
            std::ofstream out(deepProps, std::ios::binary | std::ios::trunc);
            out << "<Project>\n  <!-- Written by the editor's Profiler: deep profiling of the scripts is on (never in game builds). -->\n"
                   "  <PropertyGroup>\n    <MultiEngineDeepProfile>true</MultiEngineDeepProfile>\n  </PropertyGroup>\n"
                   "  <Import Project=\"$(MultiEngineDir)/managed/DeepProfile.targets\" />\n</Project>\n";
        } else {
            fs::remove(deepProps, deepEc);
        }
        context_->buildScripts();  // the scripts again, with or without the zones
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Rebuilds the game's scripts with a profiler zone in every method (async methods and iterators excepted): the "
                                   "profiler shows all of the game's C# code without Profiler.Zone. Slows the scripts down a lot while recording; "
                                   "game builds never have it. Turn it off to build the scripts as usual."));
    if (deep) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "%s", tr("deep: C# slower"));
    }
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
    // the GPU: what it ran while this frame's CPU work went on (passes and their label groups, per
    // graph label), on the CPU's clock; earlier frames' work usually, the GPU runs behind
    struct GpuLane {
        uint32_t track;
        int depth;
    };
    std::vector<GpuLane> gpuLanes;
    size_t gpuFirst = 0, gpuEnd = 0;
    {
        const auto& g = capture_.gpuZones;
        const uint64_t from = frame.start > 200'000'000 ? frame.start - 200'000'000 : 0;  // zones started up to 200 ms before
        gpuFirst = static_cast<size_t>(std::lower_bound(g.begin(), g.end(), from, [](const profiler::GpuZone& z, uint64_t t) { return z.start < t; }) - g.begin());
        gpuEnd = gpuFirst;
        while (gpuEnd < g.size() && g[gpuEnd].start < frame.end) ++gpuEnd;
        for (size_t i = gpuFirst; i < gpuEnd; ++i) {
            if (g[i].end <= frame.start) continue;
            auto it = std::find_if(gpuLanes.begin(), gpuLanes.end(), [&](const GpuLane& l) { return l.track == g[i].track; });
            if (it == gpuLanes.end()) gpuLanes.push_back({g[i].track, g[i].depth});
            else it->depth = std::max(it->depth, static_cast<int>(g[i].depth));
        }
        for (const GpuLane& l : gpuLanes) totalH += (static_cast<float>(l.depth) + 1.0f) * rowH + 6.0f;
    }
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
            if (thresholdMs_ > 0 && static_cast<double>(z.duration()) / 1e6 < thresholdMs_) continue;
            ImU32 color = capture_.isWait(z.name) ? IM_COL32(110, 110, 125, 255) : zoneColor(name);
            if (search_[0] && !zoneMatches(z.name)) color = (color & 0x00FFFFFFu) | 0x50000000u;  // dimmed: not what is searched
            draw->AddRectFilled(ImVec2(x0, zy), ImVec2(x1, zy + rowH - 2), color, ::me::editor::ui::rounding(::me::editor::ui::Shape::Grab));
            if (search_[0] && zoneMatches(z.name)) draw->AddRect(ImVec2(x0, zy), ImVec2(x1, zy + rowH - 2), IM_COL32(255, 255, 255, 230));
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
    const profiler::GpuZone* hoveredGpu = nullptr;
    for (const GpuLane& lane : gpuLanes) {
        const float laneH = (static_cast<float>(lane.depth) + 1.0f) * rowH;
        draw->AddRectFilled(ImVec2(o.x, y), ImVec2(o.x + labelW - 4, y + laneH), IM_COL32(48, 36, 30, 255));
        const std::string laneName = "GPU: " + capture_.names[lane.track];
        draw->AddText(ImVec2(o.x + 4, y + 2), IM_COL32(240, 200, 170, 255), laneName.c_str());
        draw->PushClipRect(ImVec2(o.x + labelW, y), ImVec2(o.x + labelW + width, y + laneH), true);
        for (size_t i = gpuFirst; i < gpuEnd; ++i) {
            const profiler::GpuZone& z = capture_.gpuZones[i];
            if (z.track != lane.track || z.end <= frame.start) continue;
            float x0 = xOf(z.start), x1 = std::max(xOf(z.end), x0 + 1.0f);
            if (x1 < o.x + labelW || x0 > o.x + labelW + width) continue;
            if (thresholdMs_ > 0 && static_cast<double>(z.duration()) / 1e6 < thresholdMs_) continue;
            const float zy = y + static_cast<float>(z.depth) * rowH;
            const std::string& name = capture_.names[z.name];
            ImU32 color = zoneColor(name);
            if (search_[0] && !zoneMatches(z.name)) color = (color & 0x00FFFFFFu) | 0x50000000u;
            draw->AddRectFilled(ImVec2(x0, zy), ImVec2(x1, zy + rowH - 2), color, ::me::editor::ui::rounding(::me::editor::ui::Shape::Grab));
            draw->AddRect(ImVec2(x0, zy), ImVec2(x1, zy + rowH - 2), IM_COL32(255, 170, 120, 90), ::me::editor::ui::rounding(::me::editor::ui::Shape::Grab));
            if (x1 - x0 > 30.0f) {
                std::string text = name + "  " + formatMs(static_cast<double>(z.duration()) / 1e6);
                draw->PushClipRect(ImVec2(std::max(x0, o.x + labelW), zy), ImVec2(x1, zy + rowH), true);
                draw->AddText(ImVec2(std::max(x0, o.x + labelW) + 3, zy + 1), IM_COL32(15, 15, 15, 255), text.c_str());
                draw->PopClipRect();
            }
            ImVec2 m = ImGui::GetMousePos();
            if (hovered && m.x >= x0 && m.x <= x1 && m.y >= zy && m.y < zy + rowH) hoveredGpu = &z;
        }
        draw->PopClipRect();
        y += laneH + 6.0f;
    }
    draw->PopClipRect();
    if (hoveredGpu) {
        // a label group belongs to the pass around it (the pass opens in the Frame Debugger)
        const profiler::GpuZone* pass = hoveredGpu;
        for (size_t i = static_cast<size_t>(hoveredGpu - capture_.gpuZones.data()); pass->depth > 0 && i-- > 0;)
            if (capture_.gpuZones[i].track == hoveredGpu->track && capture_.gpuZones[i].depth == 0 && capture_.gpuZones[i].end >= hoveredGpu->end)
                pass = &capture_.gpuZones[i];
        const double ms = static_cast<double>(hoveredGpu->duration()) / 1e6;
        std::string text = std::format("{}\n{} ({})\n{}", capture_.names[hoveredGpu->name], formatMs(ms), tr("GPU"), trf("Graph: {}", capture_.names[hoveredGpu->track]));
        if (pass != hoveredGpu) text += "\n" + trf("In the pass: {}", capture_.names[pass->name]);
        text += std::string("\n") + trf("Times: {}", capture_.gpuClock);
        text += std::string("\n") + tr("Click: open the pass in the Frame Debugger (captures a new frame)");
        ImGui::SetTooltip("%s", text.c_str());
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && ImGui::GetMouseDragDelta(ImGuiMouseButton_Left).x == 0.0f)
            openGpuPass(capture_.names[pass->track], capture_.names[pass->name]);
    }
    if (gpuLanes.empty() && !capture_.frames.empty() && live_ && capture_.gpuZones.empty())
        ::me::editor::ui::hint(tr("No GPU track: the graphics API reports no GPU times (timestamp queries)"));
    if (hoveredZone) {
        double ms = static_cast<double>(hoveredZone->duration()) / 1e6;
        std::string text = std::format("{}\n{}  ({:.1f} % {})", capture_.names[hoveredZone->name], formatMs(ms), 100.0 * ms / (frameNs / 1e6), tr("of the frame"));
        if (capture_.isWait(hoveredZone->name)) text += std::string("\n") + tr("waiting (GPU, vsync, a lock)");
        if (hoveredZone->arg < capture_.args.size()) {
            const profiler::ZoneArg& a = capture_.args[hoveredZone->arg];
            text += "\n" + (a.isText ? a.text : std::format("{}", a.value));
        }
        if (hoveredZone->alloc >= 0) text += std::string("\n") + trf("GC Alloc: {}", formatBytes(static_cast<double>(hoveredZone->alloc)));
        if (const profiler::ZoneSource* src = capture_.zoneSource(hoveredZone->name))
            text += std::format("\n{}:{}  ({})", pathToUtf8(pathFromUtf8(src->file).filename()), src->line, tr("Ctrl+click: open"));
        ImGui::SetTooltip("%s", text.c_str());
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::GetIO().KeyCtrl) openSource(hoveredZone->name);
    }
    ::me::editor::ui::hint(tr("Wheel: zoom   drag: move   double-click: whole frame"));
    ImGui::EndChild();
}

bool ProfilerEditor::zoneMatches(uint32_t name) const {
    if (!search_[0]) return true;
    std::string_view n = capture_.names[name], q = search_;
    auto it = std::search(n.begin(), n.end(), q.begin(), q.end(),
                          [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
    return it != n.end();
}

void ProfilerEditor::openSource(uint32_t name) {
    const profiler::ZoneSource* src = capture_.zoneSource(name);
    if (!src) return;
    const fs::path file = pathFromUtf8(src->file);
    std::error_code ec;
    if (!fs::exists(file, ec)) {
        ImGui::SetClipboardText((src->file + ":" + std::to_string(src->line)).c_str());
        logInfo("{}", trf("Profiler: {} is not on this computer; its path was copied", src->file));
        return;
    }
    // C# scripts: the editor's code editor; C++: the configured editor at the line
    if (file.extension() == ".cs") openInScriptEditor("", context_->project().root, file, static_cast<int>(src->line));
    else openInScriptEditor(cppEditor_, context_->engineDir(), file, static_cast<int>(src->line));
}

void ProfilerEditor::drawHierarchy(size_t firstFrame, size_t count) {
    std::vector<profiler::ZoneStats> stats = profiler::summarize(capture_, firstFrame, count);
    double frameMs = 0;
    for (size_t i = firstFrame; i < firstFrame + count && i < capture_.frames.size(); ++i) frameMs += capture_.frames[i].milliseconds();
    const double perFrame = 1.0 / static_cast<double>(std::max<size_t>(count, 1));
    frameMs *= perFrame;
    const float detailsH = selectedZone_ >= 0 ? 170.0f : 0.0f;
    if (!ImGui::BeginTable("zones", 8, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Sortable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                           ImVec2(0, ImGui::GetContentRegionAvail().y - detailsH)))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("Name"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(tr("Calls"), ImGuiTableColumnFlags_WidthFixed, 60);
    ImGui::TableSetupColumn(tr("Total"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending, 90);
    ImGui::TableSetupColumn(tr("Self"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 90);
    ImGui::TableSetupColumn(tr("GC Alloc"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 80);
    ImGui::TableSetupColumn(tr("Max"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 90);
    ImGui::TableSetupColumn(tr("% of frame"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 80);
    ImGui::TableSetupColumn(tr("Source"), ImGuiTableColumnFlags_WidthFixed, 160);
    ImGui::TableHeadersRow();
    if (ImGuiTableSortSpecs* sort = ImGui::TableGetSortSpecs(); sort && sort->SpecsCount > 0) {
        const ImGuiTableColumnSortSpecs& sp = sort->Specs[0];
        const bool asc = sp.SortDirection == ImGuiSortDirection_Ascending;
        std::sort(stats.begin(), stats.end(), [&](const profiler::ZoneStats& a, const profiler::ZoneStats& b) {
            auto key = [&](const profiler::ZoneStats& z) -> double {
                switch (sp.ColumnIndex) {
                    case 1: return z.calls;
                    case 3: return z.selfMs;
                    case 4: return static_cast<double>(z.allocBytes);
                    case 5: return z.maxMs;
                    default: return z.totalMs;
                }
            };
            if (sp.ColumnIndex == 0 || sp.ColumnIndex == 7) return asc ? capture_.names[a.name] < capture_.names[b.name] : capture_.names[a.name] > capture_.names[b.name];
            return asc ? key(a) < key(b) : key(a) > key(b);
        });
    }
    for (const profiler::ZoneStats& z : stats) {
        if (!zoneMatches(z.name) || z.totalMs * perFrame < thresholdMs_) continue;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::PushID(static_cast<int>(z.name));
        const bool wait = capture_.isWait(z.name);
        if (wait) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.65f, 0.65f, 0.75f, 1));
        if (ImGui::Selectable(capture_.names[z.name].c_str(), selectedZone_ == static_cast<int>(z.name), ImGuiSelectableFlags_SpanAllColumns))
            selectedZone_ = selectedZone_ == static_cast<int>(z.name) ? -1 : static_cast<int>(z.name);
        if (wait) {
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Waiting (GPU, vsync, a lock): time the thread did no work."));
        }
        ImGui::TableNextColumn();
        ImGui::Text("%.1f", z.calls * perFrame);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(formatMs(z.totalMs * perFrame).c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(formatMs(z.selfMs * perFrame).c_str());
        ImGui::TableNextColumn();
        if (z.allocBytes >= 0) ImGui::TextUnformatted(formatBytes(static_cast<double>(z.allocBytes) * perFrame).c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(formatMs(z.maxMs).c_str());
        ImGui::TableNextColumn();
        ImGui::Text("%.1f %%", frameMs > 0 ? 100.0 * z.totalMs * perFrame / frameMs : 0.0);
        ImGui::TableNextColumn();
        if (const profiler::ZoneSource* src = capture_.zoneSource(z.name)) {
            const std::string file = pathToUtf8(pathFromUtf8(src->file).filename()) + ":" + std::to_string(src->line);
            if (ImGui::SmallButton(file.c_str())) openSource(z.name);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", src->file.c_str(), src->function.c_str());
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
    if (selectedZone_ >= 0) drawZoneDetails(firstFrame, count);
}

// Who calls the selected zone and what it calls (by the nesting of zones on their threads).
void ProfilerEditor::drawZoneDetails(size_t firstFrame, size_t count) {
    if (selectedZone_ < 0 || selectedZone_ >= static_cast<int>(capture_.names.size())) return;
    const uint32_t name = static_cast<uint32_t>(selectedZone_);
    const double perFrame = 1.0 / static_cast<double>(std::max<size_t>(count, 1));
    auto list = [&](const char* id, const char* title, const std::vector<profiler::ZoneEdge>& edges) {
        ImGui::BeginChild(id, ImVec2(ImGui::GetContentRegionAvail().x * 0.5f - 4, 0), ImGuiChildFlags_Borders);
        ImGui::TextDisabled("%s", title);
        for (const profiler::ZoneEdge& e : edges) {
            const char* n = e.name == UINT32_MAX ? tr("(top level)") : capture_.names[e.name].c_str();
            ImGui::PushID(static_cast<int>(e.name));
            if (ImGui::Selectable(trf("{}  {}  ({:.1f} calls)", n, formatMs(e.ms * perFrame), e.calls * perFrame).c_str()) && e.name != UINT32_MAX)
                selectedZone_ = static_cast<int>(e.name);
            ImGui::PopID();
        }
        ImGui::EndChild();
    };
    ImGui::Text("%s", trf("{}: callers and callees", capture_.names[name]).c_str());
    list("callers", tr("Called from"), profiler::callers(capture_, firstFrame, count, name));
    ImGui::SameLine();
    list("callees", tr("Calls"), profiler::callees(capture_, firstFrame, count, name));
}

// The zones with the most time of their own first; under each, who called it (the path to it).
void ProfilerEditor::drawInverted(size_t firstFrame, size_t count) {
    std::vector<profiler::ZoneStats> stats = profiler::summarize(capture_, firstFrame, count);
    std::sort(stats.begin(), stats.end(), [](const auto& a, const auto& b) { return a.selfMs > b.selfMs; });
    const double perFrame = 1.0 / static_cast<double>(std::max<size_t>(count, 1));
    ImGui::TextDisabled("%s", tr("Zones by their own time (without the zones inside them); open one to see who calls it."));
    ImGui::BeginChild("inverted");
    std::function<void(uint32_t, int)> callersOf = [&](uint32_t n, int depth) {
        if (depth > 12) return;
        for (const profiler::ZoneEdge& e : profiler::callers(capture_, firstFrame, count, n)) {
            if (e.name == UINT32_MAX) continue;
            ImGui::PushID(static_cast<int>(e.name));
            const bool open = ImGui::TreeNodeEx("caller", ImGuiTreeNodeFlags_SpanAvailWidth, "%s  %s", capture_.names[e.name].c_str(),
                                                formatMs(e.ms * perFrame).c_str());
            if (open) {
                callersOf(e.name, depth + 1);
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
    };
    for (const profiler::ZoneStats& z : stats) {
        if (!zoneMatches(z.name) || z.selfMs * perFrame < thresholdMs_) continue;
        ImGui::PushID(static_cast<int>(z.name));
        const bool open = ImGui::TreeNodeEx("zone", ImGuiTreeNodeFlags_SpanAvailWidth, "%s   %s %s   (%s %s)", capture_.names[z.name].c_str(),
                                            formatMs(z.selfMs * perFrame).c_str(), tr("self"), formatMs(z.totalMs * perFrame).c_str(), tr("total"));
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) openSource(z.name);
        if (open) {
            callersOf(z.name, 0);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
}

// Two ranges of frames (of this capture, or this capture and a file) zone by zone.
void ProfilerEditor::drawCompare() {
    const int n = static_cast<int>(capture_.frames.size());
    if (compareA_[1] <= 0) {
        compareA_[0] = 0;
        compareA_[1] = std::max(1, n / 2);
        compareB_[0] = n / 2;
        compareB_[1] = std::max(1, n - n / 2);
    }
    ImGui::SetNextItemWidth(240);
    ImGui::DragInt2(tr("A: first frame, count"), compareA_, 1.0f, 0, std::max(n, 1));
    ImGui::Checkbox(tr("B from a file"), &compareWithFile_);
    ImGui::SameLine();
    if (compareWithFile_) {
        if (ImGui::Button(tr("Open B..."))) openFileDialog(false, false), pendingDialogKind_ = 3;
        ImGui::SameLine();
        ImGui::TextDisabled("%s", compareFileName_.empty() ? tr("(no file)") : compareFileName_.c_str());
    } else {
        ImGui::SetNextItemWidth(240);
        ImGui::DragInt2(tr("B: first frame, count"), compareB_, 1.0f, 0, std::max(n, 1));
    }
    const profiler::Capture& b = compareWithFile_ ? compareFile_ : capture_;
    if (b.frames.empty()) return;
    const std::vector<profiler::ZoneDiff> diffs =
        profiler::compare(capture_, static_cast<size_t>(std::max(compareA_[0], 0)), static_cast<size_t>(std::max(compareA_[1], 1)), b,
                          compareWithFile_ ? 0 : static_cast<size_t>(std::max(compareB_[0], 0)),
                          compareWithFile_ ? b.frames.size() : static_cast<size_t>(std::max(compareB_[1], 1)));
    if (!ImGui::BeginTable("compare", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("Name"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("A", ImGuiTableColumnFlags_WidthFixed, 90);
    ImGui::TableSetupColumn("B", ImGuiTableColumnFlags_WidthFixed, 90);
    ImGui::TableSetupColumn(tr("B - A"), ImGuiTableColumnFlags_WidthFixed, 90);
    ImGui::TableSetupColumn(tr("Self A / B"), ImGuiTableColumnFlags_WidthFixed, 150);
    ImGui::TableSetupColumn(tr("Calls A / B"), ImGuiTableColumnFlags_WidthFixed, 110);
    ImGui::TableHeadersRow();
    for (const profiler::ZoneDiff& d : diffs) {
        if (search_[0] && d.name.find(search_) == std::string::npos) continue;
        if (std::max(d.totalA, d.totalB) < thresholdMs_) continue;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(d.name.c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(formatMs(d.totalA).c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(formatMs(d.totalB).c_str());
        ImGui::TableNextColumn();
        const double delta = d.totalB - d.totalA;
        ImGui::TextColored(delta > 0.005 ? ImVec4(1, 0.5f, 0.4f, 1) : delta < -0.005 ? ImVec4(0.5f, 1, 0.5f, 1) : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s%s",
                           delta > 0 ? "+" : "", formatMs(delta).c_str());
        ImGui::TableNextColumn();
        ImGui::Text("%s / %s", formatMs(d.selfA).c_str(), formatMs(d.selfB).c_str());
        ImGui::TableNextColumn();
        ImGui::Text("%.1f / %.1f", d.callsA, d.callsB);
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
