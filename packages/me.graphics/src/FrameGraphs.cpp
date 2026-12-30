#include "me/render/FrameGraphs.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <span>
#include <string>
#include <vector>

#include "me/core/FrameReport.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"
#include "me/render/FrameGeneration.h"
#include "me/render/GpuCosts.h"

namespace me::render {

namespace {

constexpr uint32_t kFrames = 256;                    // one bar each
constexpr uint32_t kGroup = perf::kHistory / kFrames;  // frames to a bar of the long graph
constexpr ImU32 kText = IM_COL32(239, 239, 239, 255), kDim = IM_COL32(170, 170, 170, 255);
constexpr ImU32 kBack = IM_COL32(18, 18, 18, 225), kGrid = IM_COL32(255, 255, 255, 60);
// neighbours in a stack differ for colour blind people too, on the dark ground
constexpr ImU32 kBlue = IM_COL32(51, 140, 237, 255), kOrange = IM_COL32(231, 102, 36, 255), kAqua = IM_COL32(0, 168, 136, 255);
constexpr ImU32 kYellow = IM_COL32(210, 142, 5, 255), kMagenta = IM_COL32(226, 77, 139, 255), kIdle = IM_COL32(92, 92, 92, 255);
constexpr ImU32 kWarn = IM_COL32(255, 200, 90, 255);
constexpr ImU32 kSlow = IM_COL32(236, 82, 82, 255);  // the slowest 1 %: under a mark as well

struct Part {
    const char* name;
    ImU32 color;
    float perf::FrameParts::*value;
};
constexpr Part kCpu[] = {{"game", kBlue, &perf::FrameParts::game},
                         {"draw", kOrange, &perf::FrameParts::draw},
                         {"wait: GPU", kAqua, &perf::FrameParts::waitGpu},
                         {"display", kYellow, &perf::FrameParts::waitDisplay},
                         {"limit", kMagenta, &perf::FrameParts::waitLimit}};
constexpr Part kGpu[] = {{"scene", kBlue, &perf::FrameParts::gpuScene}, {"UI", kOrange, &perf::FrameParts::gpuUi}, {"idle", kIdle, &perf::FrameParts::gpuIdle}};

// The top of a graph: its longest frame, which must stand out and not be cut off. Only one many times the usual (loading)
// would flatten all others: it gets a mark at the top. In steps, so that the graph does not breathe. (Sorts the values.)
float topOf(std::span<float> values) {
    if (values.empty()) return 10.0f;
    const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::nth_element(values.begin(), middle, values.end());
    const float usual = *middle, most = *std::max_element(middle, values.end());
    const float high = std::min(most, usual * 5.0f);
    for (float power = 1.0f; power < 10000.0f; power *= 10.0f)
        for (const float step : {2.0f, 3.0f, 4.0f, 6.0f, 8.0f, 12.0f, 16.0f})
            if (high <= step * power * 0.95f) return step * power;
    return high;
}

}  // namespace

void drawFrameGraphs(ImDrawList* d, ImVec2 corner, float size) {
    if (!d) return;
    ME_PROFILE_SCOPE("Frame time graphs");
    static perf::FrameParts frames[kFrames];
    const uint32_t n = perf::frameParts(frames);
    if (n < 2) return;
    // Every number of "now" is of the same second, here and in the client's corner, so that they fit together: the parts of
    // the CPU and of the GPU both make up the frame time, and that is 1000 / FPS. They change four times a second, to be read.
    static perf::FrameReport r;
    static perf::SlowFrames slow;
    static perf::Stats now;
    static std::string input;
    static double read = -1.0;
    if (const double time = ImGui::GetTime(); read < 0.0 || time < read || time - read > 0.25) {
        read = time;
        const uint32_t second = std::min(perf::framesIn(1.0), n);
        r = perf::frameReport({frames + (n - second), second});
        perf::stats(perf::Stat::Fps, second, now);
        static perf::FrameParts every[perf::kHistory];
        slow = perf::slowFrames({every, perf::frameParts(every)});
        static perf::MetricId delay = perf::kNoMetric;
        if (delay == perf::kNoMetric) delay = perf::find("Input to picture");
        perf::Stats d;  // (known only while the card is the limit)
        input = r.limit == perf::FrameLimit::Gpu && perf::stats(delay, second, d) && d.average > 0 ? std::format("; input to picture {:.0f} ms", d.average) : std::string();
    }
    const bool generating = FrameGeneration::instance().active() != nullptr;
    // the 1% low and the long graph are made from the same frames: whatever makes the low low is in the picture
    static float times[perf::kHistory];
    const uint32_t all = perf::history(perf::Stat::FrameTime, times);
    perf::Stats fps, time;
    perf::stats(perf::Stat::Fps, all, fps);
    perf::stats(perf::Stat::FrameTime, all, time);

    ImFont* font = ImGui::GetFont();
    const float fs = size > 0.0f ? size : ImGui::GetFontSize();
    const float line = std::ceil(fs * 1.3f), pad = std::ceil(fs * 0.6f), graph = std::ceil(fs * 5.0f), gap = std::ceil(fs * 0.5f);
    const float bar = std::max(1.0f, std::floor(fs / 7.0f)), width = bar * static_cast<float>(kFrames);
    const std::string camera = perf::cameraText(r);
    const float height = pad * 2 + line * (camera.empty() ? 7.0f : 8.0f) + graph * 4 + gap * 3;
    const ImVec2 origin(std::floor(corner.x), std::floor(corner.y - height));
    const float left = origin.x + pad, right = left + width;
    float y = origin.y + pad;
    // the ground comes under it at the end, as wide as the longest text
    static ImDrawListSplitter layers;
    layers.Split(d, 2);
    layers.SetCurrentChannel(d, 1);
    float edge = right;
    const auto text = [&](float x, float at, ImU32 color, const std::string& s) {
        d->AddText(font, fs, ImVec2(x, at), color, s.c_str());
        const float w = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, s.c_str()).x;
        edge = std::max(edge, x + w);
        return w;
    };
    const auto finish = [&](float bottom) {
        layers.SetCurrentChannel(d, 0);
        d->AddRectFilled(origin, ImVec2(edge + pad, bottom + pad), kBack, fs * 0.3f);
        layers.Merge(d);
    };

