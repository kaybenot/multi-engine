#pragma once
// NVIDIA DLSS Frame Generation (one new frame between two drawn ones, up to five on newer cards) with Reflex, which it
// needs. Streamline hooks the swapchain functions itself: the frame generation is loaded before the swapchain is made.
#include "Streamline.h"
#include "me/render/VulkanAddon.h"

namespace me::render::dlss {

class DlssFrameGenerator final : public VulkanFrameGenerator {
public:
    const char* id() const override { return "dlss"; }
    const char* name() const override { return "DLSS Frame Generation"; }
    bool available(rhi::Device& device, std::string* reason) override;
    uint32_t maxFrames(rhi::Device&) override { return maxFrames_; }
    void prepare(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame, uint32_t frames) override;
    void marker(FrameMarker marker, uint64_t frame) override;

    VkResult createSwapchain(VulkanContext& context, const VkSwapchainCreateInfoKHR& info, VkSwapchainKHR* swapchain, std::string* error) override;
    void destroySwapchain(VulkanContext& context, VkSwapchainKHR swapchain) override;
    VkResult present(VulkanContext& context, VkQueue queue, const VkPresentInfoKHR& info) override;

    void deviceCreated(VulkanContext& context);  // the frame generation stays unloaded until it is asked for
    void forgetDevice() { asked_ = nullptr; }

private:
    void set(uint32_t frames);
    bool loaded_ = true;        // Streamline loads every feature at start
    bool prepared_ = false;     // the frame about to be presented has what new frames are made of
    uint32_t on_ = 0;           // frames asked for now
    uint32_t maxFrames_ = 1;
    VkExtent2D extent_{};
    const rhi::Device* asked_ = nullptr;
    std::string reason_;
    PFun_slDLSSGSetOptions* setOptions_ = nullptr;
    PFun_slDLSSGGetState* getState_ = nullptr;
    PFun_slReflexSetOptions* reflexOptions_ = nullptr;
    PFun_slReflexSleep* reflexSleep_ = nullptr;
    PFun_slPCLSetMarker* setMarker_ = nullptr;
};

}  // namespace me::render::dlss
