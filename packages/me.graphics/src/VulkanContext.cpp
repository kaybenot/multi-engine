#include "me/render/VulkanContext.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include "me/core/Log.h"

namespace me::render {
namespace {

const char* resultName(VkResult r) {
    switch (r) {
        case VK_SUCCESS: return "VK_SUCCESS";
        case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
        case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
        case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
        case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
        case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
        case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
        case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
        case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
        case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
        case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
        case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
        default: return "VkResult(?)";
    }
}

bool check(VkResult r, const char* what, std::string* error) {
    if (r == VK_SUCCESS) return true;
    if (error) *error = std::string(what) + " failed: " + resultName(r);
    return false;
}

VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                             VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data,
                                             void*) {
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) logError("[vulkan] {}", data->pMessage);
    else if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) logWarn("[vulkan] {}", data->pMessage);
    return VK_FALSE;
}

constexpr const char* kRequirement =
    "The game needs a graphics card and driver with Vulkan 1.3, or Vulkan 1.2 with the extensions VK_KHR_dynamic_rendering and "
    "VK_KHR_synchronization2 and buffer device addresses.";

std::string versionText(uint32_t v) {
    return std::to_string(VK_API_VERSION_MAJOR(v)) + "." + std::to_string(VK_API_VERSION_MINOR(v)) + "." + std::to_string(VK_API_VERSION_PATCH(v));
}

// What a graphics chip has of what the renderer needs (empty `missing`: it can be used).
struct DeviceSupport {
    std::string name;
    uint32_t apiVersion = 0;
    bool discrete = false;
    uint32_t queueFamily = 0;
    std::vector<std::string> missing;
};

DeviceSupport probeDevice(VkPhysicalDevice gpu, VkSurfaceKHR surface, uint32_t maxApi) {
    DeviceSupport s;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu, &props);
    props.apiVersion = std::min(props.apiVersion, maxApi);
    s.name = props.deviceName;
    s.apiVersion = props.apiVersion;
    s.discrete = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    if (props.apiVersion < VK_API_VERSION_1_2) {
        s.missing.push_back("Vulkan 1.2");
        return s;
    }
    // a queue that draws and shows the window
    uint32_t qCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &qCount, nullptr);
    std::vector<VkQueueFamilyProperties> qprops(qCount);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &qCount, qprops.data());
    bool queue = false;
    for (uint32_t q = 0; q < qCount && !queue; ++q) {
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(gpu, q, surface, &present);
        if ((qprops[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) {
            queue = true;
            s.queueFamily = q;
        }
    }
    if (!queue) s.missing.push_back("a graphics queue that can show the window");

    uint32_t extCount = 0;
    vkEnumerateDeviceExtensionProperties(gpu, nullptr, &extCount, nullptr);
    std::vector<VkExtensionProperties> exts(extCount);
    vkEnumerateDeviceExtensionProperties(gpu, nullptr, &extCount, exts.data());
    auto hasExtension = [&](const char* name) {
        for (const VkExtensionProperties& e : exts)
            if (std::strcmp(e.extensionName, name) == 0) return true;
        return false;
    };
    if (!hasExtension(VK_KHR_SWAPCHAIN_EXTENSION_NAME)) s.missing.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);

    const bool core13 = props.apiVersion >= VK_API_VERSION_1_3;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceDynamicRenderingFeaturesKHR dynamicRendering{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR};
    VkPhysicalDeviceSynchronization2FeaturesKHR sync2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES_KHR};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    const bool extDynamicRendering = hasExtension(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);
    const bool extSync2 = hasExtension(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
    void** next = &f12.pNext;
    if (core13) {
        *next = &f13;
    } else {
        if (extDynamicRendering) {
            *next = &dynamicRendering;
            next = &dynamicRendering.pNext;
        }
        if (extSync2) *next = &sync2;
    }
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features.pNext = &f12;
    vkGetPhysicalDeviceFeatures2(gpu, &features);
    const bool hasDynamicRendering = core13 ? f13.dynamicRendering == VK_TRUE : extDynamicRendering && dynamicRendering.dynamicRendering == VK_TRUE;
    const bool hasSync2 = core13 ? f13.synchronization2 == VK_TRUE : extSync2 && sync2.synchronization2 == VK_TRUE;
    if (!hasDynamicRendering) s.missing.push_back(core13 ? "dynamic rendering" : VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);
    if (!hasSync2) s.missing.push_back(core13 ? "synchronization2" : VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
    if (!f12.bufferDeviceAddress) s.missing.push_back("buffer device addresses");
    return s;
}

bool hasLayer(const char* name) {
    uint32_t count = 0;
    vkEnumerateInstanceLayerProperties(&count, nullptr);
    std::vector<VkLayerProperties> layers(count);
    vkEnumerateInstanceLayerProperties(&count, layers.data());
    for (auto& l : layers)
        if (std::strcmp(l.layerName, name) == 0) return true;
    return false;
}

}  // namespace