    text(left, y, kText, std::format("The last second: {:.0f} FPS, {:.1f} ms; neighbours differ: frames {:.1f} ms, presents {:.1f} ms", now.average, r.frameMs,
                                      r.unevenMs, r.presentUnevenMs));
    y += line;
    if (generating && r.limit == perf::FrameLimit::Neither) text(left, y, kText, "Limit: not known, the card also makes the generated frames");
    else text(left, y, kText, perf::frameLimitText(r) + input);
    y += line;
    if (!camera.empty()) {
        text(left, y, kWarn, camera);
        y += line;
    }

    // --- the long graph: every bar is the longest of a few frames, so none is left out; the slowest 1 % are red
    {
        static float sorted[perf::kHistory];
        std::copy(times, times + all, sorted);
        const uint32_t slowest = std::max(all / 100u, 1u);
        std::nth_element(sorted, sorted + (all - slowest), sorted + all);
        const float limit = sorted[all - slowest];
        text(left, y, kText, std::format("The last {:.0f} s: {:.0f} FPS, 1% low {:.0f} FPS, longest {:.1f} ms", time.average * static_cast<float>(all) * 1e-3f,
                                          fps.average, fps.low1, time.max));
        y += line;
        text(left, y, kDim, slow.partMs > 0.0f ? std::format("Red, the slowest 1%: {:.1f} ms longer, most of it {} (+{:.1f} ms)", slow.longerMs, slow.part, slow.partMs)
                                               : std::string("Red: the slowest 1%"));
        y += line;
        const float top = topOf({sorted, all}), bottom = y + graph, scale = graph / top;
        const uint64_t end = perf::frames(), first = end - all, lastGroup = (end - 1) / kGroup;  // (grouped by number: a bar keeps its frames)
        d->PushClipRect(ImVec2(left, y), ImVec2(right, bottom), true);
        for (uint32_t i = 0; i < all;) {
            const uint64_t group = (first + i) / kGroup;
            float longest = 0.0f;
            for (; i < all && (first + i) / kGroup == group; ++i) longest = std::max(longest, times[i]);
            const float x = right - bar * static_cast<float>(lastGroup - group + 1);
            const bool isSlow = longest >= limit;
            const float at = std::max(bottom - longest * scale, y);
            d->AddRectFilled(ImVec2(x, at), ImVec2(x + bar, bottom), isSlow ? kSlow : kBlue);
            if (longest > top) d->AddRectFilled(ImVec2(x, y), ImVec2(x + bar, y + std::max(2.0f, fs * 0.2f)), kText);
        }
        const auto rule = [&](float ms, const std::string& label) {
            const float at = std::max(std::floor(bottom - ms * scale), y + fs), w = font->CalcTextSizeA(fs * 0.8f, FLT_MAX, 0.0f, label.c_str()).x;
            d->AddLine(ImVec2(left, at), ImVec2(right, at), IM_COL32(255, 255, 255, 150));
            d->AddRectFilled(ImVec2(left, at - fs * 0.95f), ImVec2(left + w + 4, at - 1), kBack);
            d->AddText(font, fs * 0.8f, ImVec2(left + 2, at - fs * 0.95f), kText, label.c_str());
        };
        if (fps.low1 > 0.0f) rule(1000.0f / fps.low1, std::format("1% low: {:.1f} ms", 1000.0f / fps.low1));
        d->AddLine(ImVec2(left, bottom), ImVec2(right, bottom), kGrid);
        d->PopClipRect();
        y += graph + gap;
    }

