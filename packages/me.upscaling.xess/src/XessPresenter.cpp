#include "XessPresenter.h"

#ifdef _WIN32
#include <algorithm>
#include <cstring>

#include "me/core/Log.h"
#include "me/render/TemporalFrame.h"
#include "me/render/VulkanContext.h"

namespace me::render::xess {
namespace {

constexpr uint32_t kLogWarnings = 2;

void message(const char* text, int32_t level, void*) {
    if (level > static_cast<int32_t>(kLogWarnings)) logError("XeSS Frame Generation: {}", text);
    else logWarn("XeSS Frame Generation: {}", text);
}

}  // namespace

uint32_t Presenter::probe(VulkanContext& context, std::string& why) {
    const ComPtr<ID3D12Device> device = Direct3DPresenter::probe(context, why);
    if (!device) return 1;
    const FgLibrary& lib = fgLibrary();
    FgContext* made = nullptr;
    const FgResult r = lib.xefgSwapChainD3D12CreateContext(device.Get(), &made);
    if (failed(r) || !made) {
        why = fgResultText(r);
        return 1;
    }
    FgProperties properties;
    const uint32_t most = failed(lib.xefgSwapChainGetProperties(made, &properties)) ? 1 : std::max(properties.maxFrames, 1u);
    lib.xefgSwapChainDestroy(made);
    return most;
}

// Xe Low Latency is a part of it that cannot be left out.
bool Presenter::createSwapchain(HWND window, const DXGI_SWAP_CHAIN_DESC1& desc, const VkSwapchainCreateInfoKHR&, std::string& why) {
    const FgLibrary& lib = fgLibrary(&why);
    if (!lib) return false;
    if (const xell_result_t low = lib.xellD3D12CreateContext(device_.Get(), &latency_); low != XELL_RESULT_SUCCESS || !latency_) {
        why = fgResultText(FgResult::LatencyReduction);
        latency_ = nullptr;
        return false;
    }
    xell_sleep_params_t sleep{};
    sleep.bLowLatencyMode = 1;
    lib.xellSetSleepMode(latency_, &sleep);
    FgResult fg = lib.xefgSwapChainD3D12CreateContext(device_.Get(), &context_);
    if (!failed(fg)) {
        lib.xefgSwapChainSetLoggingCallback(context_, kLogWarnings, &message, nullptr);
        fg = lib.xefgSwapChainSetLatencyReduction(context_, latency_);
    }
    if (!failed(fg)) {
        FgInit init;
        init.flags = kFgInvertedDepth;
        init.maxFrames = std::max(maxFrames_, 1u);
        fg = lib.xefgSwapChainD3D12InitFromSwapChainDesc(context_, window, &desc, nullptr, queue_.Get(), factory_.Get(), &init);
        if (!failed(fg)) fg = lib.xefgSwapChainD3D12GetSwapChainPtr(context_, IID_PPV_ARGS(swapchain_.GetAddressOf()));
    }
    if (failed(fg) || !swapchain_) {
        why = fgResultText(fg);
        return false;
    }
    return true;
}

// Intel's order: the swapchain, what makes its frames, the latency part.
void Presenter::destroySwapchain() {
    const FgLibrary& lib = fgLibrary();
    swapchain_.Reset();
    if (context_)
        if (const FgResult r = lib.xefgSwapChainDestroy(context_); failed(r)) logError("XeSS Frame Generation did not stop: {}", fgResultText(r));
    if (latency_) lib.xellDestroyContext(latency_);
    context_ = nullptr;
    latency_ = nullptr;
}

void Presenter::describe(const TemporalFrame& frame) {
    static_assert(sizeof(constants_.view) == sizeof(Mat4));
    std::memcpy(constants_.view, &frame.worldToView, sizeof(Mat4));  // (a column of ours is a row of theirs: the same bytes)
    std::memcpy(constants_.projection, &frame.projection, sizeof(Mat4));
    for (int column = 0; column < 4; ++column) constants_.projection[column * 4 + 1] *= -1.0f;  // Direct3D's picture is up side up
    constants_.jitterX = frame.jitterX;
    constants_.jitterY = frame.jitterY;
    // ours: now - before in uv; Intel's: the way back, in pixels
    constants_.motionScaleX = -static_cast<float>(frame.renderWidth);
    constants_.motionScaleY = -static_cast<float>(frame.renderHeight);
    constants_.reset = frame.reset ? 1 : 0;
    constants_.frameMs = std::clamp(frame.deltaTime * 1000.0f, 0.0f, 1000.0f);
    region_ = {frame.renderWidth, frame.renderHeight};
}

bool Presenter::configure(uint32_t frames) {
    const FgLibrary& lib = fgLibrary();
    FgResult r = FgResult::Ok;
    if (frames > 0) r = lib.xefgSwapChainSetNumInterpolatedFrames(context_, frames);
    if (!failed(r) && (frames > 0) != (frames_ > 0)) r = lib.xefgSwapChainSetEnabled(context_, frames > 0 ? 1 : 0);
    if (failed(r)) logError("XeSS Frame Generation: {} new frames: {}", frames, fgResultText(r));
    return !failed(r);
}

bool Presenter::beforePresent(const Slot& s, bool generates) {
    const FgLibrary& lib = fgLibrary();
    const bool ok = !generates || tag(s);
    lib.xefgSwapChainSetPresentId(context_, presentId_);
    return ok;
}

// What the new frames are made of.
bool Presenter::tag(const Slot& s) {
    const FgLibrary& lib = fgLibrary();
    const FgSize full{extent_.width, extent_.height};
    FgResource images[3];
    images[0] = {FgImage::Depth, FgLifetime::UntilNextPresent, {}, region_, s.depth.resource.Get(), D3D12_RESOURCE_STATE_COMMON};
    images[1] = {FgImage::Motion, FgLifetime::UntilNextPresent, {}, region_, s.motion.resource.Get(), D3D12_RESOURCE_STATE_COMMON};
    images[2] = {FgImage::Hudless, FgLifetime::UntilNextPresent, {}, full, s.hudless.resource.Get(), D3D12_RESOURCE_STATE_COMMON};
    FgResult fg = lib.xefgSwapChainTagFrameConstants(context_, presentId_, &constants_);
    for (const FgResource& image : images)
        if (!failed(fg)) fg = lib.xefgSwapChainD3D12TagFrameResource(context_, nullptr, presentId_, &image);
    if (failed(fg)) logError("XeSS Frame Generation stopped: {}", fgResultText(fg));
    return !failed(fg);
}

void Presenter::presented() {
    FgPresentStatus status;
    if (frames_ == 0 || failed(fgLibrary().xefgSwapChainGetLastPresentStatus(context_, &status)) || status.framesPresented == 0) return;
    FrameGeneration::instance().shown(status.framesPresented);
    if (failed(status.result) && status.result != reported_) logWarn("XeSS Frame Generation: no new frame: {}", fgResultText(status.result));
    reported_ = status.result;
}

void Presenter::marker(FrameMarker marker, uint64_t frame) {
    if (!latency_) return;
    const FgLibrary& lib = fgLibrary();
    const uint32_t id = static_cast<uint32_t>(frame);
    if (marker == FrameMarker::PresentStart) presentId_ = id;  // (Intel: the same number for both)
    if (marker == FrameMarker::FrameStart) {
        if (sleptFor_ != frame) lib.xellSleep(latency_, id);  // once a frame; a frame that was not drawn keeps its number
        sleptFor_ = frame;
        return;
    }
    if (sleptFor_ != frame) return;  // the swapchain was made in the middle of this frame
    xell_latency_marker_type_t type = XELL_MARKER_COUNT;
    switch (marker) {
        case FrameMarker::FrameStart: return;
        case FrameMarker::SimulationStart: type = XELL_SIMULATION_START; break;
        case FrameMarker::SimulationEnd: type = XELL_SIMULATION_END; break;
        case FrameMarker::RenderSubmitStart: type = XELL_RENDERSUBMIT_START; break;
        case FrameMarker::RenderSubmitEnd: type = XELL_RENDERSUBMIT_END; break;
        case FrameMarker::PresentStart: type = XELL_PRESENT_START; break;
        case FrameMarker::PresentEnd: type = XELL_PRESENT_END; break;
    }
    lib.xellAddMarkerData(latency_, id, type);
}

}  // namespace me::render::xess
#endif