bool VulkanContext::init(SDL_Window* window, const ContextSettings& settings, std::string* error) {
    window_ = window;
    settings_ = settings;

    if (volkInitialize() != VK_SUCCESS) {
        if (error) *error = "Vulkan is not installed on this computer (no Vulkan driver). " + std::string(kRequirement);
        return false;
    }
    if (const uint32_t v = volkGetInstanceVersion(); v < VK_API_VERSION_1_2) {
        if (error)
            *error = "Vulkan 1.2 or newer is required, this computer has Vulkan " + versionText(v) + ". " + kRequirement +
                     " Updating the graphics driver may help.";
        return false;
    }

    // --- instance
    Uint32 sdlExtCount = 0;
    const char* const* sdlExts = SDL_Vulkan_GetInstanceExtensions(&sdlExtCount);
    std::vector<const char*> extensions(sdlExts, sdlExts + sdlExtCount);
    std::vector<const char*> layers;
    if (settings_.validation) {
        if (hasLayer("VK_LAYER_KHRONOS_validation")) {
            layers.push_back("VK_LAYER_KHRONOS_validation");
            extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        } else {
            logWarn("validation requested but VK_LAYER_KHRONOS_validation is not installed (install the Vulkan SDK)");
            settings_.validation = false;
        }
    }

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Multi Engine";
    app.pEngineName = "Multi Engine";
    // The highest version the engine uses (a device may have less). ME_VULKAN_MAX_API=1.2 caps it, to
    // test the Vulkan 1.2 path (dynamic rendering and synchronization2 from KHR extensions) on a newer driver.
    uint32_t maxApi = VK_API_VERSION_1_3;
    if (const char* cap = SDL_getenv("ME_VULKAN_MAX_API"); cap && std::strcmp(cap, "1.2") == 0) {
        maxApi = VK_API_VERSION_1_2;
        logInfo("Vulkan: ME_VULKAN_MAX_API=1.2, the device is used as Vulkan 1.2");
    }
    app.apiVersion = maxApi;

    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    ici.ppEnabledExtensionNames = extensions.data();
    ici.enabledLayerCount = static_cast<uint32_t>(layers.size());
    ici.ppEnabledLayerNames = layers.data();
    if (const VkResult r = vkCreateInstance(&ici, nullptr, &instance_); r != VK_SUCCESS) {
        if (error)
            *error = r == VK_ERROR_INCOMPATIBLE_DRIVER
                         ? "no suitable Vulkan driver for this computer's graphics card (vkCreateInstance: VK_ERROR_INCOMPATIBLE_DRIVER). " +
                               std::string(kRequirement) + " Updating the graphics driver may help."
                         : "vkCreateInstance failed (" + std::to_string(static_cast<int>(r)) + ")";
        return false;
    }
    volkLoadInstance(instance_);

    if (settings_.validation) {
        VkDebugUtilsMessengerCreateInfoEXT dci{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        dci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        dci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        dci.pfnUserCallback = debugCallback;
        vkCreateDebugUtilsMessengerEXT(instance_, &dci, nullptr, &messenger_);
    }

    if (!SDL_Vulkan_CreateSurface(window_, instance_, nullptr, &surface_)) {
        if (error) *error = std::string("SDL_Vulkan_CreateSurface: ") + SDL_GetError();
        return false;
    }

    // --- physical device: prefer a discrete GPU that has everything the renderer needs
    uint32_t gpuCount = 0;
    vkEnumeratePhysicalDevices(instance_, &gpuCount, nullptr);
    std::vector<VkPhysicalDevice> gpus(gpuCount);
    vkEnumeratePhysicalDevices(instance_, &gpuCount, gpus.data());
    int bestScore = -1;
    DeviceSupport chosen;
    std::string found;  // what every graphics chip has and lacks: tells a player (or support) why at once
    for (VkPhysicalDevice candidate : gpus) {
        DeviceSupport s = probeDevice(candidate, surface_, maxApi);
        found += "\n  " + s.name + " (Vulkan " + versionText(s.apiVersion) + ")";
        if (!s.missing.empty()) {
            found += ": missing ";
            for (size_t i = 0; i < s.missing.size(); ++i) found += (i ? ", " : "") + s.missing[i];
            continue;
        }
        const int score = s.discrete ? 2 : 1;
        if (score > bestScore) {
            bestScore = score;
            gpu_ = candidate;
            chosen = std::move(s);
        }
    }
    if (!gpu_) {
        if (error)
            *error = "no graphics card that can run the game was found. " + std::string(kRequirement) +
                     (found.empty() ? std::string("\nVulkan reports no graphics card at all.") : "\nFound:" + found) +
                     "\n\nUpdating the graphics driver may help.";
        return false;
    }
    queueFamily_ = chosen.queueFamily;
    gpuName_ = chosen.name;
    apiVersion_ = chosen.apiVersion >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : VK_API_VERSION_1_2;

    // --- logical device with the features the renderer is built on
    float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = queueFamily_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;

    std::vector<const char*> deviceExtensions = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = VK_TRUE;
    VkPhysicalDeviceDynamicRenderingFeaturesKHR dynamicRendering{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR};
    dynamicRendering.dynamicRendering = VK_TRUE;
    VkPhysicalDeviceSynchronization2FeaturesKHR sync2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES_KHR};
    sync2.synchronization2 = VK_TRUE;
    sync2.pNext = &dynamicRendering;
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    if (apiVersion_ >= VK_API_VERSION_1_3) {
        f12.pNext = &f13;
    } else {  // Vulkan 1.2: the same features from extensions
        f12.pNext = &sync2;
        deviceExtensions.push_back(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);
        deviceExtensions.push_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
    }
    // Buffer device addresses: VFX Graph's Position: Mesh reads a mesh's vertices through a pointer.
    // Descriptor indexing and timeline semaphores are not used by the renderer (docs/design/rhi.md).
    f12.bufferDeviceAddress = VK_TRUE;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features.pNext = &f12;
    // Optional core features: depth clamp keeps shadow casters behind a cascade's near plane.
    VkPhysicalDeviceFeatures supported{};
    vkGetPhysicalDeviceFeatures(gpu_, &supported);
    features.features.depthClamp = supported.depthClamp;
    // 64-bit integers in shaders: buffer device addresses (VFX Graph: sampling meshes' vertices)
    features.features.shaderInt64 = supported.shaderInt64;

    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &features;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(deviceExtensions.size());
    dci.ppEnabledExtensionNames = deviceExtensions.data();
    if (!check(vkCreateDevice(gpu_, &dci, nullptr, &device_), "vkCreateDevice", error)) return false;
    volkLoadDevice(device_);
    aliasVulkanFunctions();
    vkGetDeviceQueue(device_, queueFamily_, 0, &queue_);

    // --- memory allocator
    VmaVulkanFunctions vmaFns{};
    vmaFns.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    vmaFns.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo aci{};
    aci.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    aci.vulkanApiVersion = apiVersion_;
    aci.physicalDevice = gpu_;
    aci.device = device_;
    aci.instance = instance_;
    aci.pVulkanFunctions = &vmaFns;
    if (!check(vmaCreateAllocator(&aci, &allocator_), "vmaCreateAllocator", error)) return false;

    // --- per-frame command buffers and sync
    for (FrameData& f : frames_) {
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pci.queueFamilyIndex = queueFamily_;
        vkCreateCommandPool(device_, &pci, nullptr, &f.pool);
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = f.pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        vkAllocateCommandBuffers(device_, &cai, &f.cmd);
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        vkCreateFence(device_, &fci, nullptr, &f.inFlight);
        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vkCreateSemaphore(device_, &sci, nullptr, &f.imageAcquired);
    }
    frameIndex_ = kFramesInFlight - 1;  // the first beginFrame() moves to slot 0

    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pci.queueFamilyIndex = queueFamily_;
    vkCreateCommandPool(device_, &pci, nullptr, &immediatePool_);
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    vkCreateFence(device_, &fci, nullptr, &immediateFence_);

    caps_.depthClamp = supported.depthClamp == VK_TRUE;
    caps_.apiVersion = "Vulkan " + versionText(chosen.apiVersion);
    fillCaps(supported.shaderInt64 == VK_TRUE);
    if (!createSwapchain(error)) return false;
    logInfo("Vulkan: {} (Vulkan {}{}, validation {})", gpuName_, versionText(chosen.apiVersion),
            apiVersion_ < VK_API_VERSION_1_3 ? ", dynamic rendering and synchronization2 from KHR extensions" : "",
            settings_.validation ? "on" : "off");
    return true;
}