    // --- the last of them, one bar each, in parts
    static float totals[kFrames];
    for (uint32_t i = 0; i < n; ++i) totals[i] = std::max(frames[i].frame(), frames[i].gpu() + frames[i].gpuIdle);
    const float top = topOf({totals, n});
    const auto barAt = [&](uint32_t i) { return right - bar * static_cast<float>(n - i); };

    // a title with the averages, which is the legend too
    const auto legend = [&](const char* title, std::span<const Part> parts) {
        float x = left + text(left, y, kText, title) + fs * 0.7f;
        for (const Part& p : parts) {
            d->AddRectFilled(ImVec2(x, y + fs * 0.3f), ImVec2(x + fs * 0.55f, y + fs * 0.85f), p.color, fs * 0.1f);
            x += fs * 0.8f;
            x += text(x, y, kDim, std::format("{} {:.1f}", p.color == kIdle && generating ? "new frames, idle" : p.name, r.average.*p.value)) + fs * 0.7f;
        }
        y += line;
    };
    const auto stack = [&](std::span<const Part> parts) {
        const float bottom = y + graph, scale = graph / top;
        d->PushClipRect(ImVec2(left, y), ImVec2(right, bottom), true);
        for (uint32_t i = 0; i < n; ++i) {
            const float x = barAt(i);
            float from = 0.0f;
            for (const Part& p : parts) {
                const float v = frames[i].*p.value;
                if (v <= 0.0f) continue;
                d->AddRectFilled(ImVec2(x, bottom - (from + v) * scale), ImVec2(x + bar, bottom - from * scale), p.color);
                from += v;
            }
            if (from > top) d->AddRectFilled(ImVec2(x, y), ImVec2(x + bar, y + std::max(2.0f, fs * 0.2f)), kText);  // longer than the graph is high
        }
        // the times of the usual frame rates
        float last = bottom;
        for (const float rate : {240.0f, 120.0f, 60.0f, 30.0f, 15.0f}) {
            const float at = bottom - 1000.0f / rate * scale;
            if (at < y || last - at < fs * 1.2f) continue;
            last = at;
            d->AddLine(ImVec2(left, at), ImVec2(right, at), kGrid);
            const std::string label = std::format("{:.0f} FPS", rate);
            const float w = font->CalcTextSizeA(fs * 0.8f, FLT_MAX, 0.0f, label.c_str()).x;
            d->AddRectFilled(ImVec2(left, at + 1), ImVec2(left + w + 4, at + 1 + fs * 0.85f), kBack);
            d->AddText(font, fs * 0.8f, ImVec2(left + 2, at + 1), kText, label.c_str());
        }
        d->AddLine(ImVec2(left, bottom), ImVec2(right, bottom), kGrid);
        d->PopClipRect();
        y += graph + gap;
    };

    legend("CPU, ms", kCpu);
    stack(kCpu);
    if (!r.gpuTimed) {
        text(left, y, kDim, "This graphics API does not tell the times of the graphics card");
        finish(y + fs);
        return;
    }
    legend("GPU, ms", kGpu);
    stack(kGpu);

