#pragma once
// FSR Frame Generation presenting through Direct3D 12 (me/render/Direct3DPresenter.h): AMD's Direct3D 12 swapchain on the
// window. Its presents go to a queue with a high priority of its own, so the card takes them in the middle of the game's
// next frame. A Vulkan queue has no such priority, and the driver's present of Vulkan may wait until that frame is drawn:
// the two pictures then reach the display together (docs/design/upscaling.md).
#ifdef _WIN32
#include "me/render/Direct3DPresenter.h"
// (after windows.h)
#include "FsrLibrary.h"

namespace me::render::fsr {

class FsrPresenter final : public Direct3DPresenter {
public:
    /// Whether it runs on this device's graphics card; `why` is set when not.
    static bool usable(VulkanContext& context, std::string& why);

    explicit FsrPresenter(FrameGenerator& owner) : Direct3DPresenter(owner) {}
    void setHdrMetadata(const VkHdrMetadataEXT& metadata);

private:
    bool createSwapchain(HWND window, const DXGI_SWAP_CHAIN_DESC1& desc, const VkSwapchainCreateInfoKHR& info, std::string& why) override;
    void destroySwapchain() override;
    void describe(const TemporalFrame& frame) override;
    bool configure(uint32_t frames) override;
    bool record(ID3D12GraphicsCommandList* list, const Slot& slot) override;
    void presented() override;

    bool createGenerator();
    void destroyGenerator();
    bool set(bool on, ID3D12Resource* hudless);

    ffxContext swapchainContext_ = nullptr;  // AMD's swapchain
    ffxContext generator_ = nullptr;         // what makes the frames
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    ffxDispatchDescFrameGenerationPrepareV2 frame_{};  // but for the pictures and the command list
    uint32_t maxRenderWidth_ = 0, maxRenderHeight_ = 0;
    uint64_t frameId_ = 0;  // AMD's frame number: one more for every prepared frame
    UINT presents_ = 0;     // of AMD's swapchain, when last asked
    uint32_t transfer_ = FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;  // HDR: how AMD's shaders read the picture, and its peak
    float peak_ = 0.0f;
};

}  // namespace me::render::fsr
#endif
