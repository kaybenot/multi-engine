#pragma once
// Vulkan-only: how packages with a graphics card vendor's library (upscalers, frame generation; docs/design/upscaling.md)
// take part in making the Vulkan device and the window's swapchain.
//
// A VulkanAddon is registered before the window opens (a game client loads its packages first; the editor loads the
// packages whose vendor files are installed at start). Without one the device is made exactly as before.
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include <volk.h>

#include "me/render/FrameGeneration.h"

namespace me::render {

class VulkanContext;

/// Measuring only: whether ME_FG_TRY (a list with commas) names this variant of presenting generated frames.
inline bool tryingFrameGeneration(const char* what) {
    const char* all = std::getenv("ME_FG_TRY");
    return all && std::strstr(all, what) != nullptr;
}

/// The Vulkan backend of a device, null for another one.
VulkanContext* vulkanContext(rhi::Device& device);
uint32_t vulkanVendorId(rhi::Device& device);  ///< of the graphics card (VulkanDeviceRequest::vendorId); 0: another backend
/// A Vulkan function by name, of the device (or the instance). Packages call Vulkan through these: volk's own pointers
/// are filled in me.graphics only.
PFN_vkVoidFunction vulkanFunction(VulkanContext& context, const char* name);
PFN_vkGetDeviceProcAddr vulkanDeviceProcAddr();
PFN_vkGetInstanceProcAddr vulkanInstanceProcAddr();

/// The logical device being made: an add-on asks for extensions, features and queues.
struct VulkanDeviceRequest {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    uint32_t vendorId = 0;    ///< PCI: 0x10DE NVIDIA, 0x1002 AMD, 0x8086 Intel
    uint32_t apiVersion = 0;  ///< what the device is used at
    /// The features of the device so far (VkPhysicalDeviceFeatures2::pNext: the Vulkan 1.1, 1.2 and 1.3 structures when
    /// the version has them). An add-on may set more, or chain structures that live until the device is made.
    VkPhysicalDeviceFeatures2* features = nullptr;
    /// Enables a device extension when the device has it. False: it has not.
    std::function<bool(const char*)> enable;
    /// Queues besides the renderer's own, for work a library does on its own threads (VulkanContext::extraQueues).
    bool extraQueues = false;
};

class VulkanAddon {
public:
    virtual ~VulkanAddon() = default;
    virtual const char* id() const = 0;
    /// A Vulkan library to load in place of the system's (it forwards to it); empty: none. The first add-on with one wins.
    virtual std::string vulkanLibrary() { return {}; }
    /// Instance extensions it wants (used when Vulkan has them).
    virtual void instanceExtensions(std::vector<std::string>& /*out*/) {}
    virtual void requestDevice(VulkanDeviceRequest& /*request*/) {}
    virtual void deviceCreated(VulkanContext& /*context*/) {}
    /// The GPU is idle; device and instance still exist.
    virtual void deviceDestroyed(VulkanContext& /*context*/) {}
};

void registerVulkanAddon(VulkanAddon* addon);  ///< after the device was made: it takes part in the next one
void unregisterVulkanAddon(VulkanAddon* addon);
const std::vector<VulkanAddon*>& vulkanAddons();

/// Records Vulkan commands of a library into a command list, in its order (they are run when the list is translated, later
/// in the frame: capture values, not references). Vulkan backend only.
void recordVulkan(VulkanContext& context, rhi::CommandList& cmd, std::function<void(VkCommandBuffer)> commands);

/// A frame generator for the Vulkan backend: it stands in for the window's swapchain functions. The defaults are
/// Vulkan's own (a library that hooks them itself needs no more).
class VulkanFrameGenerator : public FrameGenerator {
public:
    VulkanFrameGenerator* vulkan() override { return this; }
    virtual VkResult createSwapchain(VulkanContext& context, const VkSwapchainCreateInfoKHR& info, VkSwapchainKHR* swapchain, std::string* error);
    virtual void destroySwapchain(VulkanContext& context, VkSwapchainKHR swapchain);
    virtual VkResult swapchainImages(VulkanContext& context, VkSwapchainKHR swapchain, uint32_t* count, VkImage* images);
    virtual VkResult acquire(VulkanContext& context, VkSwapchainKHR swapchain, VkSemaphore semaphore, uint32_t* image);
    virtual VkResult present(VulkanContext& context, VkQueue queue, const VkPresentInfoKHR& info);
    /// The display is told what the picture was made for (HDR swapchains; the device has VK_EXT_hdr_metadata).
    virtual void setHdrMetadata(VulkanContext& context, VkSwapchainKHR swapchain, const VkHdrMetadataEXT& metadata);
    /// Waits until its own threads left the device alone (before vkDeviceWaitIdle).
    virtual void waitIdle(VulkanContext& /*context*/) {}
};

}  // namespace me::render