    // the movement: up where the picture came later than the game moved on, down where it came earlier
    text(left, y, kText, std::format("Motion error, ms: {:.1f} on average, {:.1f} at most (0: even)", r.motionMs, r.motionMostMs));
    y += line;
    for (uint32_t i = 0; i < n; ++i) totals[i] = std::abs(frames[i].motionError);
    const float most = topOf({totals, n}), middle = std::floor(y + graph * 0.5f), scale = graph * 0.5f / most;
    d->PushClipRect(ImVec2(left, y), ImVec2(right, y + graph), true);
    for (uint32_t i = 0; i < n; ++i) {
        const float v = frames[i].motionError * scale, x = barAt(i);
        d->AddRectFilled(ImVec2(x, middle - std::max(v, 0.0f)), ImVec2(x + bar, middle - std::min(v, 0.0f)), kBlue);
    }
    d->AddLine(ImVec2(left, middle), ImVec2(right, middle), kGrid);
    d->AddText(font, fs * 0.8f, ImVec2(left + 2, y), kDim, std::format("+{:.0f}", most).c_str());
    d->AddText(font, fs * 0.8f, ImVec2(left + 2, y + graph - fs), kDim, std::format("-{:.0f}", most).c_str());
    d->PopClipRect();
    finish(y + graph);
}

namespace {

// What the names of the renderer's passes mean, where they do not say it themselves. The name stays beside it: the Frame
// Debugger, the Profiler and the metrics have the same one.
struct Meaning {
    std::string_view name, words;
};
constexpr Meaning kMeanings[] = {{"Cascade", "The sun"},
                                 {"Atlas tiles", "Lamps"},
                                 {"Skinning", "Animated characters"},
                                 {"GTAO", "Ambient occlusion"},
                                 {"SSR", "Reflections"},
                                 {"SSGI", "Indirect light"},
                                 {"TAA", "Anti-aliasing"},
                                 {"Opaque", "Surfaces and their light"},
                                 {"Uber Post", "Colors, vignette, grain"},
                                 {"Depth Range", "Range of the shadows"}};
std::string worded(const std::string& name) {
    for (const Meaning& m : kMeanings)
        if (m.name == name) return std::format("{} ({})", m.words, name);
    return name;
}

struct CostLine {
    std::string name;
    float average = 0, longest = 0;
    bool stage = false;
};

// Stages with their effects, then the frame's other pictures. An effect stays in the list a little below the time that
// brings it in, so that lines at the edge do not come and go.
std::vector<CostLine> costLines(const GpuCostReport& r, std::string_view view, const std::vector<CostLine>& before, size_t most) {
    constexpr float kShown = 0.04f, kKept = 0.02f;
    std::vector<CostLine> lines;
    std::vector<const GpuCost*> effects;
    const auto stageDone = [&](size_t stage) {  // one effect that is the whole stage says nothing new
        if (lines.size() == stage + 2 && effects.size() == 1) lines.pop_back();
        effects.clear();
    };
    size_t stage = 0;
    std::string open;
    // (a stage's effects are together even when a package's pass came between them)
    std::vector<const GpuCost*> order;
    for (const GpuCost& c : r.costs) {
        if (c.view != view || std::any_of(order.begin(), order.end(), [&](const GpuCost* o) { return o->stage == c.stage; })) continue;
        for (const GpuCost& same : r.costs)
            if (same.view == view && same.stage == c.stage) order.push_back(&same);
    }
    for (const GpuCost* c : order) {
        if (lines.empty() || c->stage != open) {
            if (!lines.empty()) stageDone(stage);
            open = c->stage;
            stage = lines.size();
            lines.push_back({c->stage, 0, c->stageLongest, true});
        }
        lines[stage].average += c->average;
        effects.push_back(c);
        std::string name = worded(c->effect);
        if (name == c->stage) name = "The rest";
        const bool was = std::any_of(before.begin(), before.end(), [&](const CostLine& l) { return !l.stage && l.name == name; });
        if (c->average >= (was ? kKept : kShown)) lines.push_back({std::move(name), c->average, c->longest, false});
    }
    if (!lines.empty()) stageDone(stage);
    std::vector<std::string_view> others;
    for (const GpuCost& c : r.costs) {
        if (c.view == view || std::find(others.begin(), others.end(), c.view) != others.end()) continue;
        others.push_back(c.view);
        CostLine line{c.view, 0, c.viewLongest, true};
        for (const GpuCost& same : r.costs)
            if (same.view == c.view) line.average += same.average;
        lines.push_back(std::move(line));
    }
    std::erase_if(lines, [](const CostLine& l) { return l.stage && l.average < 0.005f; });
    while (lines.size() > most) {  // the smallest effects first; their stage still counts them
        auto smallest = lines.end();
        for (auto it = lines.begin(); it != lines.end(); ++it)
            if (!it->stage && (smallest == lines.end() || it->average < smallest->average)) smallest = it;
        if (smallest == lines.end()) break;
        lines.erase(smallest);
    }
    return lines;
}

}  // namespace

