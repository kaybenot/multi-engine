#pragma once
// Intel XeSS Frame Generation (me/render/FrameGeneration.h, VulkanAddon.h). Intel's library works with Direct3D 12 only,
// so the finished frames are shown by a swapchain of that: XessPresenter.h.
#include <memory>
#include <string>

#include "me/render/VulkanAddon.h"

namespace me::render::xess {

class Presenter;

class XessFrameGenerator final : public VulkanFrameGenerator {
public:
    XessFrameGenerator();
    ~XessFrameGenerator() override;
    const char* id() const override { return "xess"; }
    const char* name() const override { return "XeSS Frame Generation"; }
    bool available(rhi::Device& device, std::string* reason) override;
    uint32_t maxFrames(rhi::Device& device) override;
    void prepare(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame, uint32_t frames) override;
    void marker(FrameMarker marker, uint64_t frame) override;

    VkResult createSwapchain(VulkanContext& context, const VkSwapchainCreateInfoKHR& info, VkSwapchainKHR* swapchain, std::string* error) override;
    void destroySwapchain(VulkanContext& context, VkSwapchainKHR swapchain) override;
    VkResult swapchainImages(VulkanContext& context, VkSwapchainKHR swapchain, uint32_t* count, VkImage* images) override;
    VkResult acquire(VulkanContext& context, VkSwapchainKHR swapchain, VkSemaphore semaphore, uint32_t* image) override;
    VkResult present(VulkanContext& context, VkQueue queue, const VkPresentInfoKHR& info) override;
    void setHdrMetadata(VulkanContext&, VkSwapchainKHR, const VkHdrMetadataEXT&) override {}  // (not a swapchain of Vulkan's)
    void waitIdle(VulkanContext& context) override;
    void forgetDevice();

    static void requestDevice(VulkanDeviceRequest& request);  // sharing pictures with Direct3D 12

private:
    std::unique_ptr<Presenter> presenter_;  // Windows, while it owns the swapchain
    const rhi::Device* asked_ = nullptr;    // the device reason_ and maxFrames_ are about
    std::string reason_;                    // empty: available
    uint32_t maxFrames_ = 1;
};

}  // namespace me::render::xess
