#pragma once
// The window's swapchain while XeSS Frame Generation is on: Intel's, on a Direct3D 12 device of the same graphics card
// (me/render/Direct3DPresenter.h). Intel's library makes the new frames when a drawn one is presented, on the queue it
// was given, and presents both from a thread and a queue of its own.
#ifndef _WIN32
namespace me::render::xess {
class Presenter {};
}  // namespace me::render::xess
#else
#include "XefgLibrary.h"
#include "me/render/Direct3DPresenter.h"

namespace me::render::xess {

class Presenter final : public Direct3DPresenter {
public:
    /// The most new frames for a drawn one on this device's graphics card; `why` is set when it runs not at all.
    static uint32_t probe(VulkanContext& context, std::string& why);

    Presenter(FrameGenerator& owner, uint32_t maxFrames) : Direct3DPresenter(owner), maxFrames_(maxFrames) {}
    void marker(FrameMarker marker, uint64_t frame);

private:
    bool createSwapchain(HWND window, const DXGI_SWAP_CHAIN_DESC1& desc, const VkSwapchainCreateInfoKHR& info, std::string& why) override;
    void destroySwapchain() override;
    void describe(const TemporalFrame& frame) override;
    bool configure(uint32_t frames) override;
    bool beforePresent(const Slot& slot, bool generates) override;
    void presented() override;
    bool tag(const Slot& slot);

    FgContext* context_ = nullptr;
    xell_context_handle_t latency_ = nullptr;
    uint32_t maxFrames_ = 1;
    FgConstants constants_;
    FgSize region_;  // of depth and motion, the size the frame was drawn at
    FgResult reported_ = FgResult::Ok;  // why the last frame got no new one: logged once
    uint32_t presentId_ = 0;
    uint64_t sleptFor_ = UINT64_MAX;  // the frame xellSleep was called for: its markers may follow
};

}  // namespace me::render::xess
#endif
