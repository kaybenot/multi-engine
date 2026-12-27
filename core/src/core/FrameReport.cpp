#include "me/core/FrameReport.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "me/core/Performance.h"

namespace me::perf {

namespace {
constexpr uint64_t kLate = 3;  // frames until the GPU's times are there: two in flight and the one that reads them
}

uint32_t frameParts(std::span<FrameParts> out) {
    const uint64_t all = frames();
    if (all <= kLate) return 0;
    const uint64_t end = all - kLate;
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
    }
    return n;
}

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

}  // namespace me::perf
