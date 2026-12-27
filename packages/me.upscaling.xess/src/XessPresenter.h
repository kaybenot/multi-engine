#pragma once
// The window's swapchain while XeSS Frame Generation is on: Intel's, on a Direct3D 12 device of the same graphics card.
//
// The renderer goes on drawing with Vulkan, into pictures that both devices see (made by Direct3D 12, imported by Vulkan).
// Every slot has one of them for the finished frame and three for what the new frames are made of: depth, motion and the
// frame without the UI. One fence, known to Vulkan as a timeline semaphore, orders the two: Vulkan signals it when a slot
// is drawn, Direct3D 12 waits, copies the frame into Intel's swapchain, presents (Intel's library makes the new frames
// there, on the same queue) and signals it again; only then the slot is drawn into again.
//
// Both devices share one graphics card. With a game that keeps it busy the next frame is already waiting to be drawn when
// one is finished, and would take the card before the new frames are made: they would come late, together with the drawn
// one. So Vulkan's next frame waits, on the card, until Direct3D 12 is done with this one (acquire).
#include "me/render/VulkanAddon.h"

#ifndef _WIN32
namespace me::render::xess {
class Presenter {};
}  // namespace me::render::xess
#else
#include "XefgLibrary.h"
// (after XefgLibrary.h: windows.h)
#include <vulkan/vulkan_win32.h>
#include <wrl/client.h>

#include <vector>

namespace me::render::xess {

class Presenter {
public:
    static constexpr const char* kDeviceExtensions[] = {VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME};
    /// The most new frames for a drawn one on this device's graphics card; `why` is set when it runs not at all.
    static uint32_t probe(VulkanContext& context, std::string& why);

    explicit Presenter(FrameGenerator& owner) : owner_(owner) {}
    bool create(VulkanContext& context, const VkSwapchainCreateInfoKHR& info, uint32_t maxFrames, std::string& why);
    void destroy(VulkanContext& context);  ///< the GPU is idle; also after a create() that failed halfway

    VkResult images(uint32_t* count, VkImage* out) const;
    VkResult acquire(VulkanContext& context, VkSemaphore semaphore, uint32_t* image);
    void prepare(VulkanContext& context, rhi::CommandList& cmd, const TemporalFrame& frame, uint32_t frames);
    VkResult present(VulkanContext& context, VkQueue queue, const VkPresentInfoKHR& info);
    void marker(FrameMarker marker, uint64_t frame);
    void waitIdle();

private:
    template <class T>
    using ComPtr = Microsoft::WRL::ComPtr<T>;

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
    struct Functions {
#define ME_XESS_VULKAN(X)                                                                                                                \
    X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory)          \
    X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers)                \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdBlitImage) X(vkCmdCopyImageToBuffer)                    \
    X(vkCmdCopyBufferToImage) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory)                \
    X(vkQueueSubmit) X(vkGetPhysicalDeviceMemoryProperties) X(vkGetMemoryWin32HandlePropertiesKHR) X(vkImportSemaphoreWin32HandleKHR)
#define ME_XESS_POINTER(name) PFN_##name name = nullptr;
        ME_XESS_VULKAN(ME_XESS_POINTER)
#undef ME_XESS_POINTER
    };

    static bool device(VulkanContext& context, ComPtr<IDXGIFactory4>& factory, ComPtr<ID3D12Device>& out, std::string& why);
    bool share(VulkanContext& context, Shared& out, uint32_t width, uint32_t height, DXGI_FORMAT format, VkFormat vulkanFormat, std::string& why);
    void drop(VulkanContext& context, Shared& shared);
    bool inputs(VulkanContext& context, uint32_t width, uint32_t height, std::string& why);
    void enable(uint32_t frames);
    uint32_t memoryType(VulkanContext& context, uint32_t bits) const;
    bool waitFor(uint64_t value);
    VkResult lost(const char* what, HRESULT result);

    FrameGenerator& owner_;
    Functions vk_;
    ComPtr<IDXGIFactory4> factory_;
    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<ID3D12GraphicsCommandList> list_;
    ComPtr<ID3D12Fence> fence_;
    ComPtr<IDXGISwapChain4> swapchain_;  // Intel's
    FgContext* context_ = nullptr;
    xell_context_handle_t latency_ = nullptr;
    HANDLE event_ = nullptr;
    VkSemaphore timeline_ = VK_NULL_HANDLE;  // the fence
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkBuffer depthBuffer_ = VK_NULL_HANDLE;  // Vulkan copies depth into a colour format only through a buffer
    VkDeviceMemory depthMemory_ = VK_NULL_HANDLE;

    Slot slots_[kSlots];
    uint32_t slot_ = kSlots - 1;
    uint64_t value_ = 0;  // the last one the fence was, or will be, signalled with
    VkExtent2D extent_{};
    uint32_t inputWidth_ = 0, inputHeight_ = 0;  // how large the depth and motion pictures are
    UINT syncInterval_ = 0, presentFlags_ = 0;

    FgConstants constants_;
    FgSize region_;  // of depth and motion, the size the frame was drawn at
    bool prepared_ = false;
    bool failed_ = false;
    FgResult reported_ = FgResult::Ok;  // why the last frame got no new one: logged once
    uint64_t generated_ = 0;  // the fence's value once the last frame's new ones are made
    uint32_t frames_ = 0;  // configured: new frames for a drawn one, 0: off
    uint32_t presentId_ = 0;
    uint64_t sleptFor_ = UINT64_MAX;  // the frame xellSleep was called for: its markers may follow
};

}  // namespace me::render::xess
#endif
