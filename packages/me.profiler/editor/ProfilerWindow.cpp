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
#include "me/editor/Colors.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"
#include "me/editor/Platform.h"
#include "me/profiler/Recorder.h"
#include "me/rhi/Rhi.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

// Whether the editor's theme is light (dark text): colours are made to suit it.
bool lightTheme() {
    const ImVec4 text = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    return text.x + text.y + text.z < 1.5f;
}

ImU32 zoneColor(const std::string& name) {
    // a stable hue per name; saturation and brightness suit the theme (the zone's text stays readable)
    uint32_t h = 2166136261u;
    for (char c : name) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
    float hue = static_cast<float>(h % 360) / 360.0f;
    float r, g, b;
    if (lightTheme()) ImGui::ColorConvertHSVtoRGB(hue, 0.30f, 0.92f, r, g, b);
    else ImGui::ColorConvertHSVtoRGB(hue, 0.45f, 0.75f, r, g, b);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 1.0f));
}

// Text on a zone (zones are light in both themes): dark.
ImU32 zoneTextColor() { return ui::color(ui::Role::OnSignal); }

// A status colour (good / warning / bad) that reads in the theme.
ImU32 statusColor(int level) { return ui::color(level == 0 ? ui::Role::Good : level == 1 ? ui::Role::Warn : ui::Role::Bad); }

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
    if (!context_->nativeDialogsAllowed()) {  // the editor in the background: no native window
        context_->blockedAction(save ? "Profiler: the native 'save capture' file dialog (use the profiler's tools with a path)"
                                     : "Profiler: the native 'open capture' file dialog (use the profiler's tools with a path)");
        return;
    }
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
        ImGui::BeginDisabled(profiler::Recorder::instance().recording());
        if (ImGui::Button(tr("Record"), ImVec2(std::min(260.0f, ImGui::GetContentRegionAvail().x), ImGui::GetFrameHeight() * 2.0f))) startRecording();
        ImGui::EndDisabled();
        ImGui::Spacing();
        ImGui::TextWrapped("%s", tr("Press Record and use the editor or play the game: every frame is recorded with the time of each part of the engine (server ticks, clients, physics, C# systems, rendering) and counters (draw calls, entities, GPU time). Captures from game builds (F9 in the client, --profile on the server) open with File > Open."));
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%s", tr("Then: drag over the frame graph to choose the frames of the tables, click a zone of the timeline for its details, Functions for the call tree."));
        ImGui::PopTextWrapPos();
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
    if (ui::button(tr("Next slowest"))) {
        // the slowest frames, one after another
        std::vector<size_t> order(capture_.frames.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return capture_.frames[a].milliseconds() > capture_.frames[b].milliseconds(); });
        slowestCursor_ = order.empty() ? 0 : slowestCursor_ % static_cast<int>(std::min<size_t>(order.size(), 10));
        if (!order.empty()) selected_ = static_cast<int>(order[static_cast<size_t>(slowestCursor_++)]);
        followLatest_ = false;
        timelineZone_ = timelineGpu_ = -1;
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
    // the frames the tables sum: dragged out on the graph, else this many ending with the selected one
    const bool dragged = rangeFirst_ >= 0 && rangeLast_ >= rangeFirst_ && rangeLast_ < static_cast<int>(capture_.frames.size());
    if (dragged) {
        ImGui::TextDisabled("%s", trf("Tables: frames {} - {}", rangeFirst_ + 1, rangeLast_ + 1).c_str());
        ImGui::SameLine();
        if (ui::smallButton(tr("Clear range"))) rangeFirst_ = rangeLast_ = -1;
    } else {
        ImGui::SetNextItemWidth(70);
        ImGui::DragInt(tr("frames in tables"), &rangeFrames_, 0.2f, 1, std::max(1, std::min(1000, static_cast<int>(capture_.frames.size()))), "%d",
                       ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The tables show the average over this many frames, ending with the selected one. Drag over the frame graph to choose a range."));
    }
    // left / right: the previous / next frame (when no text field has the keyboard)
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) && selected_ > 0) --selected_, followLatest_ = false, timelineZone_ = timelineGpu_ = -1;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) && selected_ + 1 < static_cast<int>(capture_.frames.size()))
            ++selected_, followLatest_ = false, timelineZone_ = timelineGpu_ = -1;
    }

    size_t count = static_cast<size_t>(std::clamp(rangeFrames_, 1, selected_ + 1));
    size_t first = static_cast<size_t>(selected_) + 1 - count;
    if (dragged) {
        first = static_cast<size_t>(rangeFirst_);
        count = static_cast<size_t>(rangeLast_ - rangeFirst_ + 1);
    }
    if (ImGui::BeginTabBar("views")) {
        if (ImGui::BeginTabItem(tr("Timeline"))) {
            drawTimeline(frame);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Functions"))) {
            drawFunctions(first, count);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Compare"))) {
            drawCompare();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Modules"))) {
            if (ImGui::CollapsingHeader(tr("Counters of the selected frame"))) drawCounters(frame);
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
    // ---- recording: Record / Stop, Clear, how many frames are kept
    if (!recording) {
        ImGui::PushStyleColor(ImGuiCol_Button, statusColor(2));
        if (ui::button(tr("Record"))) startRecording();
        ImGui::PopStyleColor();
    } else {
        if (ui::button(tr("Stop"))) stopRecording();
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(statusColor(2)), "%s", tr("REC"));
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(recording);
    if (ui::button(tr("Clear"))) {
        rec.clear();
        capture_ = {};
        live_ = true;
        loadedFile_.clear();
        selected_ = -1;
        rangeFirst_ = rangeLast_ = -1;
        timelineZone_ = timelineGpu_ = -1;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80);
    if (ImGui::DragInt("##kept", &maxFrames_, 10.0f, 60, 100000, tr("%d frames"), ImGuiSliderFlags_AlwaysClamp)) {
        context_->packageSettings("me.profiler")["maxFrames"] = maxFrames_;
        context_->saveEditorSettings();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How many frames a recording keeps (the oldest go)."));
    // ---- File: open, save, export, remote
    ImGui::SameLine();
    if (ui::button(tr("File"))) ImGui::OpenPopup("file");
    bool openRemote = false;
    if (ImGui::BeginPopup("file")) {
        if (ImGui::MenuItem(tr("Open..."), nullptr, false, !recording)) openFileDialog(false, false);
        if (ImGui::MenuItem(tr("Save..."), nullptr, false, !recording && !capture_.frames.empty())) openFileDialog(true, false);
        if (ImGui::MenuItem(tr("Export for Perfetto..."), nullptr, false, !recording && !capture_.frames.empty())) openFileDialog(true, true);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Chrome trace format: open it in ui.perfetto.dev or chrome://tracing."));
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Remote..."), nullptr, false, !recording)) openRemote = true;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Record a running game client or dedicated server (started with --remote-profiler, or with Project Settings > Player > Remote profiler) and read its performance statistics"));
        ImGui::EndPopup();
    }
    if (openRemote) ImGui::OpenPopup("remote");
    if (ImGui::BeginPopup("remote")) {
        drawRemote();
        ImGui::EndPopup();
    }
    // ---- Options: C++ sampling, deep C# profiling, the C++ editor
    ImGui::SameLine();
    const fs::path deepProps = context_->project().root / "Library" / "DeepProfile.props";
    std::error_code deepEc;
    const bool deep = fs::exists(deepProps, deepEc);
    if (ui::button(tr("Options"))) ImGui::OpenPopup("options");
    if (ImGui::BeginPopup("options")) {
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
        bool deepOn = deep;
        if (ImGui::Checkbox(tr("Deep C# profiling"), &deepOn)) {
            if (deepOn) confirmDeep_ = true;  // asks first: it rebuilds the scripts
            else {
                fs::remove(deepProps, deepEc);
                context_->buildScripts();  // the scripts again, without the zones
            }
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Rebuilds the game's scripts with a profiler zone in every method (async methods and iterators excepted): the "
                                       "profiler shows all of the game's C# code without Profiler.Zone. Slows the scripts down a lot while recording; "
                                       "game builds never have it. Turn it off to build the scripts as usual."));
        char editor[96];
        std::snprintf(editor, sizeof editor, "%s", cppEditor_.c_str());
        ImGui::SetNextItemWidth(160);
        if (ImGui::InputText(tr("C++ editor"), editor, sizeof editor)) {
            cppEditor_ = editor;
            context_->packageSettings("me.profiler")["cppEditor"] = cppEditor_;
            context_->saveEditorSettings();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The command that opens C++ files at a line (code, cursor, ...): Ctrl+click on a zone."));
        ImGui::EndPopup();
    }
    if (confirmDeep_) {
        ImGui::OpenPopup("deep?");
        confirmDeep_ = false;
    }
    if (ImGui::BeginPopupModal("deep?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
        ImGui::TextUnformatted(tr("Deep C# profiling rebuilds the game's scripts with a zone in every method. The scripts get much slower while the profiler records (game builds never have it). Rebuild the scripts now?"));
        ImGui::PopTextWrapPos();
        if (ui::button(tr("Rebuild with deep profiling"))) {
            std::ofstream out(deepProps, std::ios::binary | std::ios::trunc);
            out << "<Project>\n  <!-- Written by the editor's Profiler: deep profiling of the scripts is on (never in game builds). -->\n"
                   "  <PropertyGroup>\n    <MultiEngineDeepProfile>true</MultiEngineDeepProfile>\n  </PropertyGroup>\n"
                   "  <Import Project=\"$(MultiEngineDir)/managed/DeepProfile.targets\" />\n</Project>\n";
            out.close();
            context_->buildScripts();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ui::button(tr("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (deep) {
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(statusColor(1)), "%s", tr("deep: C# slower"));
    }
    ImGui::SameLine();
    if (!live_) ImGui::TextDisabled("%s", trf("file: {}  ({}, {})", loadedFile_, capture_.source, capture_.created).c_str());
    else if (!capture_.frames.empty()) ImGui::TextDisabled("%s", trf("{} frames, {} zones", capture_.frames.size(), capture_.zones.size()).c_str());
}

void ProfilerEditor::drawFrameGraph() {
    // which value the bars show
    // (its colours cannot say which frames are long while they say what the time went on)
    const bool inParts = graphCounter_ == kFrameParts;
    const char* current = inParts ? tr("Frame time in parts") : graphCounter_ < 0 ? tr("Frame time") : capture_.names[static_cast<size_t>(graphCounter_)].c_str();
    ImGui::SetNextItemWidth(180);
    if (ImGui::BeginCombo("##graph", current)) {
        if (ImGui::Selectable(tr("Frame time"), graphCounter_ == -1)) graphCounter_ = -1;
        if (ImGui::Selectable(tr("Frame time in parts"), inParts)) graphCounter_ = kFrameParts;
        std::vector<int> counters;
        for (const auto& c : capture_.counters)
            if (std::find(counters.begin(), counters.end(), static_cast<int>(c.name)) == counters.end()) counters.push_back(static_cast<int>(c.name));
        for (int c : counters)
            if (ImGui::Selectable(capture_.names[static_cast<size_t>(c)].c_str(), graphCounter_ == c)) graphCounter_ = c;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", tr("click: a frame, drag: the frames of the tables"));
    const size_t n = capture_.frames.size();
    struct FramePart {
        const char* name;
        int counters[2] = {-1, -1};  // names in the capture
        int without = -1;            // a counter that is part of these and shown on its own
    };
    const auto named = [&](const char* name) { return capture_.findName(name); };
    const FramePart parts[] = {{tr("Game"), {named("CPU main thread"), -1}, named("CPU rendering")},
                               {tr("Drawing"), {named("CPU rendering"), -1}},
                               {tr("Waiting for the GPU"), {named("Wait: GPU"), -1}},
                               {tr("Waiting for the display"), {named("Wait: swapchain"), named("Wait: present")}},
                               {tr("Frame rate limit"), {named("Wait: frame limit"), -1}}};
    const auto counterOf = [&](size_t frame, int c) {
        return c >= 0 && frame < n ? capture_.counter(capture_.frames[frame], static_cast<uint32_t>(c), 0.0) : 0.0;
    };
    const auto partOf = [&](size_t frame, const FramePart& p) {
        return std::max(counterOf(frame, p.counters[0]) + counterOf(frame, p.counters[1]) - counterOf(frame, p.without), 0.0);
    };
    if (inParts)
        for (size_t k = 0; k < std::size(parts); ++k) {
            const float side = ImGui::GetFontSize() * 0.6f;
            ImGui::SameLine();
            // a name that no longer fits goes to the next line
            const float width = side + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(parts[k].name).x;
            if (ImGui::GetContentRegionAvail().x < width) ImGui::NewLine();
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const float down = (ImGui::GetFrameHeight() - side) * 0.5f;
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(at.x, at.y + down), ImVec2(at.x + side, at.y + down + side), ui::seriesColor(static_cast<int>(k)));
            ImGui::Dummy(ImVec2(side, 0));
            ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
            ImGui::TextUnformatted(parts[k].name);
        }
    std::vector<float> values(n);
    float maxValue = graphCounter_ < 0 ? 33.4f : 1.0f;
    double sum = 0;
    for (size_t i = 0; i < n; ++i) {
        const profiler::Frame& f = capture_.frames[i];
        values[i] = graphCounter_ < 0 ? static_cast<float>(f.milliseconds()) : static_cast<float>(capture_.counter(f, static_cast<uint32_t>(graphCounter_)));
        maxValue = std::max(maxValue, values[i]);
        sum += values[i];
    }
    const float average = n ? static_cast<float>(sum / static_cast<double>(n)) : 0.0f;
    const int gcName = capture_.findName("GC collections");
    const float height = 90.0f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    ImGui::InvisibleButton("graph", ImVec2(width, height));
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height), ImGui::GetColorU32(ImGuiCol_FrameBg));
    auto yOf = [&](float v) { return origin.y + height - (v / maxValue) * (height - 4.0f); };
    const ImU32 grid = ImGui::GetColorU32(ImGuiCol_Border);
    if (graphCounter_ < 0)
        for (float ms : {16.67f, 33.33f}) {
            float y = yOf(ms);
            draw->AddLine(ImVec2(origin.x, y), ImVec2(origin.x + width, y), grid);
            draw->AddText(ImVec2(origin.x + 2, y - 13), ImGui::GetColorU32(ImGuiCol_TextDisabled), ms < 20 ? "60 FPS" : "30 FPS");
        }
    const float barWidth = width / static_cast<float>(std::max<size_t>(n, 1));
    auto frameAt = [&](float x) { return static_cast<int>(std::clamp((x - origin.x) / barWidth, 0.0f, static_cast<float>(n ? n - 1 : 0))); };
    // the range the tables use
    const bool dragged = rangeFirst_ >= 0 && rangeLast_ >= rangeFirst_;
    int lo = dragged ? rangeFirst_ : std::max(0, selected_ + 1 - std::max(rangeFrames_, 1));
    int hi = dragged ? rangeLast_ : selected_;
    if (dragStart_ >= 0 && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        lo = std::min(dragStart_, frameAt(ImGui::GetMousePos().x));
        hi = std::max(dragStart_, frameAt(ImGui::GetMousePos().x));
    }
    if (hi >= lo && n) {
        const ImVec4 sel = ImGui::GetStyleColorVec4(ImGuiCol_TextSelectedBg);
        draw->AddRectFilled(ImVec2(origin.x + barWidth * static_cast<float>(lo), origin.y), ImVec2(origin.x + barWidth * static_cast<float>(hi + 1), origin.y + height),
                            ImGui::ColorConvertFloat4ToU32(sel));
    }
    for (size_t i = 0; i < n; ++i) {
        float x0 = origin.x + barWidth * static_cast<float>(i);
        float x1 = std::max(x0 + 1.0f, x0 + barWidth - (barWidth > 3 ? 1.0f : 0.0f));
        ImU32 color = ImGui::GetColorU32(ImGuiCol_PlotHistogram);
        if (graphCounter_ < 0) color = statusColor(values[i] > 33.4f ? 2 : values[i] > 16.7f ? 1 : 0);
        if (static_cast<int>(i) == selected_) color = ImGui::GetColorU32(ImGuiCol_Text);
        draw->AddRectFilled(ImVec2(x0, yOf(values[i])), ImVec2(x1, origin.y + height), color);
        if (inParts && static_cast<int>(i) != selected_) {  // over the bar: what the counters do not explain keeps its colour
            double from = 0.0;
            for (size_t k = 0; k < std::size(parts); ++k) {
                const double ms = std::min(partOf(i, parts[k]), std::max(static_cast<double>(values[i]) - from, 0.0));
                if (ms <= 0.0) continue;
                draw->AddRectFilled(ImVec2(x0, yOf(static_cast<float>(from + ms))), ImVec2(x1, yOf(static_cast<float>(from))), ui::seriesColor(static_cast<int>(k)));
                from += ms;
            }
        }
        // markers: a garbage collection (C#), a spike (twice the average)
        if (gcName >= 0 && capture_.counter(capture_.frames[i], static_cast<uint32_t>(gcName)) > 0)
            draw->AddTriangleFilled(ImVec2(x0, origin.y), ImVec2(x0 + 6, origin.y), ImVec2(x0 + 3, origin.y + 6), statusColor(1));
        if (graphCounter_ < 0 && n > 10 && values[i] > 2.0f * average && values[i] > average + 8.0f)
            draw->AddCircleFilled(ImVec2((x0 + x1) * 0.5f, std::max(origin.y + 4, yOf(values[i]) - 4)), 2.5f, statusColor(2));
    }
    if (ImGui::IsItemHovered() && n > 0) {
        const size_t i = static_cast<size_t>(frameAt(ImGui::GetMousePos().x));
        const profiler::Frame& f = capture_.frames[i];
        // the frame's breakdown: CPU main thread, GPU, waiting
        std::string tip = trf("Frame {}: {}", i + 1, graphCounter_ < 0 ? formatMs(values[i]) : std::format("{:.2f}", values[i]));
        auto counterMs = [&](const char* name) -> double {
            const int c = capture_.findName(name);
            return c >= 0 ? capture_.counter(f, static_cast<uint32_t>(c), -1.0) : -1.0;
        };
        if (const double cpu = counterMs("CPU main thread"); cpu >= 0) tip += "\n" + trf("CPU main thread: {}", formatMs(cpu));
        if (const double gpu = counterMs("GPU frame"); gpu > 0) tip += "\n" + trf("GPU: {}", formatMs(gpu));
        double wait = 0;
        for (const char* w : {"Wait: GPU", "Wait: swapchain", "Wait: present", "Wait: frame limit"})
            if (const double v = counterMs(w); v > 0) wait += v;
        if (wait > 0) tip += "\n" + trf("Waiting (GPU, swapchain, present): {}", formatMs(wait));
        // the whole of the GPU's frame: its times are known only after the frames in flight, and recorded then
        const size_t told = i + rhi::Device::kFramesInFlight;
        if (const double whole = counterOf(told, named("GPU whole frame")); whole > 0) {
            tip += "\n" + trf("GPU with the UI: {}, idle: {}", formatMs(whole), formatMs(counterOf(told, named("GPU idle"))));
            tip += "\n" + trf("Motion error: {:+.1f} ms", counterOf(told, named("Motion error")));
        }
        if (gcName >= 0 && capture_.counter(f, static_cast<uint32_t>(gcName)) > 0) tip += "\n" + std::string(tr("C# garbage collection in this frame"));
        if (graphCounter_ < 0 && n > 10 && values[i] > 2.0f * average && values[i] > average + 8.0f) tip += "\n" + std::string(tr("A spike (more than twice the average)"));
        ImGui::SetTooltip("%s", tip.c_str());
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) dragStart_ = static_cast<int>(i);
    }
    if (dragStart_ >= 0 && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        const int end = frameAt(ImGui::GetMousePos().x);
        if (end == dragStart_) {  // a click: that frame, the tables over the last frames again
            selected_ = end;
            rangeFirst_ = rangeLast_ = -1;
        } else {  // a drag: the tables over the range, the frame at its end
            rangeFirst_ = std::min(dragStart_, end);
            rangeLast_ = std::max(dragStart_, end);
            selected_ = rangeLast_;
        }
        followLatest_ = false;
        timelineZone_ = timelineGpu_ = -1;
        dragStart_ = -1;
    }
}

