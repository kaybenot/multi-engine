#pragma once
// The window's swapchain on Direct3D 12 while the renderer goes on drawing with Vulkan, for frame generators whose library
// presents that way (docs/design/upscaling.md). Windows only.
//
// The renderer draws into pictures that both devices see (made by Direct3D 12, imported by Vulkan). Every slot has one of
// them for the finished frame and three for what new frames are made of: depth, motion and the frame without the UI. One
// fence, known to Vulkan as a timeline semaphore, orders the two: Vulkan signals it when a slot is drawn, Direct3D 12
// waits, copies the frame into the library's swapchain, presents (the library makes the new frames there, on the same
// queue) and signals it again; only then the slot is drawn into again.
//
// Both devices share one graphics card. With a game that keeps it busy the next frame is already waiting to be drawn when
// one is finished, and would take the card before the new frames are made: they would come late, together with the drawn
// one. So Vulkan's next frame waits, on the card, until Direct3D 12 is done with this one (acquire).
#ifdef _WIN32
#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>

#include "me/render/VulkanAddon.h"
// (after windows.h)
#include <vulkan/vulkan_win32.h>
#include <wrl/client.h>

namespace me::render {

class Direct3DPresenter {
public:
    template <class T>
    using ComPtr = Microsoft::WRL::ComPtr<T>;

    /// What the Vulkan device needs (VulkanAddon::requestDevice).
    static constexpr const char* kDeviceExtensions[] = {VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME};
    /// A Direct3D 12 device on the graphics card of the Vulkan one; null when the two cannot share pictures, `why` then says
    /// so in words for the player.
    static ComPtr<ID3D12Device> probe(VulkanContext& context, std::string& why);
    static std::string code(HRESULT r);

    explicit Direct3DPresenter(FrameGenerator& owner) : owner_(owner) {}
    virtual ~Direct3DPresenter() = default;
    Direct3DPresenter(const Direct3DPresenter&) = delete;
    Direct3DPresenter& operator=(const Direct3DPresenter&) = delete;

    bool create(VulkanContext& context, const VkSwapchainCreateInfoKHR& info, std::string& why);
    void destroy(VulkanContext& context);  ///< the GPU is idle; also after a create() that failed halfway

    VkResult images(uint32_t* count, VkImage* out) const;
    VkResult acquire(VulkanContext& context, VkSemaphore semaphore, uint32_t* image);
    void prepare(VulkanContext& context, rhi::CommandList& cmd, const TemporalFrame& frame, uint32_t frames);
    VkResult present(VulkanContext& context, VkQueue queue, const VkPresentInfoKHR& info);
    void waitIdle();

protected:
    static constexpr uint32_t kSlots = 3;

    struct Shared {  // one picture, seen by both
        ComPtr<ID3D12Resource> resource;
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
    };
    struct Slot {
        Shared picture, depth, motion, hudless;
        ComPtr<ID3D12CommandAllocator> allocator;
        VkCommandBuffer hold = VK_NULL_HANDLE, release = VK_NULL_HANDLE;
        uint64_t done = 0;  // the fence's value once Direct3D 12 is through with it
    };

    // The library's part. create() has made the device, the queue and the pictures.
    /// Makes swapchain_ on the window, presenting from queue_.
    virtual bool createSwapchain(HWND window, const DXGI_SWAP_CHAIN_DESC1& desc, const VkSwapchainCreateInfoKHR& info, std::string& why) = 0;
    /// The library's objects go, swapchain_ too; also after a createSwapchain() that failed or never came.
    virtual void destroySwapchain() = 0;
    /// The frame that `prepare` was called for: what it was drawn with, in the library's conventions.
    virtual void describe(const TemporalFrame& frame) = 0;
    /// New frames for a drawn one from here on, 0: none. False: it does not work, the reason is in the log.
    virtual bool configure(uint32_t frames) = 0;
    /// Commands of the library before a prepared frame is presented; the slot's pictures are in the common state and stay so.
    /// False: as with configure().
    virtual bool record(ID3D12GraphicsCommandList* /*list*/, const Slot& /*slot*/) { return true; }
    /// Right before every present, the frame's commands are in the queue; `generates`: new frames are made from it. False: as
    /// with configure().
    virtual bool beforePresent(const Slot& /*slot*/, bool /*generates*/) { return true; }
    /// After every present: tells FrameGeneration how many pictures went to the display.
    virtual void presented() {}

    FrameGenerator& owner_;
    ComPtr<IDXGIFactory4> factory_;
    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<IDXGISwapChain4> swapchain_;  // the library's
    VkExtent2D extent_{};
    uint32_t frames_ = 0;  // configured: new frames for a drawn one, 0: off

private:
    struct Functions {
#define ME_SHARED_VULKAN(X)                                                                                                              \
    X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory)          \
    X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers)                \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdBlitImage) X(vkCmdCopyImageToBuffer)                    \
    X(vkCmdCopyBufferToImage) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory)                \
    X(vkQueueSubmit) X(vkGetPhysicalDeviceMemoryProperties) X(vkGetMemoryWin32HandlePropertiesKHR) X(vkImportSemaphoreWin32HandleKHR)
#define ME_SHARED_POINTER(name) PFN_##name name = nullptr;
        ME_SHARED_VULKAN(ME_SHARED_POINTER)
#undef ME_SHARED_POINTER
    };

    static bool device(VulkanContext& context, ComPtr<IDXGIFactory4>& factory, ComPtr<ID3D12Device>& out, std::string& why);
    bool share(VulkanContext& context, Shared& out, uint32_t width, uint32_t height, DXGI_FORMAT format, VkFormat vulkanFormat, std::string& why);
    void drop(VulkanContext& context, Shared& shared);
    bool inputs(VulkanContext& context, uint32_t width, uint32_t height, std::string& why);
    void enable(uint32_t frames);
    uint32_t memoryType(VulkanContext& context, uint32_t bits) const;
    bool waitFor(uint64_t value);
    VkResult lost(const char* what, HRESULT result);

    Functions vk_;
    ComPtr<ID3D12GraphicsCommandList> list_;
    ComPtr<ID3D12Fence> fence_;
    HANDLE event_ = nullptr;
    VkSemaphore timeline_ = VK_NULL_HANDLE;  // the fence
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkBuffer depthBuffer_ = VK_NULL_HANDLE;  // Vulkan copies depth into a colour format only through a buffer
    VkDeviceMemory depthMemory_ = VK_NULL_HANDLE;

    Slot slots_[kSlots];
    uint32_t slot_ = kSlots - 1;
    uint64_t value_ = 0;      // the last one the fence was, or will be, signalled with
    uint64_t generated_ = 0;  // the fence's value once the last frame's new ones are made
    uint32_t inputWidth_ = 0, inputHeight_ = 0;  // how large the depth and motion pictures are
    UINT syncInterval_ = 0, presentFlags_ = 0;
    bool prepared_ = false;
    bool failed_ = false;
};

}  // namespace me::render
#endif