bool VulkanContext::createSwapchain(std::string* error) {
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu_, surface_, &caps);

    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent.width = std::clamp<uint32_t>(static_cast<uint32_t>(w), caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp<uint32_t>(static_cast<uint32_t>(h), caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0) return false;  // minimized

    uint32_t formatCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surface_, &formatCount, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surface_, &formatCount, formats.data());
    VkSurfaceFormatKHR chosen = formats[0];
    for (auto& f : formats)  // UNORM: the editor UI and scene shader produce display-ready colors
        if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = f;
            break;
        }

    uint32_t modeCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_, surface_, &modeCount, nullptr);
    std::vector<VkPresentModeKHR> modes(modeCount);
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_, surface_, &modeCount, modes.data());
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;  // always available, = vsync
    if (!settings_.vsync)
        for (auto m : modes)
            if (m == VK_PRESENT_MODE_MAILBOX_KHR) presentMode = m;

    uint32_t imageCount = std::max(caps.minImageCount + 1, 3u);
    if (caps.maxImageCount) imageCount = std::min(imageCount, caps.maxImageCount);

    VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.surface = surface_;
    sci.minImageCount = imageCount;
    sci.imageFormat = chosen.format;
    sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = extent;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = presentMode;
    sci.clipped = VK_TRUE;
    if (!check(vkCreateSwapchainKHR(device_, &sci, nullptr, &swapchain_), "vkCreateSwapchainKHR", error)) return false;

    swapchainFormat_ = chosen.format;
    swapchainExtent_ = extent;
    uint32_t count = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &count, nullptr);
    swapchainImages_.resize(count);
    vkGetSwapchainImagesKHR(device_, swapchain_, &count, swapchainImages_.data());
    swapchainViews_.resize(count);
    renderFinished_.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = swapchainImages_[i];
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = swapchainFormat_;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(device_, &vci, nullptr, &swapchainViews_[i]);
        VkSemaphoreCreateInfo semInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vkCreateSemaphore(device_, &semInfo, nullptr, &renderFinished_[i]);
    }
    swapchainDirty_ = false;
    return true;
}