void drawGpuCosts(ImDrawList* d, ImVec2 corner, float height, std::string_view view, float size) {
    if (!d) return;
    ME_PROFILE_SCOPE("GPU costs");
    gpuCosts().want();
    ImFont* font = ImGui::GetFont();
    const float fs = size > 0.0f ? size : ImGui::GetFontSize();
    const float line = std::ceil(fs * 1.25f), pad = std::ceil(fs * 0.6f);
    static GpuCostReport r;
    static std::vector<CostLine> lines;
    static double read = -1.0;
    if (const double time = ImGui::GetTime(); read < 0.0 || time < read || time - read > 0.25) {  // (as often as the graphs' numbers)
        read = time;
        r = gpuCosts().report(1.0);
        const float room = (height - pad * 2) / line - 5.0f;  // without the title and the sums
        lines = costLines(r, view, lines, static_cast<size_t>(std::max(room, 4.0f)));
    }
    const float width = std::ceil(fs * 31.0f), nameEnd = std::ceil(fs * 19.0f), barEnd = std::ceil(fs * 23.0f), first = std::ceil(fs * 26.5f);
    const uint32_t rows = r.frames == 0 ? 2 : static_cast<uint32_t>(lines.size()) + 5;
    const ImVec2 origin(std::floor(corner.x - width - pad * 2), std::floor(corner.y - pad * 2 - line * static_cast<float>(rows)));
    d->AddRectFilled(origin, corner, kBack, fs * 0.3f);
    const float left = origin.x + pad;
    float y = origin.y + pad;
    const auto text = [&](float x, ImU32 color, const std::string& s) { d->AddText(font, fs, ImVec2(left + x, y), color, s.c_str()); };
    const auto number = [&](float end, ImU32 color, float ms) {
        const std::string s = std::format("{:.2f}", ms);
        text(end - font->CalcTextSizeA(fs, FLT_MAX, 0.0f, s.c_str()).x, color, s);
    };
    text(0, kText, "Graphics card, ms per frame");
    if (r.frames == 0) {
        y += line;
        text(0, kDim, gpuCosts().wanted() ? "Measuring..." : "Nothing is drawn");
        return;
    }
    const auto right = [&](float end, const char* s) { text(end - font->CalcTextSizeA(fs, FLT_MAX, 0.0f, s).x, kDim, s); };
    right(first, "average");
    right(width, "longest");
    y += line;
    float most = 1e-3f;
    for (const CostLine& l : lines) most = std::max(most, l.average);
    const auto entry = [&](const std::string& name, float average, float longest, bool stage, ImU32 bar) {
        const float x = stage ? 0.0f : fs;
        d->PushClipRect(ImVec2(left, y), ImVec2(left + nameEnd, y + line), true);
        text(x, stage ? kText : kDim, name);
        d->PopClipRect();
        // (all in one scale, the dearest stage is full; effects thinner)
        const float w = (barEnd - nameEnd) * std::min(average / most, 1.0f), top = y + fs * (stage ? 0.25f : 0.4f), bottom = y + fs * (stage ? 0.9f : 0.75f);
        d->AddRectFilled(ImVec2(left + nameEnd, top), ImVec2(left + nameEnd + std::max(w, 1.0f), bottom), bar);
        number(first, stage ? kText : kDim, average);
        if (longest >= 0.0f) number(width, kDim, longest);
        y += line;
    };
    for (const CostLine& l : lines) entry(l.name, l.average, l.longest, l.stage, l.stage ? kBlue : kAqua);
    d->AddLine(ImVec2(left, y), ImVec2(left + width, y), kGrid);
    entry("Outside the passes: copies, UI in textures", r.rest, -1.0f, true, kIdle);
    entry("UI on the screen", r.ui, -1.0f, true, kOrange);
    text(0, kText, std::format("Together {:.2f} ms", r.whole()));
    y += line;
    text(0, kDim, std::format("{} {:.2f} ms", FrameGeneration::instance().active() ? "then generated frames and idle" : "then idle for", r.idle));
}

}  // namespace me::render
