#include "me/render/VulkanAddon.h"

#include <algorithm>
#include <string_view>

#include "me/render/VulkanContext.h"

namespace me::render {
namespace {

std::vector<VulkanAddon*>& addons() {
    static std::vector<VulkanAddon*> list;
    return list;
}

}  // namespace

void registerVulkanAddon(VulkanAddon* addon) {
    if (addon && std::find(addons().begin(), addons().end(), addon) == addons().end()) addons().push_back(addon);
}

void unregisterVulkanAddon(VulkanAddon* addon) { std::erase(addons(), addon); }

const std::vector<VulkanAddon*>& vulkanAddons() { return addons(); }

VulkanContext* vulkanContext(rhi::Device& device) {
    return device.caps().backend == rhi::Backend::Vulkan ? static_cast<VulkanContext*>(&device) : nullptr;
}

uint32_t vulkanVendorId(rhi::Device& device) {
    VulkanContext* context = vulkanContext(device);
    if (!context) return 0;
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(context->physicalDevice(), &props);
    return props.vendorID;
}

PFN_vkVoidFunction vulkanFunction(VulkanContext& context, const char* name) {
    // (functions of the graphics card are the instance's: the device must not be asked for them)
    if (!std::string_view(name).starts_with("vkGetPhysicalDevice"))
        if (PFN_vkVoidFunction f = vkGetDeviceProcAddr(context.device(), name)) return f;
    return vkGetInstanceProcAddr(context.instance(), name);
}

PFN_vkGetDeviceProcAddr vulkanDeviceProcAddr() { return vkGetDeviceProcAddr; }
PFN_vkGetInstanceProcAddr vulkanInstanceProcAddr() { return vkGetInstanceProcAddr; }

void recordVulkan(VulkanContext& context, rhi::CommandList& cmd, std::function<void(VkCommandBuffer)> commands) {
    using Commands = std::function<void(VkCommandBuffer)>;
    auto* kept = new Commands(std::move(commands));
    cmd.native([](void* native, void* user) { (*static_cast<Commands*>(user))(static_cast<VkCommandBuffer>(native)); }, kept);
    context.defer([kept] { delete kept; });
}

VkResult VulkanFrameGenerator::createSwapchain(VulkanContext& context, const VkSwapchainCreateInfoKHR& info, VkSwapchainKHR* swapchain, std::string*) {
    return vkCreateSwapchainKHR(context.device(), &info, nullptr, swapchain);
}

void VulkanFrameGenerator::destroySwapchain(VulkanContext& context, VkSwapchainKHR swapchain) {
    vkDestroySwapchainKHR(context.device(), swapchain, nullptr);
}

VkResult VulkanFrameGenerator::swapchainImages(VulkanContext& context, VkSwapchainKHR swapchain, uint32_t* count, VkImage* images) {
    return vkGetSwapchainImagesKHR(context.device(), swapchain, count, images);
}

VkResult VulkanFrameGenerator::acquire(VulkanContext& context, VkSwapchainKHR swapchain, VkSemaphore semaphore, uint32_t* image) {
    return vkAcquireNextImageKHR(context.device(), swapchain, UINT64_MAX, semaphore, VK_NULL_HANDLE, image);
}

void VulkanFrameGenerator::setHdrMetadata(VulkanContext& context, VkSwapchainKHR swapchain, const VkHdrMetadataEXT& metadata) {
    if (vkSetHdrMetadataEXT) vkSetHdrMetadataEXT(context.device(), 1, &swapchain, &metadata);
}

VkResult VulkanFrameGenerator::present(VulkanContext&, VkQueue queue, const VkPresentInfoKHR& info) { return vkQueuePresentKHR(queue, &info); }

}  // namespace me::render