void VulkanContext::destroySwapchain() {
    for (VkImageView v : swapchainViews_) vkDestroyImageView(device_, v, nullptr);
    for (VkSemaphore s : renderFinished_) vkDestroySemaphore(device_, s, nullptr);
    swapchainViews_.clear();
    renderFinished_.clear();
    swapchainImages_.clear();
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
}

bool VulkanContext::rebuildSwapchain() {
    vkDeviceWaitIdle(device_);
    destroySwapchain();
    std::string error;
    if (!createSwapchain(&error)) {
        if (!error.empty()) logError("swapchain: {}", error);
        swapchainDirty_ = true;  // try again next frame (e.g. still minimized)
        return false;
    }
    return true;
}

bool VulkanContext::beginFrame(Frame& out) {
    if (swapchainDirty_ || !swapchain_) {
        if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) return false;
        if (!rebuildSwapchain()) return false;
    }

    const uint32_t slot = (frameIndex_ + 1) % kFramesInFlight;
    FrameData& f = frames_[slot];
    if (const VkResult w = vkWaitForFences(device_, 1, &f.inFlight, VK_TRUE, UINT64_MAX); w != VK_SUCCESS) logError("Vulkan: waiting for a frame failed: {}", resultName(w));
    frameIndex_ = slot;
    // Everything deferred while this slot was last used is now safe to destroy.
    auto deletions = std::move(f.deletions);
    f.deletions.clear();
    for (auto& fn : deletions) fn();

    VkResult r = vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX, f.imageAcquired, VK_NULL_HANDLE, &imageIndex_);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        swapchainDirty_ = true;
        return false;
    }
    if (r == VK_SUBOPTIMAL_KHR) swapchainDirty_ = true;  // still usable this frame

    vkResetFences(device_, 1, &f.inFlight);
    f.commands.reset();
    out.commands = &f.commands;
    out.frameIndex = slot;
    out.swapchainImage = swapchainImages_[imageIndex_];
    out.swapchainView = swapchainViews_[imageIndex_];
    out.extent = swapchainExtent_;
    return true;
}

namespace {
void swapchainBarrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage,
                      VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = srcStage;
    b.srcAccessMask = srcAccess;
    b.dstStageMask = dstStage;
    b.dstAccessMask = dstAccess;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}
}  // namespace