void ProfilerEditor::drawTimeline(const profiler::Frame& frame) {
    const double frameNs = static_cast<double>(std::max<uint64_t>(1, frame.end - frame.start));
    // lanes: threads with zones in this frame (empty threads are not shown), each as deep as its deepest
    // zone, or one row when collapsed (a click on its name)
    std::vector<int> depth(capture_.threads.size() + 1, -1);
    for (uint32_t i = 0; i < frame.zoneCount; ++i) {
        const profiler::Zone& z = capture_.zones[frame.firstZone + i];
        if (z.thread < depth.size()) depth[z.thread] = std::max(depth[z.thread], static_cast<int>(z.depth));
    }
    for (size_t t = 0; t < depth.size(); ++t)
        if (depth[t] >= 0 && collapsedThreads_.contains(static_cast<uint16_t>(t))) depth[t] = 0;
    const float rowH = ImGui::GetTextLineHeight() + 4.0f;
    const float labelW = 150.0f;
    float totalH = 0;
    for (int d : depth)
        if (d >= 0) totalH += (static_cast<float>(d) + 1.0f) * rowH + 6.0f;
    // the GPU: what it ran while this frame's CPU work went on (groups of passes, passes, labels inside
    // them, per graph label), on the CPU's clock; earlier frames' work usually, the GPU runs behind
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

    // the selected zone's details take the bottom of the view
    const bool details = (timelineZone_ >= 0 && static_cast<size_t>(timelineZone_) < capture_.zones.size()) ||
                         (timelineGpu_ >= 0 && static_cast<size_t>(timelineGpu_) < capture_.gpuZones.size());
    const float detailsH = details ? std::min(170.0f, ImGui::GetContentRegionAvail().y * 0.4f) : 0.0f;
    ImGui::BeginChild("timeline", ImVec2(0, details ? ImGui::GetContentRegionAvail().y - detailsH : 0.0f), ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar);
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const float width = std::max(100.0f, ImGui::GetContentRegionAvail().x - labelW);
    ImGui::InvisibleButton("area", ImVec2(labelW + width, totalH + 20));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* draw = ImGui::GetWindowDrawList();

    // zoom (wheel, around the mouse), pan (drag), double click on empty space: the whole frame
    const float visible = 1.0f / timelineZoom_;
    if (hovered && ImGui::GetIO().MouseWheel != 0) {
        float mouseT = timelineOffset_ + std::clamp((ImGui::GetMousePos().x - o.x - labelW) / width, 0.0f, 1.0f) * visible;
        timelineZoom_ = std::clamp(timelineZoom_ * (ImGui::GetIO().MouseWheel > 0 ? 1.25f : 0.8f), 1.0f, 2000.0f);
        float newVisible = 1.0f / timelineZoom_;
        timelineOffset_ = mouseT - (mouseT - timelineOffset_) * (newVisible / visible);
    }
    if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) timelineOffset_ -= ImGui::GetIO().MouseDelta.x / width / timelineZoom_;
    auto xOf = [&](uint64_t t) {
        double rel = (static_cast<double>(t) - static_cast<double>(frame.start)) / frameNs;
        return o.x + labelW + static_cast<float>((rel - timelineOffset_) * timelineZoom_) * width;
    };
    auto zoomTo = [&](uint64_t a, uint64_t b) {
        const double ra = (static_cast<double>(a) - static_cast<double>(frame.start)) / frameNs, rb = (static_cast<double>(b) - static_cast<double>(frame.start)) / frameNs;
        const double span = std::max(rb - ra, 1e-6);
        timelineZoom_ = std::clamp(static_cast<float>(0.9 / span), 1.0f, 2000.0f);
        timelineOffset_ = static_cast<float>(ra - (1.0 / timelineZoom_ - span) * 0.5);
    };

    // time ruler
    const float rulerY = o.y;
    const double visibleMs = frameNs / 1e6 / timelineZoom_;
    double step = std::pow(10.0, std::floor(std::log10(std::max(visibleMs, 1e-6) / 8.0)));
    if (visibleMs / step > 40) step *= 5;
    else if (visibleMs / step > 16) step *= 2;
    const double startMs = timelineOffset_ * frameNs / 1e6;
    const ImU32 gridColor = ImGui::GetColorU32(ImGuiCol_Border, 0.5f);
    for (double t = std::ceil(startMs / step) * step; t < startMs + visibleMs; t += step) {
        float x = o.x + labelW + static_cast<float>((t - startMs) / visibleMs) * width;
        draw->AddLine(ImVec2(x, rulerY), ImVec2(x, rulerY + totalH + 18), gridColor);
        draw->AddText(ImVec2(x + 2, rulerY), ImGui::GetColorU32(ImGuiCol_TextDisabled), formatMs(t).c_str());
    }

    float y = o.y + 18.0f;
    const profiler::Zone* hoveredZone = nullptr;
    const ImVec2 mouse = ImGui::GetMousePos();
    const ImU32 laneBg = ImGui::GetColorU32(ImGuiCol_TableHeaderBg), laneText = ImGui::GetColorU32(ImGuiCol_Text);
    const float rounding = ::me::editor::ui::rounding(::me::editor::ui::Shape::Grab);
    draw->PushClipRect(ImVec2(o.x, o.y), ImVec2(o.x + labelW + width, o.y + totalH + 20), true);
    for (size_t t = 0; t < depth.size(); ++t) {
        if (depth[t] < 0) continue;
        const bool collapsed = collapsedThreads_.contains(static_cast<uint16_t>(t));
        const float laneH = (static_cast<float>(depth[t]) + 1.0f) * rowH;
        draw->AddRectFilled(ImVec2(o.x, y), ImVec2(o.x + labelW - 4, y + laneH), laneBg);
        const std::string& threadName = t < capture_.threads.size() ? capture_.threads[t] : std::string("?");
        draw->AddText(ImVec2(o.x + 4, y + 2), laneText, ((collapsed ? "> " : "v ") + threadName).c_str());
        // a click on the name: the lane folds to one row (its outermost zones) and back
        if (hovered && mouse.x >= o.x && mouse.x < o.x + labelW - 4 && mouse.y >= y && mouse.y < y + laneH) {
            ImGui::SetTooltip("%s", collapsed ? tr("Click: show every level") : tr("Click: only the outermost zones"));
            if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && ImGui::GetMouseDragDelta(ImGuiMouseButton_Left).x == 0.0f) {
                if (collapsed) collapsedThreads_.erase(static_cast<uint16_t>(t));
                else collapsedThreads_.insert(static_cast<uint16_t>(t));
            }
        }
        draw->PushClipRect(ImVec2(o.x + labelW, y), ImVec2(o.x + labelW + width, y + laneH), true);
        for (uint32_t i = 0; i < frame.zoneCount; ++i) {
            const size_t zi = frame.firstZone + i;
            const profiler::Zone& z = capture_.zones[zi];
            if (z.thread != t || (collapsed && z.depth > 0)) continue;
            float x0 = xOf(z.start), x1 = std::max(xOf(z.end), x0 + 1.0f);
            if (x1 < o.x + labelW || x0 > o.x + labelW + width) continue;
            float zy = y + static_cast<float>(z.depth) * rowH;
            const std::string& name = capture_.names[z.name];
            if (thresholdMs_ > 0 && static_cast<double>(z.duration()) / 1e6 < thresholdMs_) continue;
            ImU32 color = capture_.isWait(z.name) ? ImGui::GetColorU32(ImGuiCol_FrameBgActive) : zoneColor(name);
            if (search_[0] && !zoneMatches(z.name)) color = (color & 0x00FFFFFFu) | 0x50000000u;  // dimmed: not what is searched
            draw->AddRectFilled(ImVec2(x0, zy), ImVec2(x1, zy + rowH - 2), color, rounding);
            if (search_[0] && zoneMatches(z.name)) draw->AddRect(ImVec2(x0, zy), ImVec2(x1, zy + rowH - 2), laneText, rounding);
            if (static_cast<int64_t>(zi) == timelineZone_) draw->AddRect(ImVec2(x0 - 1, zy - 1), ImVec2(x1 + 1, zy + rowH - 1), ImGui::GetColorU32(ImGuiCol_NavCursor), rounding, 2.5f);
            if (x1 - x0 > 30.0f) {
                std::string text = name + "  " + formatMs(static_cast<double>(z.duration()) / 1e6);
                draw->PushClipRect(ImVec2(std::max(x0, o.x + labelW), zy), ImVec2(x1, zy + rowH), true);
                draw->AddText(ImVec2(std::max(x0, o.x + labelW) + 3, zy + 1), zoneTextColor(), text.c_str());
                draw->PopClipRect();
            }
            if (hovered && mouse.x >= x0 && mouse.x <= x1 && mouse.y >= zy && mouse.y < zy + rowH) hoveredZone = &z;
        }
        draw->PopClipRect();
        y += laneH + 6.0f;
    }
    const profiler::GpuZone* hoveredGpu = nullptr;
    const ImU32 gpuText = statusColor(1);
    for (const GpuLane& lane : gpuLanes) {
        const float laneH = (static_cast<float>(lane.depth) + 1.0f) * rowH;
        draw->AddRectFilled(ImVec2(o.x, y), ImVec2(o.x + labelW - 4, y + laneH), laneBg);
        const std::string laneName = "GPU: " + capture_.names[lane.track];
        draw->AddText(ImVec2(o.x + 4, y + 2), gpuText, laneName.c_str());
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
            if (z.kind == 2) color = (color & 0x00FFFFFFu) | 0x90000000u;  // a group of passes: lighter, the passes stand out
            if (search_[0] && !zoneMatches(z.name)) color = (color & 0x00FFFFFFu) | 0x50000000u;
            draw->AddRectFilled(ImVec2(x0, zy), ImVec2(x1, zy + rowH - 2), color, rounding);
            draw->AddRect(ImVec2(x0, zy), ImVec2(x1, zy + rowH - 2), gpuText, rounding);
            if (static_cast<int64_t>(i) == timelineGpu_) draw->AddRect(ImVec2(x0 - 1, zy - 1), ImVec2(x1 + 1, zy + rowH - 1), ImGui::GetColorU32(ImGuiCol_NavCursor), rounding, 2.5f);
            if (x1 - x0 > 30.0f) {
                std::string text = name + "  " + formatMs(static_cast<double>(z.duration()) / 1e6);
                draw->PushClipRect(ImVec2(std::max(x0, o.x + labelW), zy), ImVec2(x1, zy + rowH), true);
                draw->AddText(ImVec2(std::max(x0, o.x + labelW) + 3, zy + 1), zoneTextColor(), text.c_str());
                draw->PopClipRect();
            }
            if (hovered && mouse.x >= x0 && mouse.x <= x1 && mouse.y >= zy && mouse.y < zy + rowH) hoveredGpu = &z;
        }
        draw->PopClipRect();
        y += laneH + 6.0f;
    }
    draw->PopClipRect();
    const bool clicked = ImGui::IsMouseReleased(ImGuiMouseButton_Left) && std::abs(ImGui::GetMouseDragDelta(ImGuiMouseButton_Left).x) < 2.0f;
    if (hoveredGpu) {
        const double ms = static_cast<double>(hoveredGpu->duration()) / 1e6;
        const char* kind = hoveredGpu->kind == 2 ? tr("group of passes") : hoveredGpu->kind == 1 ? tr("label inside a pass") : tr("pass");
        ImGui::SetTooltip("%s", std::format("{}\n{} ({}, {})\n{}", capture_.names[hoveredGpu->name], formatMs(ms), tr("GPU"), kind,
                                            trf("Graph: {}", capture_.names[hoveredGpu->track]))
                                    .c_str());
        if (clicked) {
            timelineGpu_ = hoveredGpu - capture_.gpuZones.data();
            timelineZone_ = -1;
        }
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) zoomTo(hoveredGpu->start, hoveredGpu->end);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            timelineGpu_ = hoveredGpu - capture_.gpuZones.data();
            timelineZone_ = -1;
            ImGui::OpenPopup("gpuMenu");
        }
    }
    if (hoveredZone) {
        double ms = static_cast<double>(hoveredZone->duration()) / 1e6;
        std::string text = std::format("{}\n{}  ({:.1f} % {})", capture_.names[hoveredZone->name], formatMs(ms), 100.0 * ms / (frameNs / 1e6), tr("of the frame"));
        if (capture_.isWait(hoveredZone->name)) text += std::string("\n") + tr("waiting (GPU, vsync, a lock)");
        text += std::string("\n") + tr("Click: details, double click: zoom to it, Ctrl+click: its source");
        ImGui::SetTooltip("%s", text.c_str());
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::GetIO().KeyCtrl) openSource(hoveredZone->name);
        else if (clicked) {
            timelineZone_ = hoveredZone - capture_.zones.data();
            timelineGpu_ = -1;
            selectedZone_ = static_cast<int>(hoveredZone->name);  // the same zone in Functions
        }
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) zoomTo(hoveredZone->start, hoveredZone->end);
    } else if (!hoveredGpu && hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        timelineZoom_ = 1.0f;
        timelineOffset_ = 0.0f;
    } else if (!hoveredGpu && hovered && clicked && mouse.x > o.x + labelW) {
        timelineZone_ = timelineGpu_ = -1;  // a click on empty space: no selection
    }
    timelineOffset_ = std::clamp(timelineOffset_, 0.0f, 1.0f - 1.0f / timelineZoom_);
    if (ImGui::BeginPopup("gpuMenu")) {
        if (timelineGpu_ >= 0 && static_cast<size_t>(timelineGpu_) < capture_.gpuZones.size()) {
            const profiler::GpuZone& z = capture_.gpuZones[static_cast<size_t>(timelineGpu_)];
            if (ImGui::MenuItem(tr("Open in the Frame Debugger (captures a new frame)"), nullptr, false, z.kind != 2))
                openGpuPass(capture_.names[z.track], capture_.names[z.name]);
        }
        ImGui::EndPopup();
    }
    if (gpuLanes.empty() && !capture_.frames.empty() && live_ && capture_.gpuZones.empty())
        ::me::editor::ui::hint(tr("No GPU track: the graphics API reports no GPU times (timestamp queries)"));
    ::me::editor::ui::hint(tr("Wheel: zoom   drag: move   click: details   double click: zoom to a zone / the whole frame   Left / Right: frames"));
    ImGui::EndChild();
    if (details) drawSelectionDetails(frame);
}

