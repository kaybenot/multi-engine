#include "me/core/FrameReport.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <tuple>
#include <vector>

#include "me/core/Performance.h"

namespace me::perf {

namespace {
constexpr uint64_t kLate = 3;  // frames until the GPU's times are there: two in flight and the one that reads them
}

uint64_t gpuTimedFrames() {
    const uint64_t all = frames();
    return all > kLate ? all - kLate : 0;
}

uint32_t frameParts(std::span<FrameParts> out) {
    static MetricId turn = kNoMetric, move = kNoMetric;  // (ClientFrame's: there once it drew a picture)
    if (turn == kNoMetric) turn = find("Camera turn (degrees)");
    if (move == kNoMetric) move = find("Camera move (m)");
    const uint64_t end = gpuTimedFrames();
    if (end == 0) return 0;
    const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>({out.size(), end, kHistory - kLate}));
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t f = end - n + i;
        FrameParts& p = out[i];
        p.draw = valueAt(Stat::CpuRender, f);
        p.game = std::max(valueAt(Stat::CpuMain, f) - p.draw, 0.0f);
        p.waitGpu = valueAt(Stat::WaitGpu, f);
        p.waitDisplay = valueAt(Stat::WaitSwapchain, f) + valueAt(Stat::WaitPresent, f);
        p.waitLimit = valueAt(Stat::WaitFrameLimit, f);
        p.gpuUi = valueAt(Stat::GpuUi, f);
        p.gpuScene = std::max(valueAt(Stat::GpuTotal, f) - p.gpuUi, 0.0f);
        p.gpuIdle = valueAt(Stat::GpuIdle, f);
        p.motionError = valueAt(Stat::MotionError, f);
        p.present = valueAt(Stat::PresentInterval, f);
        p.turn = valueAt(turn, f);
        p.move = valueAt(move, f);
    }
    return n;
}

namespace {
bool cameraMoved(const FrameParts& p) { return p.turn > 1e-3f || p.move > 1e-4f; }

// Frames without any movement of the camera that have one shortly before and shortly after them.
void countStill(std::span<const FrameParts> frames, FrameReport& r) {
    constexpr size_t kNear = 3;
    for (size_t i = 0; i < frames.size(); ++i) {
        if (cameraMoved(frames[i])) {
            ++r.moving;
            continue;
        }
        bool before = false, after = false;
        for (size_t k = 1; k <= kNear; ++k) {
            before |= i >= k && cameraMoved(frames[i - k]);
            after |= i + k < frames.size() && cameraMoved(frames[i + k]);
        }
        if (before && after) ++r.still;
    }
}
}  // namespace

FrameReport frameReport(std::span<const FrameParts> frames) {
    FrameReport r;
    r.frames = static_cast<uint32_t>(frames.size());
    if (frames.empty()) return r;
    FrameParts& a = r.average;
    for (size_t i = 0; i < frames.size(); ++i) {
        const FrameParts& p = frames[i];
        a.game += p.game;
        a.draw += p.draw;
        a.waitGpu += p.waitGpu;
        a.waitDisplay += p.waitDisplay;
        a.waitLimit += p.waitLimit;
        a.gpuScene += p.gpuScene;
        a.gpuUi += p.gpuUi;
        a.gpuIdle += p.gpuIdle;
        a.present += p.present;
        r.longestMs = std::max(r.longestMs, p.frame());
        if (i > 0) {
            r.unevenMs += std::abs(p.frame() - frames[i - 1].frame());
            r.presentUnevenMs += std::abs(p.present - frames[i - 1].present);
        }
        r.motionMs += std::abs(p.motionError);
        r.motionMostMs = std::max(r.motionMostMs, std::abs(p.motionError));
    }
    const float n = static_cast<float>(frames.size());
    for (float* v : {&a.game, &a.draw, &a.waitGpu, &a.waitDisplay, &a.waitLimit, &a.gpuScene, &a.gpuUi, &a.gpuIdle, &a.present, &r.motionMs}) *v /= n;
    if (frames.size() > 1) {
        r.unevenMs /= n - 1.0f;
        r.presentUnevenMs /= n - 1.0f;
    }
    countStill(frames, r);
    r.frameMs = a.frame();
    r.gpuTimed = a.gpu() > 0.0f;
    if (r.frameMs <= 0.0f) return r;
    // A twentieth of the frame is what waits and clocks differ by anyway.
    const float some = r.frameMs * 0.05f;
    if (a.waitLimit > some) r.limit = FrameLimit::FrameRate;
    else if (a.cpu() > r.frameMs * 0.9f) r.limit = FrameLimit::Cpu;
    else if (r.gpuTimed && a.gpu() > r.frameMs * 0.9f) r.limit = FrameLimit::Gpu;
    else if (a.waitDisplay > some && a.waitDisplay >= a.waitGpu) r.limit = FrameLimit::Display;
    else if (r.gpuTimed) r.limit = FrameLimit::Neither;
    else if (a.waitGpu > some) r.limit = FrameLimit::Gpu;
    return r;
}