void VulkanContext::endFrame(const Frame& frame) {
    FrameData& f = frames_[frame.frameIndex];
    vkResetCommandBuffer(f.cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(f.cmd, &bi);
    swapchainBarrier(f.cmd, frame.swapchainImage, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    const auto translateStart = std::chrono::steady_clock::now();
    record(f.cmd, f.commands);
    lastTranslateMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - translateStart).count();
    swapchainBarrier(f.cmd, frame.swapchainImage, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_NONE, 0);
    vkEndCommandBuffer(f.cmd);

    VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    wait.semaphore = f.imageAcquired;
    wait.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    signal.semaphore = renderFinished_[imageIndex_];
    signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkCommandBufferSubmitInfo cmdInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cmdInfo.commandBuffer = f.cmd;
    VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    submit.waitSemaphoreInfoCount = 1;
    submit.pWaitSemaphoreInfos = &wait;
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &cmdInfo;
    submit.signalSemaphoreInfoCount = 1;
    submit.pSignalSemaphoreInfos = &signal;
    if (const VkResult s = vkQueueSubmit2(queue_, 1, &submit, f.inFlight); s != VK_SUCCESS) logError("Vulkan: frame submit failed: {}", resultName(s));

    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &renderFinished_[imageIndex_];
    present.swapchainCount = 1;
    present.pSwapchains = &swapchain_;
    present.pImageIndices = &imageIndex_;
    VkResult r = vkQueuePresentKHR(queue_, &present);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) swapchainDirty_ = true;
    ++frameNumber_;
}

void VulkanContext::defer(std::function<void()> fn) { frames_[frameIndex_].deletions.push_back(std::move(fn)); }

void VulkanContext::immediate(const std::function<void(rhi::CommandList&)>& recordFn) {
    // a one-off list (a nested immediate() gets its own)
    rhi::CommandList nested;
    rhi::CommandList& list = inImmediate_ ? nested : immediateCommands_;
    const bool outer = !inImmediate_;
    inImmediate_ = true;
    list.reset();
    recordFn(list);
    if (outer) inImmediate_ = false;

    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = immediatePool_;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cmd;
    vkAllocateCommandBuffers(device_, &cai, &cmd);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    record(cmd, list);
    vkEndCommandBuffer(cmd);
    VkCommandBufferSubmitInfo cmdInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cmdInfo.commandBuffer = cmd;
    VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &cmdInfo;
    if (const VkResult s = vkQueueSubmit2(queue_, 1, &submit, immediateFence_); s != VK_SUCCESS) logError("Vulkan: one-off submit failed: {}", resultName(s));
    vkWaitForFences(device_, 1, &immediateFence_, VK_TRUE, UINT64_MAX);
    vkResetFences(device_, 1, &immediateFence_);
    vkFreeCommandBuffers(device_, immediatePool_, 1, &cmd);
}

void VulkanContext::waitIdle() {
    if (device_) vkDeviceWaitIdle(device_);
}

void VulkanContext::flushDeferred() {
    if (!device_) return;
    vkDeviceWaitIdle(device_);
    for (FrameData& f : frames_) {
        auto deletions = std::move(f.deletions);  // a deletion may defer more work
        f.deletions.clear();
        for (auto& fn : deletions) fn();
    }
}

VulkanContext::~VulkanContext() { shutdown(); }

void VulkanContext::shutdown() {
    if (!instance_) return;
    if (device_) {
        vkDeviceWaitIdle(device_);
        for (int pass = 0; pass < 2; ++pass)  // a deletion may defer more work
            for (FrameData& f : frames_) {
                auto deletions = std::move(f.deletions);
                f.deletions.clear();
                for (auto& fn : deletions) fn();
            }
        for (FrameData& f : frames_) {
            vkDestroyCommandPool(device_, f.pool, nullptr);
            vkDestroyFence(device_, f.inFlight, nullptr);
            vkDestroySemaphore(device_, f.imageAcquired, nullptr);
        }
        vkDestroyCommandPool(device_, immediatePool_, nullptr);
        vkDestroyFence(device_, immediateFence_, nullptr);
        destroySwapchain();
        if (allocator_) vmaDestroyAllocator(allocator_);
        vkDestroyDevice(device_, nullptr);
    }
    if (surface_) SDL_Vulkan_DestroySurface(instance_, surface_, nullptr);
    if (messenger_) vkDestroyDebugUtilsMessengerEXT(instance_, messenger_, nullptr);
    vkDestroyInstance(instance_, nullptr);
    instance_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
}

}  // namespace me::render