// The zone selected on the timeline: its time, share, argument, allocations, source, callers and callees.
void ProfilerEditor::drawSelectionDetails(const profiler::Frame& frame) {
    ImGui::BeginChild("details", ImVec2(0, 0), ImGuiChildFlags_Borders);
    const double frameMs = std::max(frame.milliseconds(), 1e-6);
    if (timelineGpu_ >= 0 && static_cast<size_t>(timelineGpu_) < capture_.gpuZones.size()) {
        const profiler::GpuZone& z = capture_.gpuZones[static_cast<size_t>(timelineGpu_)];
        // a label group belongs to the pass around it (the pass opens in the Frame Debugger)
        const profiler::GpuZone* pass = &z;
        for (size_t i = static_cast<size_t>(timelineGpu_); pass->kind == 1 && i-- > 0;)
            if (capture_.gpuZones[i].track == z.track && capture_.gpuZones[i].kind == 0 && capture_.gpuZones[i].end >= z.end) pass = &capture_.gpuZones[i];
        const double ms = static_cast<double>(z.duration()) / 1e6;
        ImGui::Text("%s", capture_.names[z.name].c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s", trf("GPU {}  ({:.1f} % of the frame)  {}", formatMs(ms), 100.0 * ms / frameMs, trf("Graph: {}", capture_.names[z.track])).c_str());
        if (pass != &z) ImGui::TextDisabled("%s", trf("In the pass: {}", capture_.names[pass->name]).c_str());
        ImGui::TextDisabled("%s", trf("Times: {}", capture_.gpuClock).c_str());
        if (z.kind != 2 && ui::button(tr("Open in the Frame Debugger (captures a new frame)"))) openGpuPass(capture_.names[pass->track], capture_.names[pass->name]);
        ImGui::EndChild();
        return;
    }
    if (timelineZone_ < 0 || static_cast<size_t>(timelineZone_) >= capture_.zones.size()) {
        ImGui::EndChild();
        return;
    }
    const profiler::Zone& z = capture_.zones[static_cast<size_t>(timelineZone_)];
    const double ms = static_cast<double>(z.duration()) / 1e6;
    ImGui::Text("%s", capture_.names[z.name].c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s", trf("{}  ({:.1f} % of the frame), thread {}", formatMs(ms), 100.0 * ms / frameMs,
                                  z.thread < capture_.threads.size() ? capture_.threads[z.thread] : std::string("?"))
                                  .c_str());
    if (capture_.isWait(z.name)) ImGui::TextDisabled("%s", tr("waiting (GPU, vsync, a lock)"));
    if (z.arg < capture_.args.size()) {
        const profiler::ZoneArg& a = capture_.args[z.arg];
        ImGui::TextUnformatted((a.isText ? a.text : std::format("{}", a.value)).c_str());
    }
    if (z.alloc >= 0) ImGui::TextUnformatted(trf("GC Alloc: {}", formatBytes(static_cast<double>(z.alloc))).c_str());
    if (const profiler::ZoneSource* src = capture_.zoneSource(z.name)) {
        if (ui::smallButton(std::format("{}:{}", pathToUtf8(pathFromUtf8(src->file).filename()), src->line).c_str())) openSource(z.name);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", src->file.c_str(), src->function.c_str());
    }
    // callers and callees in this frame
    const size_t index = static_cast<size_t>(selected_);
    const auto callers = profiler::callers(capture_, index, 1, z.name);
    const auto callees = profiler::callees(capture_, index, 1, z.name);
    auto list = [&](const char* title, const std::vector<profiler::ZoneEdge>& edges) {
        ImGui::TextDisabled("%s", title);
        ImGui::SameLine();
        for (size_t i = 0; i < edges.size() && i < 6; ++i) {
            const profiler::ZoneEdge& e = edges[i];
            ImGui::PushID(static_cast<int>(i) + (title == tr("Called from") ? 0 : 100));
            const char* n = e.name == UINT32_MAX ? tr("(top level)") : capture_.names[e.name].c_str();
            if (ui::smallButton(std::format("{} {}", n, formatMs(e.ms)).c_str()) && e.name != UINT32_MAX) selectedZone_ = static_cast<int>(e.name);
            ImGui::PopID();
            ImGui::SameLine();
        }
        ImGui::NewLine();
    };
    list(tr("Called from"), callers);
    list(tr("Calls"), callees);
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

// Functions: the zones as a call tree, a flat list or inverted (by own time, with their callers), or the
// C++ functions of the samples; the zone selected on the timeline is selected here too.
void ProfilerEditor::drawFunctions(size_t firstFrame, size_t count) {
    const char* modes[] = {tr("Tree"), tr("List"), tr("Inverted")};
    const char* sources[] = {tr("Zones"), tr("C++ samples")};
    ImGui::SetNextItemWidth(110);
    ImGui::Combo("##source", &functionsSource_, sources, 2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Zones: the engine's and the game's profiler zones. C++ samples: every C++ function the sampler saw (Options > C++ sampling)."));
    if (functionsSource_ == 1) {
        drawSamples(firstFrame, count);
        return;
    }
    ImGui::SameLine();
    for (int m = 0; m < 3; ++m) {
        if (m) ImGui::SameLine();
        ImGui::RadioButton(modes[m], &functionsMode_, m);
    }
    if (functionsMode_ == 0) {
        ImGui::SameLine();
        if (ui::smallButton(tr("Expand the most expensive path"))) expandHottest_ = true;
    }
    if (functionsMode_ == 0) drawCallTree(firstFrame, count);
    else if (functionsMode_ == 1) drawHierarchy(firstFrame, count);
    else drawInverted(firstFrame, count);
}

void ProfilerEditor::drawCallTree(size_t firstFrame, size_t count) {
    // the tree of the range, made again only when the range (or a live recording) changes
    if (callTreeFirst_ != firstFrame || callTreeCount_ != count || callTreeFrames_ != capture_.frames.size()) {
        callTree_ = profiler::callTree(capture_, firstFrame, count);
        callTreeFirst_ = firstFrame;
        callTreeCount_ = count;
        callTreeFrames_ = capture_.frames.size();
    }
    const std::vector<profiler::CallNode>& tree = callTree_;
    const double perFrame = 1.0 / static_cast<double>(std::max<size_t>(count, 1));
    double frameMs = 0;
    for (size_t i = firstFrame; i < firstFrame + count && i < capture_.frames.size(); ++i) frameMs += capture_.frames[i].milliseconds();
    frameMs *= perFrame;
    // the most expensive path from each thread: opened on request
    std::set<uint32_t> hottest;
    if (expandHottest_) {
        for (uint32_t r = 0; r < tree.size(); ++r) {
            if (tree[r].name != UINT32_MAX) continue;
            for (uint32_t n = r; n < tree.size();) {
                hottest.insert(n);
                uint32_t best = UINT32_MAX;
                for (uint32_t c : tree[n].children)
                    if (best == UINT32_MAX || tree[c].totalMs > tree[best].totalMs) best = c;
                n = best;
            }
        }
    }
    const float detailsH = selectedZone_ >= 0 ? 170.0f : 0.0f;
    if (!ImGui::BeginTable("calltree", 8,
                           ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersV | ImGuiTableFlags_Sortable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                           ImVec2(0, ImGui::GetContentRegionAvail().y - detailsH)))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("Name"), ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoHide);
    ImGui::TableSetupColumn(tr("Calls"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 60);
    ImGui::TableSetupColumn(tr("Total"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending, 90);
    ImGui::TableSetupColumn(tr("Self"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 90);
    ImGui::TableSetupColumn(tr("GC Alloc"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 80);
    ImGui::TableSetupColumn(tr("Max"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 90);
    ImGui::TableSetupColumn(tr("% of frame"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 110);
    ImGui::TableSetupColumn(tr("Source"), ImGuiTableColumnFlags_WidthFixed, 160);
    ImGui::TableHeadersRow();
    int sortColumn = 2;
    bool ascending = false;
    if (ImGuiTableSortSpecs* sort = ImGui::TableGetSortSpecs(); sort && sort->SpecsCount > 0) {
        sortColumn = sort->Specs[0].ColumnIndex;
        ascending = sort->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
    }
    auto key = [&](const profiler::CallNode& n) -> double {
        switch (sortColumn) {
            case 1: return n.calls;
            case 3: return n.selfMs;
            case 4: return static_cast<double>(n.allocBytes);
            case 5: return n.maxMs;
            default: return n.totalMs;
        }
    };
    // children sorted within their parent; a node is shown when it (or something inside it) passes the
    // search and the threshold
    std::vector<uint8_t> shown(tree.size(), 0);
    for (size_t i = tree.size(); i-- > 0;) {
        const profiler::CallNode& n = tree[i];
        bool ok = n.name == UINT32_MAX || (zoneMatches(n.name) && n.totalMs * perFrame >= thresholdMs_);
        for (uint32_t c : n.children) ok |= shown[c] != 0;
        shown[i] = ok;
    }
    auto row = [&](auto& self, uint32_t index) -> void {
        const profiler::CallNode& n = tree[index];
        if (!shown[index]) return;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::PushID(static_cast<int>(index));
        std::vector<uint32_t> children(n.children.begin(), n.children.end());
        std::sort(children.begin(), children.end(), [&](uint32_t a, uint32_t b) {
            if (sortColumn == 0 || sortColumn == 7) {
                const std::string& na = capture_.names[tree[a].name];
                const std::string& nb = capture_.names[tree[b].name];
                return ascending ? na < nb : na > nb;
            }
            return ascending ? key(tree[a]) < key(tree[b]) : key(tree[a]) > key(tree[b]);
        });
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick;
        if (children.empty()) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
        if (n.name != UINT32_MAX && static_cast<int>(n.name) == selectedZone_) flags |= ImGuiTreeNodeFlags_Selected;
        if (n.name == UINT32_MAX) flags |= ImGuiTreeNodeFlags_DefaultOpen;
        if (expandHottest_ && hottest.contains(index)) ImGui::SetNextItemOpen(true);
        const bool wait = n.name != UINT32_MAX && capture_.isWait(n.name);
        if (wait) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        const std::string label = n.name == UINT32_MAX ? (n.thread < capture_.threads.size() ? capture_.threads[n.thread] : std::string("?")) : capture_.names[n.name];
        const bool open = ImGui::TreeNodeEx("node", flags, "%s", label.c_str());
        if (wait) ImGui::PopStyleColor();
        if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen() && n.name != UINT32_MAX) selectedZone_ = static_cast<int>(n.name);
        if (wait && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Waiting (GPU, vsync, a lock): time the thread did no work."));
        ImGui::TableNextColumn();
        if (n.name != UINT32_MAX) ImGui::Text("%.1f", n.calls * perFrame);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(formatMs(n.totalMs * perFrame).c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(formatMs(n.selfMs * perFrame).c_str());
        ImGui::TableNextColumn();
        if (n.allocBytes >= 0) ImGui::TextUnformatted(formatBytes(static_cast<double>(n.allocBytes) * perFrame).c_str());
        ImGui::TableNextColumn();
        if (n.name != UINT32_MAX) ImGui::TextUnformatted(formatMs(n.maxMs).c_str());
        ImGui::TableNextColumn();
        // the share of the frame, as a bar and a number
        const double share = frameMs > 0 ? n.totalMs * perFrame / frameMs : 0.0;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = ImGui::GetTextLineHeight();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(p.x, p.y + h * 0.25f), ImVec2(p.x + 40.0f, p.y + h * 0.75f), ImGui::GetColorU32(ImGuiCol_FrameBg));
        dl->AddRectFilled(ImVec2(p.x, p.y + h * 0.25f), ImVec2(p.x + 40.0f * static_cast<float>(std::clamp(share, 0.0, 1.0)), p.y + h * 0.75f),
                          ImGui::GetColorU32(ImGuiCol_PlotHistogram));
        ImGui::Dummy(ImVec2(44.0f, h));
        ImGui::SameLine();
        ImGui::Text("%.1f %%", share * 100.0);
        ImGui::TableNextColumn();
        if (n.name != UINT32_MAX)
            if (const profiler::ZoneSource* src = capture_.zoneSource(n.name)) {
                const std::string file = pathToUtf8(pathFromUtf8(src->file).filename()) + ":" + std::to_string(src->line);
                if (ui::smallButton(file.c_str())) openSource(n.name);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", src->file.c_str(), src->function.c_str());
            }
        if (open && !children.empty()) {
            for (uint32_t c : children) self(self, c);
            ImGui::TreePop();
        }
        ImGui::PopID();
    };
    for (uint32_t r = 0; r < tree.size(); ++r)
        if (tree[r].name == UINT32_MAX) row(row, r);
    ImGui::EndTable();
    expandHottest_ = false;
    if (tree.empty()) ImGui::TextDisabled("%s", tr("No zones in these frames."));
    if (selectedZone_ >= 0) drawZoneDetails(firstFrame, count);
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
        if (wait) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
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
            if (ui::smallButton(file.c_str())) openSource(z.name);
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
        if (ui::button(tr("Open B..."))) openFileDialog(false, false), pendingDialogKind_ = 3;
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
        ImGui::TextColored(delta > 0.005 ? ImGui::ColorConvertU32ToFloat4(statusColor(2)) : delta < -0.005 ? ImGui::ColorConvertU32ToFloat4(statusColor(0)) : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s%s",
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