std::string frameLimitText(const FrameReport& r) {
    const FrameParts& a = r.average;
    switch (r.limit) {
        case FrameLimit::Gpu:
            return r.gpuTimed ? std::format("Limit: the graphics card, busy {:.1f} of {:.1f} ms", a.gpu(), r.frameMs) : "Limit: the graphics card";
        case FrameLimit::Cpu: return std::format("Limit: the processor, busy {:.1f} of {:.1f} ms", a.cpu(), r.frameMs);
        case FrameLimit::Display: return std::format("Limit: the display, waited for {:.1f} ms (V-Sync, presenting)", a.waitDisplay);
        case FrameLimit::FrameRate: return "Limit: the frame rate limit";
        case FrameLimit::Neither:
            return std::format("Lost time: the card is idle for {:.1f} ms while the game waits {:.1f} ms", a.gpuIdle, a.waits());
        case FrameLimit::Unknown: break;
    }
    return {};
}

std::string cameraText(const FrameReport& r) {
    // a hand that rests for a frame is no fault: only when it is every fifth frame of the movement or more
    const uint32_t movement = r.moving + r.still;
    if (movement < 20 || r.still * 5 < movement) return {};
    return std::format("The camera stood still in {} of {} frames of its movement: it moves less often than the game draws", r.still, movement);
}

SlowFrames slowFrames(std::span<const FrameParts> frames) {
    SlowFrames r;
    if (frames.empty()) return r;
    r.frames = std::max<uint32_t>(static_cast<uint32_t>(frames.size() / 100), 1);
    static std::vector<const FrameParts*> order;
    order.clear();
    for (const FrameParts& p : frames) order.push_back(&p);
    std::nth_element(order.begin(), order.begin() + (r.frames - 1), order.end(), [](const FrameParts* a, const FrameParts* b) { return a->frame() > b->frame(); });
    struct Part {
        const char* name;
        float FrameParts::*value;
    };
    constexpr Part kParts[] = {{"the game", &FrameParts::game},
                               {"drawing", &FrameParts::draw},
                               {"waiting for the graphics card", &FrameParts::waitGpu},
                               {"waiting for the display", &FrameParts::waitDisplay},
                               {"the frame rate limit", &FrameParts::waitLimit}};
    const auto longer = [&](auto value) {  // the slow ones' average less everyone's
        double slow = 0, all = 0;
        for (uint32_t i = 0; i < r.frames; ++i) slow += value(*order[i]);
        for (const FrameParts& p : frames) all += value(p);
        return std::pair{static_cast<float>(slow / r.frames), static_cast<float>(slow / r.frames - all / static_cast<double>(frames.size()))};
    };
    std::tie(r.ms, r.longerMs) = longer([](const FrameParts& p) { return p.frame(); });
    for (const Part& part : kParts)
        if (const float ms = longer([&](const FrameParts& p) { return p.*part.value; }).second; ms > r.partMs) r.part = part.name, r.partMs = ms;
    return r;
}

}  // namespace me::perf
