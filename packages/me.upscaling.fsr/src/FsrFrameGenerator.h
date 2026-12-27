#pragma once
// AMD FSR Frame Generation: AMD's library stands in for the window's swapchain and shows a new frame before every drawn
// one (me/render/FrameGeneration.h, VulkanAddon.h). On Direct3D 12 where the driver shares pictures with it
// (FsrPresenter.h), else with AMD's swapchain for Vulkan.
#include <atomic>
#include <memory>
#include <string>

#include "FsrLibrary.h"
#include "me/render/VulkanAddon.h"

namespace me::render::fsr {

class FsrPresenter;

class FsrFrameGenerator final : public VulkanFrameGenerator {
public:
    FsrFrameGenerator();
    ~FsrFrameGenerator() override;
    static void requestDevice(VulkanDeviceRequest& request);
    const char* id() const override { return "fsr"; }
    const char* name() const override { return "FSR Frame Generation"; }
    bool available(rhi::Device& device, std::string* reason) override;
    void prepare(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame, uint32_t frames) override;

    VkResult createSwapchain(VulkanContext& context, const VkSwapchainCreateInfoKHR& info, VkSwapchainKHR* swapchain, std::string* error) override;
    void destroySwapchain(VulkanContext& context, VkSwapchainKHR swapchain) override;
    VkResult swapchainImages(VulkanContext& context, VkSwapchainKHR swapchain, uint32_t* count, VkImage* images) override;
    VkResult acquire(VulkanContext& context, VkSwapchainKHR swapchain, VkSemaphore semaphore, uint32_t* image) override;
    VkResult present(VulkanContext& context, VkQueue queue, const VkPresentInfoKHR& info) override;
    void setHdrMetadata(VulkanContext& context, VkSwapchainKHR swapchain, const VkHdrMetadataEXT& metadata) override;
    void waitIdle(VulkanContext& context) override;
    void forgetDevice();

private:
    struct Queues {
        const VulkanContext::ExtraQueue *compute = nullptr, *present = nullptr, *acquire = nullptr;
        explicit operator bool() const { return compute && present && acquire; }
    };
    static Queues queues(const VulkanContext& context);
    bool createGenerator(VulkanContext& context, uint32_t renderWidth, uint32_t renderHeight);
    void configure(bool on, const FfxApiResource& picture);
    static VkResult submitShared(uint32_t count, const VkSubmitInfo* submits, VkFence fence);

    std::unique_ptr<FsrPresenter> direct3D_;  // presents through Direct3D 12; null: through Vulkan, with what follows
    bool useDirect3D_ = false;                // it can, on the device last asked about
    ffxContext swapchainContext_ = nullptr;  // AMD's swapchain
    ffxContext generator_ = nullptr;         // what makes the frames
    ffxQueryDescSwapchainReplacementFunctionsVK functions_{};
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkSwapchainCreateInfoKHR info_{};
    uint32_t maxRenderWidth_ = 0, maxRenderHeight_ = 0;
    uint64_t presents_ = 0;    // of AMD's swapchain, when last asked
    uint64_t frame_ = 0;       // AMD's frame number: one more for every prepared frame
    bool prepared_ = false;    // the frame about to be presented has what new frames are made of
    bool on_ = false;          // configured to generate
    bool failed_ = false;      // the generator could not be made for this swapchain
    const rhi::Device* asked_ = nullptr;
    std::string reason_;
    // HDR (the swapchain's color space): how AMD's shaders read the picture; its peak is asked for on a thread of AMD's
    uint32_t transfer_ = FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
    std::atomic<float> peak_ = 0.0f;
    static VulkanContext* shared_;  // whose queue submitShared uses (AMD's callback has no user data)
};

}  // namespace me::render::fsr
