#pragma once
// Vulkan device + swapchain + frames in flight.
//
// Design notes (the foundation the real renderer grows on):
//  - Vulkan is loaded at run time through volk: building needs no SDK, running needs only a driver.
//  - Vulkan 1.3, or Vulkan 1.2 with VK_KHR_dynamic_rendering and VK_KHR_synchronization2 (the same
//    functions under their KHR names: aliasVulkanFunctions() makes the core names work), plus buffer
//    device addresses (VFX). Dynamic rendering (no render passes/framebuffers) and synchronization2
//    map 1:1 to D3D12/Metal concepts, which keeps future backends simple.
//  - kFramesInFlight frames are recorded while the GPU works on previous ones. Resources that a
//    frame may still use are destroyed through defer(), never immediately.
#include <functional>
#include <string>
#include <vector>

#include <volk.h>
#include <vk_mem_alloc.h>

struct SDL_Window;

namespace me::render {

struct ContextSettings {
    bool validation = false;  // needs a Vulkan SDK with validation layers (1.3+)
    bool vsync = true;
};

class VulkanContext {
public:
    static constexpr uint32_t kFramesInFlight = 2;

    struct Frame {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        uint32_t frameIndex = 0;  // 0..kFramesInFlight-1, for per-frame resources
        VkImage swapchainImage = VK_NULL_HANDLE;
        VkImageView swapchainView = VK_NULL_HANDLE;
        VkExtent2D extent{};
    };

    bool init(SDL_Window* window, const ContextSettings& settings, std::string* error);
    void shutdown();

    // Returns false when there is nothing to draw into (minimized, swapchain being recreated).
    // On success the swapchain image is in COLOR_ATTACHMENT_OPTIMAL and `cmd` is recording.
    bool beginFrame(Frame& out);
    // Transitions the swapchain image for presentation, submits and presents.
    void endFrame(const Frame& frame);

    void requestSwapchainRebuild() { swapchainDirty_ = true; }
    void waitIdle() const;

    // Runs `fn` once the GPU is guaranteed to be done with everything submitted so far.
    void defer(std::function<void()> fn);
    // Waits for the GPU and runs every deferred destruction now (before shutting down systems
    // that deferred work refers to, e.g. the ImGui backend's textures).
    void flushDeferred();
    // Records and submits a one-off command buffer and waits for it (uploads, setup).
    void immediate(const std::function<void(VkCommandBuffer)>& record);

    static void imageBarrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, VkImageLayout from,
                             VkImageLayout to, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
                             VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess);

    VkInstance instance() const { return instance_; }
    VkPhysicalDevice physicalDevice() const { return gpu_; }
    VkDevice device() const { return device_; }
    VkQueue queue() const { return queue_; }
    uint32_t queueFamily() const { return queueFamily_; }
    VmaAllocator allocator() const { return allocator_; }
    VkFormat swapchainFormat() const { return swapchainFormat_; }
    uint32_t swapchainImageCount() const { return static_cast<uint32_t>(swapchainImages_.size()); }
    const std::string& gpuName() const { return gpuName_; }
    // The Vulkan version the device is used at (VK_API_VERSION_1_2 or VK_API_VERSION_1_3).
    uint32_t apiVersion() const { return apiVersion_; }
    bool depthClampSupported() const { return depthClamp_; }
    uint64_t frameNumber() const { return frameNumber_; }

private:
    struct FrameData {
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence inFlight = VK_NULL_HANDLE;
        VkSemaphore imageAcquired = VK_NULL_HANDLE;
        std::vector<std::function<void()>> deletions;
    };

    bool createSwapchain(std::string* error);
    void destroySwapchain();
    bool rebuildSwapchain();

    SDL_Window* window_ = nullptr;
    ContextSettings settings_;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice gpu_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queueFamily_ = 0;
    VmaAllocator allocator_ = VK_NULL_HANDLE;
    std::string gpuName_;
    uint32_t apiVersion_ = 0;
    bool depthClamp_ = false;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapchainFormat_ = VK_FORMAT_UNDEFINED;
    VkExtent2D swapchainExtent_{};
    std::vector<VkImage> swapchainImages_;
    std::vector<VkImageView> swapchainViews_;
    std::vector<VkSemaphore> renderFinished_;  // per swapchain image (safe reuse with present)
    bool swapchainDirty_ = false;

    FrameData frames_[kFramesInFlight];
    uint32_t frameIndex_ = 0;
    uint32_t imageIndex_ = 0;
    uint64_t frameNumber_ = 0;

    VkCommandPool immediatePool_ = VK_NULL_HANDLE;
    VkFence immediateFence_ = VK_NULL_HANDLE;
};

// On a Vulkan 1.2 device the 1.3 functions the engine uses come from extensions under their KHR
// names, and volk leaves the core names empty: points the core names at the KHR functions (the
// same functions, the same signatures). Per library, like bindVulkan().
#if defined(__GNUC__) && !defined(_WIN32)
__attribute__((visibility("hidden")))
#endif
inline void aliasVulkanFunctions() {
    if (!vkCmdBeginRendering) vkCmdBeginRendering = vkCmdBeginRenderingKHR;
    if (!vkCmdEndRendering) vkCmdEndRendering = vkCmdEndRenderingKHR;
    if (!vkCmdPipelineBarrier2) vkCmdPipelineBarrier2 = vkCmdPipelineBarrier2KHR;
    if (!vkQueueSubmit2) vkQueueSubmit2 = vkQueueSubmit2KHR;
    if (!vkCmdWriteTimestamp2) vkCmdWriteTimestamp2 = vkCmdWriteTimestamp2KHR;
}

// Loads the Vulkan functions of the calling library. Vulkan is reached through volk, whose
// function pointers are per library (each .dll / .so that calls Vulkan has its own copy), so
// every library that calls vk* functions itself does this once before its first call, e.g. in
// its renderer's init(). Cheap when already done. Inline on purpose: it must run in the
// library that calls Vulkan, not in me.graphics.
// Hidden on ELF platforms: an inline function is otherwise merged across shared libraries, and
// every library would end up loading the first library's pointers instead of its own.
#if defined(__GNUC__) && !defined(_WIN32)
__attribute__((visibility("hidden")))
#endif
inline void bindVulkan(const VulkanContext& context) {
    if (vkCmdDraw && vkGetDeviceQueue) return;
    if (volkInitialize() != VK_SUCCESS) return;
    volkLoadInstanceOnly(context.instance());
    volkLoadDevice(context.device());
    aliasVulkanFunctions();
}

}  // namespace me::render
