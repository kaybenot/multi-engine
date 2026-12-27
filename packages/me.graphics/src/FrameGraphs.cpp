#include "me/render/FrameGraphs.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <span>
#include <string>

#include "me/core/FrameReport.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"

namespace me::render {

namespace {

constexpr uint32_t kFrames = 256;                    // one bar each
constexpr uint32_t kGroup = perf::kHistory / kFrames;  // frames to a bar of the long graph
constexpr ImU32 kText = IM_COL32(239, 239, 239, 255), kDim = IM_COL32(170, 170, 170, 255);
constexpr ImU32 kBack = IM_COL32(18, 18, 18, 225), kGrid = IM_COL32(255, 255, 255, 60);
// neighbours in a stack differ for colour blind people too, on the dark ground
constexpr ImU32 kBlue = IM_COL32(51, 140, 237, 255), kOrange = IM_COL32(231, 102, 36, 255), kAqua = IM_COL32(0, 168, 136, 255);
constexpr ImU32 kYellow = IM_COL32(210, 142, 5, 255), kMagenta = IM_COL32(226, 77, 139, 255), kIdle = IM_COL32(92, 92, 92, 255);
constexpr ImU32 kSlow = IM_COL32(236, 82, 82, 255);  // the slowest 1 %: under a mark as well

struct Part {
    const char* name;
    ImU32 color;
    float perf::FrameParts::*value;
};
constexpr Part kCpu[] = {{"game", kBlue, &perf::FrameParts::game},
                         {"drawing", kOrange, &perf::FrameParts::draw},
                         {"waits: GPU", kAqua, &perf::FrameParts::waitGpu},
                         {"display", kYellow, &perf::FrameParts::waitDisplay},
                         {"FPS limit", kMagenta, &perf::FrameParts::waitLimit}};
constexpr Part kGpu[] = {{"scene", kBlue, &perf::FrameParts::gpuScene}, {"UI", kOrange, &perf::FrameParts::gpuUi}, {"idle", kIdle, &perf::FrameParts::gpuIdle}};

// The top of a graph: its longest frame, which must stand out and not be cut off. Only one many times the usual (loading)
// would flatten all others: it gets a mark at the top. In steps, so that the graph does not breathe.
float topOf(std::span<const float> values) {
    float most = 0.0f, sum = 0.0f;
    for (const float v : values) {
        most = std::max(most, v);
        sum += v;
    }
    const float high = std::min(most, 6.0f * sum / static_cast<float>(std::max<size_t>(values.size(), 1)));
    for (const float top : {2.0f, 5.0f, 10.0f, 15.0f, 20.0f, 30.0f, 40.0f, 60.0f, 80.0f, 120.0f, 160.0f, 320.0f, 640.0f})
        if (high <= top * 0.95f) return top;
    return 1280.0f;
}

}  // namespace

void drawFrameGraphs(ImDrawList* d, ImVec2 corner, float size) {
    if (!d) return;
    ME_PROFILE_SCOPE("Frame time graphs");
    static perf::FrameParts frames[kFrames];
    const uint32_t n = perf::frameParts(frames);
    if (n < 2) return;
    const perf::FrameReport r = perf::frameReport({frames, n});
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
    const float height = pad * 2 + line * 6 + graph * 4 + gap * 3;
    const ImVec2 origin(std::floor(corner.x), std::floor(corner.y - height));
    const float left = origin.x + pad, right = left + width;
    float y = origin.y + pad;
    d->AddRectFilled(origin, ImVec2(right + pad, origin.y + height), kBack, fs * 0.3f);
    const auto text = [&](float x, float at, ImU32 color, const std::string& s) {
        d->AddText(font, fs, ImVec2(x, at), color, s.c_str());
        return font->CalcTextSizeA(fs, FLT_MAX, 0.0f, s.c_str()).x;
    };

    text(left, y, kText, std::format("{:.0f} FPS, 1% low {:.0f} FPS. From frame to frame the time changes by {:.1f} ms", fps.average, fps.low1, r.unevenMs));
    y += line;
    text(left, y, kText, perf::frameLimitText(r));
    y += line;

    // --- the long graph: every bar is the longest of a few frames, so none is left out; the slowest 1 % are red
    {
        static float sorted[perf::kHistory];
        std::copy(times, times + all, sorted);
        const uint32_t slowest = std::max(all / 100u, 1u);
        std::nth_element(sorted, sorted + (all - slowest), sorted + all);
        const float slow = sorted[all - slowest];
        text(left, y, kText, std::format("Frame time, the last {} frames: {:.1f} ms, longest {:.1f} ms; red: the slowest 1%, {:.1f} ms and more", all, time.average, time.max, slow));
        y += line;
        const float top = topOf({times, all}), bottom = y + graph, scale = graph / top;
        const uint64_t end = perf::frames(), first = end - all, lastGroup = (end - 1) / kGroup;  // (grouped by number: a bar keeps its frames)
        d->PushClipRect(ImVec2(left, y), ImVec2(right, bottom), true);
        for (uint32_t i = 0; i < all;) {
            const uint64_t group = (first + i) / kGroup;
            float longest = 0.0f;
            for (; i < all && (first + i) / kGroup == group; ++i) longest = std::max(longest, times[i]);
            const float x = right - bar * static_cast<float>(lastGroup - group + 1);
            const bool isSlow = longest >= slow;
            const float at = std::max(bottom - longest * scale, y);
            d->AddRectFilled(ImVec2(x, at), ImVec2(x + bar, bottom), isSlow ? kSlow : kBlue);
            if (longest > top) d->AddRectFilled(ImVec2(x, y), ImVec2(x + bar, y + std::max(2.0f, fs * 0.2f)), kText);
        }
        const auto rule = [&](float ms, const std::string& label) {
            const float at = std::floor(bottom - ms * scale), w = font->CalcTextSizeA(fs * 0.8f, FLT_MAX, 0.0f, label.c_str()).x;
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
            x += text(x, y, kDim, std::format("{} {:.1f}", p.name, r.average.*p.value)) + fs * 0.7f;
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
        return;
    }
    legend("GPU, ms", kGpu);
    stack(kGpu);

    // the movement: up where the picture came later than the game moved on, down where it came earlier
    text(left, y, kText, std::format("Motion error, ms: {:.1f} on average, {:.1f} at most (0: even movement)", r.motionMs, r.motionMostMs));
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
}

}  // namespace me::render
