#include "me/render/VulkanContext.h"

#include <algorithm>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// (after windows.h)
#include <vulkan/vulkan_win32.h>
#endif
#include <chrono>
#include <cstring>
#include <format>
#include <utility>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/render/VulkanAddon.h"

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
                                             VkDebugUtilsMessageTypeFlagsEXT type, const VkDebugUtilsMessengerCallbackDataEXT* data,
                                             void*) {
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) logError("[vulkan] {}", data->pMessage);
    else if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)  // (render_tests counts what the layers find wrong, not what the loader says)
        logWarn("[vulkan] {}{}", type & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT ? "validation: " : "", data->pMessage);
    return VK_FALSE;
}

constexpr const char* kRequirement =
    "The game needs a graphics card and driver with Vulkan 1.1 or newer (the full renderer: Vulkan 1.3, or Vulkan 1.2 with the "
    "extensions VK_KHR_dynamic_rendering and VK_KHR_synchronization2 and buffer device addresses).";

std::string versionText(uint32_t v) {
    return std::to_string(VK_API_VERSION_MAJOR(v)) + "." + std::to_string(VK_API_VERSION_MINOR(v)) + "." + std::to_string(VK_API_VERSION_PATCH(v));
}

// What a graphics chip has of what the renderer needs. Compat: missing empty. Full: missingFull empty too.
struct DeviceSupport {
    std::string name;
    uint32_t apiVersion = 0;
    bool discrete = false;
    uint32_t queueFamily = 0;
    bool dynamicRendering = false, sync2 = false, bufferDeviceAddress = false;
    bool drawIndirectCount = false;                    // Vulkan 1.2
    bool descriptorIndexing = false;                   // Vulkan 1.2: what resource tables need of it
    bool extDynamicRendering = false, extSync2 = false;  // from extensions (Vulkan 1.2)
    std::vector<std::string> missing;      // for the Compat tier (then the device cannot be used at all)
    std::vector<std::string> missingFull;  // for the Full tier
};

// maxApi: the highest Vulkan version to use (ME_VULKAN_MAX_API). Below 1.2 the device is used as a
// plain Vulkan 1.1 device: no dynamic rendering or synchronization2 even when extensions have them.
DeviceSupport probeDevice(VkPhysicalDevice gpu, VkSurfaceKHR surface, uint32_t maxApi) {
    DeviceSupport s;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu, &props);
    props.apiVersion = std::min(props.apiVersion, maxApi);
    s.name = props.deviceName;
    s.apiVersion = props.apiVersion;
    s.discrete = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    if (props.apiVersion < VK_API_VERSION_1_1) {
        s.missing.push_back("Vulkan 1.1");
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
    if (props.apiVersion < VK_API_VERSION_1_2) {
        s.missingFull.push_back("Vulkan 1.2");
        return s;
    }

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
    s.dynamicRendering = core13 ? f13.dynamicRendering == VK_TRUE : extDynamicRendering && dynamicRendering.dynamicRendering == VK_TRUE;
    s.sync2 = core13 ? f13.synchronization2 == VK_TRUE : extSync2 && sync2.synchronization2 == VK_TRUE;
    s.extDynamicRendering = !core13 && s.dynamicRendering;
    s.extSync2 = !core13 && s.sync2;
    s.drawIndirectCount = f12.drawIndirectCount == VK_TRUE;
    s.descriptorIndexing = f12.runtimeDescriptorArray && f12.shaderSampledImageArrayNonUniformIndexing && f12.descriptorBindingPartiallyBound &&
                           f12.descriptorBindingSampledImageUpdateAfterBind && f12.descriptorBindingUpdateUnusedWhilePending &&
                           f12.descriptorBindingVariableDescriptorCount;
    s.bufferDeviceAddress = f12.bufferDeviceAddress == VK_TRUE;
    if (!s.dynamicRendering) s.missingFull.push_back(core13 ? "dynamic rendering" : VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);
    if (!s.sync2) s.missingFull.push_back(core13 ? "synchronization2" : VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
    if (!s.bufferDeviceAddress) s.missingFull.push_back("buffer device addresses");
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

    // The Vulkan library SDL loaded for the window (on macOS MoltenVK next to the executable, see
    // AppWindow::init): volk takes its entry point, so the surface and the instance come from one library.
    getInstanceProcAddr_ = reinterpret_cast<void*>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    const VkResult loaded = getInstanceProcAddr_ ? (volkInitializeCustom(reinterpret_cast<PFN_vkGetInstanceProcAddr>(getInstanceProcAddr_)), VK_SUCCESS)
                                                 : volkInitialize();
    if (loaded != VK_SUCCESS) {
        if (error) *error = "Vulkan is not installed on this computer (no Vulkan driver). " + std::string(kRequirement);
        return false;
    }
    if (const uint32_t v = volkGetInstanceVersion(); v < VK_API_VERSION_1_1) {
        if (error)
            *error = "Vulkan 1.1 or newer is required, this computer has Vulkan " + versionText(v) + ". " + kRequirement +
                     " Updating the graphics driver may help.";
        return false;
    }

    // --- instance
    Uint32 sdlExtCount = 0;
    const char* const* sdlExts = SDL_Vulkan_GetInstanceExtensions(&sdlExtCount);
    std::vector<const char*> extensions(sdlExts, sdlExts + sdlExtCount);
    std::vector<const char*> layers;
    // Debug labels and object names (graphics debuggers, the Frame Debugger's labels in them, readable
    // validation messages): VK_EXT_debug_utils when the loader has it.
    auto hasInstanceExtension = [](const char* name) {
        uint32_t n = 0;
        vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> props(n);
        vkEnumerateInstanceExtensionProperties(nullptr, &n, props.data());
        for (const VkExtensionProperties& p : props)
            if (std::strcmp(p.extensionName, name) == 0) return true;
        return false;
    };
    if ((settings_.validation || settings_.debugMarkers) && hasInstanceExtension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        debugUtils_ = true;
    }
    if (hasInstanceExtension(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME)) {  // HDR swapchains
        extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
        colorSpaces_ = true;
    }
    // asked for by what two device extensions need: fences for presents (holdPresents) and VK_EXT_full_screen_exclusive
    const bool surfaceQueries = hasInstanceExtension(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
    if (surfaceQueries) {
        extensions.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
        for (const char* name : {VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME, VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME})
            if (hasInstanceExtension(name)) {
                extensions.push_back(name);
                surfaceMaintenance_ = true;
                break;
            }
    }
    // MoltenVK (macOS) is a "portability" implementation: through a Vulkan loader it is listed only when
    // the instance asks for it, and devices must enable VK_KHR_portability_subset (below).
    bool portability = false;
    if (hasInstanceExtension(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        portability = true;
    }
    if (hasInstanceExtension(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME) && volkGetInstanceVersion() < VK_API_VERSION_1_1)
        extensions.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
    // packages with a graphics card vendor's library (upscalers, frame generation)
    std::vector<std::string> addonExtensions;
    for (VulkanAddon* addon : vulkanAddons()) addon->instanceExtensions(addonExtensions);
    for (const std::string& name : addonExtensions)
        if (std::none_of(extensions.begin(), extensions.end(), [&](const char* e) { return name == e; }) && hasInstanceExtension(name.c_str()))
            extensions.push_back(name.c_str());
    if (settings_.validation) {
        if (hasLayer("VK_LAYER_KHRONOS_validation")) {
            layers.push_back("VK_LAYER_KHRONOS_validation");
        } else {
            logWarn("validation requested but VK_LAYER_KHRONOS_validation is not installed (install the Vulkan SDK)");
            settings_.validation = false;
        }
    }

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Multi Engine";
    app.pEngineName = "Multi Engine";
    // The highest version the engine uses (a device may have less). ME_VULKAN_MAX_API=1.2 / 1.1 caps it,
    // to test the older paths on a newer driver (1.2: dynamic rendering and synchronization2 from KHR
    // extensions; 1.1: render passes and classic barriers, the Compat tier).
    uint32_t maxApi = VK_API_VERSION_1_3;
    if (const char* cap = SDL_getenv("ME_VULKAN_MAX_API"); cap && (std::strcmp(cap, "1.2") == 0 || std::strcmp(cap, "1.1") == 0)) {
        maxApi = cap[2] == '2' ? VK_API_VERSION_1_2 : VK_API_VERSION_1_1;
        logInfo("Vulkan: ME_VULKAN_MAX_API={}, devices are used as Vulkan {}", cap, cap);
    }
    app.apiVersion = maxApi;

    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    if (portability) ici.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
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

    // --- physical device: the Full tier when a device has everything for it (and it is not refused),
    // else the Compat tier; a discrete GPU before an integrated one
    uint32_t gpuCount = 0;
    vkEnumeratePhysicalDevices(instance_, &gpuCount, nullptr);
    std::vector<VkPhysicalDevice> gpus(gpuCount);
    vkEnumeratePhysicalDevices(instance_, &gpuCount, gpus.data());
    const bool allowFull = settings_.tier != rhi::TierChoice::Compat;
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
        if (!s.missingFull.empty()) {
            found += ": Compat only, missing ";
            for (size_t i = 0; i < s.missingFull.size(); ++i) found += (i ? ", " : "") + s.missingFull[i];
        }
        const bool full = allowFull && s.missingFull.empty();
        if (settings_.tier == rhi::TierChoice::Full && !full) continue;
        // --gpu=integrated: the card built into the CPU first (an editor in the background leaves the discrete one to
        // the user's game); the Full tier still counts most
        const bool preferred = settings_.gpuPreference == ContextSettings::GpuPreference::Integrated ? !s.discrete : s.discrete;
        const int score = (full ? 4 : 0) + (preferred ? 2 : 1);
        if (score > bestScore) {
            bestScore = score;
            gpu_ = candidate;
            chosen = std::move(s);
        }
    }
    if (!gpu_) {
        if (error)
            *error = std::string(settings_.tier == rhi::TierChoice::Full ? "no graphics card for the Full tier (--tier=full) was found. "
                                                                         : "no graphics card that can run the game was found. ") +
                     kRequirement + (found.empty() ? std::string("\nVulkan reports no graphics card at all.") : "\nFound:" + found) +
                     "\n\nUpdating the graphics driver may help.";
        return false;
    }
    queueFamily_ = chosen.queueFamily;
    gpuName_ = chosen.name;
    const bool full = allowFull && chosen.missingFull.empty();
    caps_.tier = full ? rhi::Tier::Full : rhi::Tier::Compat;
    if (full) caps_.tierReason = "the device has everything the Full tier needs";
    else if (!allowFull) caps_.tierReason = "Compat requested (" + (settings_.tierSource.empty() ? std::string("TierChoice::Compat") : settings_.tierSource) + ")";
    else {
        caps_.tierReason = "missing for the Full tier: ";
        for (size_t i = 0; i < chosen.missingFull.size(); ++i) caps_.tierReason += (i ? ", " : "") + chosen.missingFull[i];
    }
    apiVersion_ = chosen.apiVersion >= VK_API_VERSION_1_3   ? VK_API_VERSION_1_3
                  : chosen.apiVersion >= VK_API_VERSION_1_2 ? VK_API_VERSION_1_2
                                                            : VK_API_VERSION_1_1;
    // Compat on a device that has them still uses dynamic rendering and synchronization2 (the same
    // commands as Full); without them the backend makes render passes and classic barriers.
    useDynamicRendering_ = chosen.dynamicRendering;
    useSync2_ = chosen.sync2;
    if (const char* legacy = SDL_getenv("ME_VULKAN_LEGACY"); legacy && legacy[0] == '1') {  // tests: the 1.1 paths on any device
        useDynamicRendering_ = useSync2_ = false;
        if (full) {
            caps_.tier = rhi::Tier::Compat;
            caps_.tierReason = "ME_VULKAN_LEGACY=1";
        }
    }

    // --- logical device with the features the renderer is built on
    const float priorities[8] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = queueFamily_;
    qci.queueCount = 1;
    qci.pQueuePriorities = priorities;

    std::vector<const char*> deviceExtensions = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    std::vector<VkExtensionProperties> available;
    {
        // optional: memory budgets (performance statistics, the profiler's memory) and timestamps
        // calibrated against the CPU clock (the profiler's GPU track)
        uint32_t count = 0;
        vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &count, nullptr);
        available.resize(count);
        vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &count, available.data());
        auto has = [&](const char* name) {
            for (const VkExtensionProperties& e : available)
                if (std::strcmp(e.extensionName, name) == 0) return true;
            return false;
        };
        if (apiVersion_ >= VK_API_VERSION_1_1 && has(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) {
            deviceExtensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
            memoryBudget_ = true;
        }
        // what the driver knows when the device is lost (rhi::diagnostics): only queried then
        if (has(VK_EXT_DEVICE_FAULT_EXTENSION_NAME) && vkGetPhysicalDeviceFeatures2) {
            VkPhysicalDeviceFaultFeaturesEXT fault{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
            VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            query.pNext = &fault;
            vkGetPhysicalDeviceFeatures2(gpu_, &query);
            if (fault.deviceFault) {
                deviceExtensions.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
                deviceFault_ = true;
            }
        }
        // a portability implementation (MoltenVK) must have it enabled when it lists it
        if (colorSpaces_ && has(VK_EXT_HDR_METADATA_EXTENSION_NAME)) {
            deviceExtensions.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);
            hdrMetadata_ = true;
        }
#ifdef _WIN32
        if (surfaceQueries && has(VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME)) {
            deviceExtensions.push_back(VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME);
            fullScreenControl_ = true;
        }
#endif
        if (has("VK_KHR_portability_subset")) deviceExtensions.push_back("VK_KHR_portability_subset");
        if (has(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)) {
            deviceExtensions.push_back(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
            calibratedTimestamps_ = true;
            calibratedKhr_ = true;
        } else if (has(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)) {
            deviceExtensions.push_back(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
            calibratedTimestamps_ = true;
        }
    }
    // Waiting for a present (holdPresents): optional, chained below
    VkPhysicalDevicePresentIdFeaturesKHR presentIdFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
    VkPhysicalDevicePresentWaitFeaturesKHR presentWaitFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR presentFenceFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR};
    if (vkGetPhysicalDeviceFeatures2) {
        const auto offered = [&](const char* name) {
            return std::any_of(available.begin(), available.end(), [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; });
        };
        const auto supports = [&](auto& feature) {
            VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            query.pNext = &feature;
            vkGetPhysicalDeviceFeatures2(gpu_, &query);
            feature.pNext = nullptr;
        };
        if (offered(VK_KHR_PRESENT_ID_EXTENSION_NAME) && offered(VK_KHR_PRESENT_WAIT_EXTENSION_NAME)) {
            supports(presentIdFeatures);
            supports(presentWaitFeatures);
            presentWait_ = presentIdFeatures.presentId && presentWaitFeatures.presentWait;
            if (presentWait_) deviceExtensions.insert(deviceExtensions.end(), {VK_KHR_PRESENT_ID_EXTENSION_NAME, VK_KHR_PRESENT_WAIT_EXTENSION_NAME});
        }
        for (const char* name : {VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME})
            if (surfaceMaintenance_ && !presentFences_ && offered(name)) {
                supports(presentFenceFeatures);
                presentFences_ = presentFenceFeatures.swapchainMaintenance1;
                if (presentFences_) deviceExtensions.push_back(name);
            }
    }
    VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};  // only with add-ons
    // Ray queries (docs/design/ray-tracing.md): optional, Full tier only (they need buffer device addresses).
    VkPhysicalDeviceAccelerationStructureFeaturesKHR accelerationFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    rayQueryFeatures.pNext = &accelerationFeatures;
    if (caps_.tier != rhi::Tier::Full) caps_.rayQueryReason = "not in the Compat tier";
    else {
        uint32_t count = 0;
        vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> available(count);
        vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &count, available.data());
        const char* const needed[] = {VK_KHR_RAY_QUERY_EXTENSION_NAME, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
        for (const char* name : needed)
            if (std::none_of(available.begin(), available.end(), [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; }))
                caps_.rayQueryReason += (caps_.rayQueryReason.empty() ? "no " : ", ") + std::string(name);
        if (caps_.rayQueryReason.empty()) {
            VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            query.pNext = &rayQueryFeatures;
            vkGetPhysicalDeviceFeatures2(gpu_, &query);
            caps_.rayQuery = rayQueryFeatures.rayQuery && accelerationFeatures.accelerationStructure;
            caps_.rayQueryReason = caps_.rayQuery ? "the device has VK_KHR_ray_query" : "the driver has VK_KHR_ray_query turned off";
        }
        if (caps_.rayQuery) {
            deviceExtensions.insert(deviceExtensions.end(), std::begin(needed), std::end(needed));
            accelerationFeatures.accelerationStructureCaptureReplay = accelerationFeatures.accelerationStructureIndirectBuild = VK_FALSE;
            accelerationFeatures.accelerationStructureHostCommands = accelerationFeatures.descriptorBindingAccelerationStructureUpdateAfterBind = VK_FALSE;
        }
    }
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.dynamicRendering = useDynamicRendering_ ? VK_TRUE : VK_FALSE;
    f13.synchronization2 = useSync2_ ? VK_TRUE : VK_FALSE;
    VkPhysicalDeviceDynamicRenderingFeaturesKHR dynamicRendering{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR};
    dynamicRendering.dynamicRendering = VK_TRUE;
    VkPhysicalDeviceSynchronization2FeaturesKHR sync2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES_KHR};
    sync2.synchronization2 = VK_TRUE;
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    if (apiVersion_ >= VK_API_VERSION_1_2) {
        features.pNext = &f12;
        if (apiVersion_ >= VK_API_VERSION_1_3) {
            f12.pNext = &f13;
        } else {  // Vulkan 1.2: the same features from extensions
            void** next = &f12.pNext;
            if (useDynamicRendering_ && chosen.extDynamicRendering) {
                deviceExtensions.push_back(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);
                *next = &dynamicRendering;
                next = &dynamicRendering.pNext;
            }
            if (useSync2_ && chosen.extSync2) {
                deviceExtensions.push_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
                *next = &sync2;
            }
        }
        // Buffer device addresses (Full): VFX Graph's Position: Mesh reads a mesh's vertices through a pointer.
        // Timeline semaphores are not used by the renderer (docs/design/rhi.md).
        f12.bufferDeviceAddress = caps_.tier == rhi::Tier::Full ? VK_TRUE : VK_FALSE;
        // GPU culling: how many of its draws are not empty is counted on the GPU
        f12.drawIndirectCount = chosen.drawIndirectCount ? VK_TRUE : VK_FALSE;
        // resource tables: the textures of all materials in one array, so that one draw can use many of them
        if (chosen.descriptorIndexing && caps_.tier == rhi::Tier::Full) {
            f12.runtimeDescriptorArray = f12.shaderSampledImageArrayNonUniformIndexing = f12.descriptorBindingPartiallyBound = VK_TRUE;
            f12.descriptorBindingSampledImageUpdateAfterBind = f12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
            f12.descriptorBindingVariableDescriptorCount = VK_TRUE;
        }
    }
    // Optional core features: depth clamp keeps shadow casters behind a cascade's near plane.
    VkPhysicalDeviceFeatures supported{};
    vkGetPhysicalDeviceFeatures(gpu_, &supported);
    features.features.depthClamp = supported.depthClamp;
    features.features.imageCubeArray = supported.imageCubeArray;  // reflection probes (every desktop GPU)
    // 64-bit integers in shaders: buffer device addresses (VFX Graph: sampling meshes' vertices)
    features.features.shaderInt64 = caps_.tier == rhi::Tier::Full ? supported.shaderInt64 : VK_FALSE;
    // GPU culling (me.render.universal): indirect draws of instanced batches, several per call
    features.features.drawIndirectFirstInstance = supported.drawIndirectFirstInstance;
    features.features.multiDrawIndirect = supported.multiDrawIndirect;
    features.features.samplerAnisotropy = supported.samplerAnisotropy;  // (the limit is 1 without it)
    // compressed textures: every desktop GPU; without it textures are unpacked while they load
    features.features.textureCompressionBC = supported.textureCompressionBC;

    VkPhysicalDeviceFaultFeaturesEXT faultFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    if (deviceFault_) {
        faultFeatures.deviceFault = VK_TRUE;
        faultFeatures.pNext = features.pNext;
        features.pNext = &faultFeatures;
    }
    if (presentWait_) {
        presentIdFeatures.pNext = &presentWaitFeatures;
        presentWaitFeatures.pNext = features.pNext;
        features.pNext = &presentIdFeatures;
    }
    if (presentFences_) {
        presentFenceFeatures.pNext = features.pNext;
        features.pNext = &presentFenceFeatures;
    }
    if (caps_.rayQuery) {
        accelerationFeatures.pNext = features.pNext;
        features.pNext = &rayQueryFeatures;
    }
    // packages with a vendor's library: their extensions, features and queues
    std::vector<VkDeviceQueueCreateInfo> queueInfos = {qci};
    if (!vulkanAddons().empty() && apiVersion_ >= VK_API_VERSION_1_2) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(gpu_, &props);
        VulkanDeviceRequest request;
        request.instance = instance_;
        request.gpu = gpu_;
        request.vendorId = props.vendorID;
        request.apiVersion = apiVersion_;
        request.features = &features;
        request.enable = [&](const char* name) {
            for (const char* e : deviceExtensions)
                if (std::strcmp(e, name) == 0) return true;
            for (const VkExtensionProperties& e : available)
                if (std::strcmp(e.extensionName, name) == 0) {
                    deviceExtensions.push_back(e.extensionName);
                    return true;
                }
            return false;
        };
        // What these libraries' compute shaders look for and use when the card has it (half floats, wide waves, ...).
        VkPhysicalDeviceVulkan13Features has13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceVulkan12Features has12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceVulkan11Features has11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
        VkPhysicalDeviceFeatures2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        all.pNext = &has11;
        has11.pNext = &has12;
        if (apiVersion_ >= VK_API_VERSION_1_3) has12.pNext = &has13;
        vkGetPhysicalDeviceFeatures2(gpu_, &all);
        f11.storageBuffer16BitAccess = has11.storageBuffer16BitAccess;
        f11.uniformAndStorageBuffer16BitAccess = has11.uniformAndStorageBuffer16BitAccess;
        f12.shaderFloat16 = has12.shaderFloat16;
        f12.shaderInt8 = has12.shaderInt8;
        f12.storageBuffer8BitAccess = has12.storageBuffer8BitAccess;
        f12.uniformAndStorageBuffer8BitAccess = has12.uniformAndStorageBuffer8BitAccess;
        f12.timelineSemaphore = has12.timelineSemaphore;
        f12.descriptorIndexing = has12.descriptorIndexing;
        f12.shaderStorageBufferArrayNonUniformIndexing = has12.shaderStorageBufferArrayNonUniformIndexing;
        f12.shaderSubgroupExtendedTypes = has12.shaderSubgroupExtendedTypes;
        f12.scalarBlockLayout = has12.scalarBlockLayout;
        f12.vulkanMemoryModel = has12.vulkanMemoryModel;
        f12.vulkanMemoryModelDeviceScope = has12.vulkanMemoryModelDeviceScope;
        f13.subgroupSizeControl = has13.subgroupSizeControl;
        f13.computeFullSubgroups = has13.computeFullSubgroups;
        f13.shaderIntegerDotProduct = has13.shaderIntegerDotProduct;
        features.features.shaderInt16 = supported.shaderInt16;
        features.features.shaderStorageImageWriteWithoutFormat = supported.shaderStorageImageWriteWithoutFormat;
        features.features.shaderStorageImageReadWithoutFormat = supported.shaderStorageImageReadWithoutFormat;
        features.features.shaderStorageImageExtendedFormats = supported.shaderStorageImageExtendedFormats;
        f11.pNext = features.pNext;
        features.pNext = &f11;
        for (VulkanAddon* addon : vulkanAddons()) addon->requestDevice(request);

        if (request.extraQueues) {
            uint32_t n = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(gpu_, &n, nullptr);
            std::vector<VkQueueFamilyProperties> families(n);
            vkGetPhysicalDeviceQueueFamilyProperties(gpu_, &n, families.data());
            queueInfos.clear();
            for (uint32_t family = 0; family < n; ++family) {
                const VkQueueFlags flags = families[family].queueFlags;
                const bool ours = family == queueFamily_;
                // (video and optical flow queues are of no use here)
                if (!ours && !(flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT))) continue;
                VkDeviceQueueCreateInfo info = qci;
                info.queueFamilyIndex = family;
                info.queueCount = std::min(families[family].queueCount, ours ? 4u : 2u);
                queueInfos.push_back(info);
                VkBool32 present = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(gpu_, family, surface_, &present);
                for (uint32_t i = ours ? 1 : 0; i < info.queueCount; ++i) extraQueues_.push_back({VK_NULL_HANDLE, family, i, flags, present == VK_TRUE});
            }
        }
    }
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &features;
    dci.queueCreateInfoCount = static_cast<uint32_t>(queueInfos.size());
    dci.pQueueCreateInfos = queueInfos.data();
    dci.enabledExtensionCount = static_cast<uint32_t>(deviceExtensions.size());
    dci.ppEnabledExtensionNames = deviceExtensions.data();
    if (!check(vkCreateDevice(gpu_, &dci, nullptr, &device_), "vkCreateDevice", error)) return false;
    volkLoadDevice(device_);
    aliasVulkanFunctions();
    vkGetDeviceQueue(device_, queueFamily_, 0, &queue_);
    for (ExtraQueue& q : extraQueues_) vkGetDeviceQueue(device_, q.family, q.index, &q.queue);

    // --- memory allocator
    VmaVulkanFunctions vmaFns{};
    vmaFns.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    vmaFns.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo aci{};
    if (caps_.tier == rhi::Tier::Full) aci.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    if (memoryBudget_) aci.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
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
        vkAllocateCommandBuffers(device_, &cai, &f.targetCmd);
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        vkCreateFence(device_, &fci, nullptr, &f.inFlight);
        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vkCreateSemaphore(device_, &sci, nullptr, &f.imageAcquired);
    }
    frameIndex_ = kFramesInFlight - 1;  // the first beginFrame() moves to slot 0
    {
        uint32_t families = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(gpu_, &families, nullptr);
        std::vector<VkQueueFamilyProperties> family(families);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu_, &families, family.data());
        if (const uint32_t bits = family[queueFamily_].timestampValidBits; bits != 0) {
            stampMask_ = bits >= 64 ? UINT64_MAX : (uint64_t{1} << bits) - 1;
            VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qi.queryCount = kFramesInFlight * kFrameStamps;
            if (vkCreateQueryPool(device_, &qi, nullptr, &frameStamps_) != VK_SUCCESS) frameStamps_ = VK_NULL_HANDLE;  // no GPU times then
        }
    }

    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pci.queueFamilyIndex = queueFamily_;
    vkCreateCommandPool(device_, &pci, nullptr, &immediatePool_);
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    vkCreateFence(device_, &fci, nullptr, &immediateFence_);
    for (VkFence& f : presentFence_) vkCreateFence(device_, &fci, nullptr, &f);

    caps_.depthClamp = supported.depthClamp == VK_TRUE;
    caps_.indirectFirstInstance = supported.drawIndirectFirstInstance == VK_TRUE;
    caps_.multiDrawIndirect = supported.multiDrawIndirect == VK_TRUE;
    caps_.textureCompressionBC = supported.textureCompressionBC == VK_TRUE;
    caps_.drawIndirectCount = apiVersion_ >= VK_API_VERSION_1_2 && chosen.drawIndirectCount && caps_.multiDrawIndirect && vkCmdDrawIndexedIndirectCount;
    caps_.apiVersion = "Vulkan " + versionText(chosen.apiVersion);
    fillCaps(supported.shaderInt64 == VK_TRUE, chosen.descriptorIndexing && caps_.tier == rhi::Tier::Full);
    caps_.debugMarkers = debugUtils_ && vkCmdBeginDebugUtilsLabelEXT && vkSetDebugUtilsObjectNameEXT;
    caps_.frameCapture = settings_.frameCapture;
    caps_.frameCaptureReplay = settings_.frameCapture;
    // pipelines: compiled on the pipeline threads when asked, through one persistent cache
    caps_.backgroundPipelines = true;
    creationFeedback_ = apiVersion_ >= VK_API_VERSION_1_3;  // VkPipelineCreationFeedback is core in 1.3
    caps_.pipelineFeedback = creationFeedback_;
    setPipelineThreads(settings_.pipelineCache.threads);
    loadPipelineCache();
    if (!createSwapchain(error)) return false;
    logInfo("Vulkan: {} (Vulkan {}, tier {}: {}; {}, {}; ray tracing {}: {}; validation {})", gpuName_, versionText(chosen.apiVersion), rhi::tierName(caps_.tier),
            caps_.tierReason, useDynamicRendering_ ? "dynamic rendering" : "render passes", useSync2_ ? "synchronization2" : "classic barriers",
            caps_.rayQuery ? "on" : "off", caps_.rayQueryReason,
            settings_.validation ? "on" : "off");
    addonsTold_ = vulkanAddons();
    for (VulkanAddon* addon : addonsTold_) addon->deviceCreated(*this);
    return true;
}

// The frame generator takes over presenting (or gives it back): the swapchain is made again through it.
void VulkanContext::setFrameGenerator(VulkanFrameGenerator* generator) {
    if (generator == nextGenerator_) return;
    nextGenerator_ = generator;
    swapchainDirty_ = true;
}

// The generator that made the swapchain presents on threads and queues of its own: they stop first.
void VulkanContext::idle() {
    if (generator_) generator_->waitIdle(*this);
    sendAsync();  // (what a held list uses may be destroyed after this)
    std::unique_lock lock(queueMutex_);
    const VkResult r = vkDeviceWaitIdle(device_);
    lock.unlock();
    checkLost(r, "waiting for the GPU");
}

// ---------------------------------------------------------------- HDR (docs/design/hdr-output.md)

namespace {
// The surface format of an encoding.
struct HdrFormat {
    HdrOutput output;
    VkFormat format;
    VkColorSpaceKHR space;
};
constexpr HdrFormat kHdrFormats[] = {{HdrOutput::Hdr10, VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT},
                                     {HdrOutput::ScRgb, VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT}};
}  // namespace

std::vector<VkSurfaceFormatKHR> VulkanContext::surfaceFormats() {
    uint32_t count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surface_, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surface_, &count, formats.data());
    formats.resize(count);
    hdrOutputs_ = 0;
    if (colorSpaces_ && useDynamicRendering_)  // (without it the UI's pipeline is made for one render pass)
        for (const HdrFormat& h : kHdrFormats)
            for (const VkSurfaceFormatKHR& f : formats)
                if (f.format == h.format && f.colorSpace == h.space) hdrOutputs_ |= 1u << static_cast<uint32_t>(h.output);
    return formats;
}

uint32_t VulkanContext::hdrOutputs(bool refresh) {
    if (refresh && surface_) surfaceFormats();
    return hdrOutputs_;
}

void VulkanContext::setHdrOutput(HdrOutput output, float peak, float paperWhite) {
    if (output != nextHdr_) {
        nextHdr_ = output;
        swapchainDirty_ = true;
        FrameGeneration::instance().retry();
    }
    if (peak == hdrPeak_ && paperWhite == hdrPaper_) return;
    hdrPeak_ = peak;
    hdrPaper_ = paperWhite;
    if (!swapchainDirty_) sendHdrMetadata();
}

// What the picture was made for: a display that cannot show it all fits it into what it can.
void VulkanContext::sendHdrMetadata() {
    if (!hdrMetadata_ || !swapchain_ || hdrOutput_ == HdrOutput::Off) return;
    VkHdrMetadataEXT m{VK_STRUCTURE_TYPE_HDR_METADATA_EXT};
    m.displayPrimaryRed = {0.708f, 0.292f};  // Rec.2020
    m.displayPrimaryGreen = {0.170f, 0.797f};
    m.displayPrimaryBlue = {0.131f, 0.046f};
    m.whitePoint = {0.3127f, 0.3290f};
    m.maxLuminance = m.maxContentLightLevel = hdrPeak_;
    m.minLuminance = 0.0f;
    m.maxFrameAverageLightLevel = std::min(hdrPaper_, hdrPeak_);
    if (generator_) generator_->setHdrMetadata(*this, swapchain_, m);
    else vkSetHdrMetadataEXT(device_, 1, &swapchain_, &m);
}

bool VulkanContext::createSwapchain(std::string* error) {
    if (surfaceLost_) {  // the window is still there: a new surface for it
        if (surface_) SDL_Vulkan_DestroySurface(instance_, surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
        if (!SDL_Vulkan_CreateSurface(window_, instance_, nullptr, &surface_)) {
            if (error) *error = std::string("SDL_Vulkan_CreateSurface: ") + SDL_GetError();
            return false;
        }
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(gpu_, queueFamily_, surface_, &present);
        if (!present) {
            if (error) *error = "the graphics card no longer shows pictures in this window";
            return false;
        }
        surfaceLost_ = false;
        logInfo("Vulkan: the window got a new surface");
    }
    VkSurfaceCapabilitiesKHR caps{};
    if (const VkResult r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu_, surface_, &caps); r != VK_SUCCESS) {
        surfaceLost_ = r == VK_ERROR_SURFACE_LOST_KHR;
        return check(r, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", error);
    }

    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent.width = std::clamp<uint32_t>(static_cast<uint32_t>(w), caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp<uint32_t>(static_cast<uint32_t>(h), caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0) return false;  // minimized

    const std::vector<VkSurfaceFormatKHR> formats = surfaceFormats();
    if (formats.empty()) {
        if (error) *error = "the window's surface has no picture formats";
        return false;
    }
    VkSurfaceFormatKHR chosen = formats[0];
    for (auto& f : formats)  // UNORM: the editor UI and scene shader produce display-ready colors
        if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = f;
            break;
        }
    sdrFormat_ = chosen.format;
    const VkSurfaceFormatKHR sdr = chosen;
    HdrOutput hdr = HdrOutput::Off;
    for (const HdrFormat& h : kHdrFormats)
        if (h.output == nextHdr_ && (hdrOutputs_ & (1u << static_cast<uint32_t>(h.output)))) {
            chosen = {h.format, h.space};
            hdr = h.output;
        }

    uint32_t modeCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_, surface_, &modeCount, nullptr);
    std::vector<VkPresentModeKHR> modes(modeCount);
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_, surface_, &modeCount, modes.data());
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;  // always available, = vsync
    // Without vsync: immediate before mailbox, although it may tear. Mailbox never tears, but on NVIDIA (616.92, Windows 11) it
    // blocks vkAcquireNextImageKHR for a whole GPU frame in every third frame, with any number of images: the GPU finished a
    // frame every 17 ms while the game's frames, and so its time steps, went 1, 18, 33 ms, which looks like stutter.
    if (!settings_.vsync)
        for (const VkPresentModeKHR wanted : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR})
            if (std::find(modes.begin(), modes.end(), wanted) != modes.end()) {
                presentMode = wanted;
                break;
            }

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
    generator_ = nextGenerator_;
    if (generator_) {
        std::string why;
        if (const VkResult r = generator_->createSwapchain(*this, sci, &swapchain_, &why); r != VK_SUCCESS || !swapchain_) {
            // presented the plain way: the game goes on without the generated frames
            VulkanFrameGenerator* failed = generator_;
            generator_ = nextGenerator_ = nullptr;
            swapchain_ = VK_NULL_HANDLE;
            FrameGeneration::instance().failed(failed, why.empty() ? std::string("its swapchain: ") + resultName(r) : why);
        }
    }
    FrameGeneration::instance().setActive(generator_);
#ifdef _WIN32
    // A window without a frame over the whole display: left alone, drivers take the display for themselves, as in exclusive
    // full screen. After a quick Alt+Tab the last picture then stays on the display while the game goes on behind it.
    // Exclusive full screen stays what the player chose it for. (Frame generators make swapchains of their own.)
    VkSurfaceFullScreenExclusiveInfoEXT exclusive{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT};
    exclusive.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT;
    const bool chosenExclusive = (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) && SDL_GetWindowFullscreenMode(window_);
    if (fullScreenControl_ && !chosenExclusive) sci.pNext = &exclusive;
#endif
    if (!generator_ && hdr != HdrOutput::Off) {
        if (const VkResult r = vkCreateSwapchainKHR(device_, &sci, nullptr, &swapchain_); r != VK_SUCCESS) {  // the picture goes on without HDR
            logWarn("HDR: the window cannot be shown in {}: {}", hdrOutputName(hdr), resultName(r));
            hdrFailed_ = hdr;
            hdrFailure_ = std::string("the graphics driver did not make the window's HDR images (") + resultName(r) + ")";
            swapchain_ = VK_NULL_HANDLE;
            hdr = nextHdr_ = HdrOutput::Off;
            chosen = sdr;
            sci.imageFormat = chosen.format;
            sci.imageColorSpace = chosen.colorSpace;
        }
    }
    if (!generator_ && !swapchain_)
        if (const VkResult r = vkCreateSwapchainKHR(device_, &sci, nullptr, &swapchain_); r != VK_SUCCESS) {
            swapchain_ = VK_NULL_HANDLE;
            surfaceLost_ = r == VK_ERROR_SURFACE_LOST_KHR;
            return check(r, "vkCreateSwapchainKHR", error);
        }
    if (hdr != hdrOutput_) logInfo("HDR: {}", hdr == HdrOutput::Off ? "off" : hdrOutputName(hdr));
    hdrOutput_ = hdr;
    sendHdrMetadata();

    swapchainFormat_ = chosen.format;
    swapchainExtent_ = extent;
    uint32_t count = 0;
    auto images = [&](VkImage* out) {
        return generator_ ? generator_->swapchainImages(*this, swapchain_, &count, out) : vkGetSwapchainImagesKHR(device_, swapchain_, &count, out);
    };
    images(nullptr);
    swapchainImages_.resize(count);
    images(swapchainImages_.data());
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
    if (!useDynamicRendering_) {
        if (!swapchainPass_) {  // the UI pass: clear, draw, store; layouts done by the frame's barriers
            VkAttachmentDescription att{};
            att.format = swapchainFormat_;
            att.samples = VK_SAMPLE_COUNT_1_BIT;
            att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            att.initialLayout = att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            const VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkSubpassDescription sub{};
            sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            sub.colorAttachmentCount = 1;
            sub.pColorAttachments = &ref;
            VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            rp.attachmentCount = 1;
            rp.pAttachments = &att;
            rp.subpassCount = 1;
            rp.pSubpasses = &sub;
            if (!check(vkCreateRenderPass(device_, &rp, nullptr, &swapchainPass_), "vkCreateRenderPass (swapchain)", error)) return false;
        }
        swapchainFramebuffers_.resize(count);
        for (uint32_t i = 0; i < count; ++i) {
            VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fb.renderPass = swapchainPass_;
            fb.attachmentCount = 1;
            fb.pAttachments = &swapchainViews_[i];
            fb.width = extent.width;
            fb.height = extent.height;
            fb.layers = 1;
            vkCreateFramebuffer(device_, &fb, nullptr, &swapchainFramebuffers_[i]);
        }
    }
    swapchainDirty_ = false;
    return true;
}

void VulkanContext::beginColorPass(VkCommandBuffer cmd, VkImageView view, VkExtent2D extent, const float clear[4]) {
    targetView_ = view;
    targetExtent_ = extent;
    beginSwapchainPass(cmd, clear);
}

void VulkanContext::beginSwapchainPass(VkCommandBuffer cmd, const float clear[4]) {
    if (useDynamicRendering_) {
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = targetView_;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        std::memcpy(color.clearValue.color.float32, clear, sizeof(float) * 4);
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, targetExtent_};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        return;
    }
    VkClearValue value{};
    std::memcpy(value.color.float32, clear, sizeof(float) * 4);
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = swapchainPass_;
    bi.framebuffer = targetFramebuffer_;
    bi.renderArea = {{0, 0}, targetExtent_};
    bi.clearValueCount = 1;
    bi.pClearValues = &value;
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
}

void VulkanContext::endSwapchainPass(VkCommandBuffer cmd) {
    if (useDynamicRendering_) vkCmdEndRendering(cmd);
    else vkCmdEndRenderPass(cmd);
}

void VulkanContext::destroySwapchain() {
    for (uint32_t i = 0; i < kFramesInFlight; ++i) {  // (they belong to its presents)
        if (!presentFenceUsed_[i]) continue;
        if (vkWaitForFences(device_, 1, &presentFence_[i], VK_TRUE, 1'000'000'000) == VK_SUCCESS) {
            vkResetFences(device_, 1, &presentFence_[i]);
            presentFenceUsed_[i] = false;
        }
    }
    presentId_ = 0;
    presentPending_ = false;
    presentLate_ = 0;
    for (VkFramebuffer fb : swapchainFramebuffers_) vkDestroyFramebuffer(device_, fb, nullptr);
    swapchainFramebuffers_.clear();
    for (VkImageView v : swapchainViews_) vkDestroyImageView(device_, v, nullptr);
    for (VkSemaphore s : renderFinished_) vkDestroySemaphore(device_, s, nullptr);
    swapchainViews_.clear();
    renderFinished_.clear();
    swapchainImages_.clear();
    if (swapchain_ && generator_) generator_->destroySwapchain(*this, swapchain_);
    else if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
    generator_ = nullptr;
    FrameGeneration::instance().setActive(nullptr);
}

bool VulkanContext::rebuildSwapchain() {
    idle();
    destroySwapchain();
    std::string error;
    if (!createSwapchain(&error)) {
        if (!error.empty() && error != swapchainError_) logError("swapchain: {}", error);  // (tried every frame: said once)
        swapchainError_ = error;
        swapchainDirty_ = true;  // try again next frame (e.g. still minimized)
        return false;
    }
    swapchainError_.clear();
    return true;
}

bool VulkanContext::holdPresents(const WindowBackend::PresentHolding& holding) {
    using Hold = WindowBackend::PresentHold;
    const Hold how = holding.how;
    if ((how == Hold::Shown && !presentWait_) || (how == Hold::Released && !presentFences_)) return false;
    if (how != presentHold_) {
        presentHold_ = how;
        presentPending_ = false;
        presentLate_ = 0;
    }
    presentParts_ = holding.parts;
    presentPauseUs_ = holding.pauseUs;
    return true;
}

// The frame before is drawn; its present may still have to get to the GPU. Without this a game that is ready at once submits
// before it does, and the picture is shown only after the next frame: two at once, then none for two frames.
void VulkanContext::waitForPresent() {
    using Hold = WindowBackend::PresentHold;
    constexpr uint64_t kLongest = 8'000'000;  // a picture nobody sees (a covered window) may never be reported
    constexpr uint32_t kGiveUp = 8;
    if (!presentPending_ || presentLate_ >= kGiveUp) return;
    presentPending_ = false;
    ME_PROFILE_WAIT("Wait for the present (before the submit)");
    const uint32_t before = (frameIndex_ + kFramesInFlight - 1) % kFramesInFlight;
    VkResult r = VK_SUCCESS;
    if (presentHold_ == Hold::Shown) r = vkWaitForPresentKHR(device_, swapchain_, presentId_, kLongest);
    else if (presentHold_ == Hold::Released) r = vkWaitForFences(device_, 1, &presentFence_[before], VK_TRUE, kLongest);
    else if (presentHold_ == Hold::Pause) SDL_DelayPrecise(presentPauseUs_ * uint64_t{1000});
    if (r == VK_ERROR_DEVICE_LOST) checkLost(r, "waiting for a present");
    presentLate_ = r == VK_TIMEOUT ? presentLate_ + 1 : 0;
    if (presentLate_ == kGiveUp) logInfo("Vulkan: presents are not reported in time, frames no longer wait for them");
}

double VulkanContext::waitForFrame() {
    ME_PROFILE_WAIT("Wait for GPU");  // the frame that used the next slot (kFramesInFlight ago)
    const auto t0 = std::chrono::steady_clock::now();
    if (const VkResult w = vkWaitForFences(device_, 1, &frames_[(frameIndex_ + 1) % kFramesInFlight].inFlight, VK_TRUE, UINT64_MAX); w != VK_SUCCESS) {
        logError("Vulkan: waiting for a frame failed: {}", resultName(w));
        checkLost(w, "waiting for a frame");
    }
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// The time after everything recorded so far. AllCommands also for the first one: it then waits for the frame before, so
// what that frame still draws does not count as this one's work.
void VulkanContext::stampFrame(VkCommandBuffer cmd, const FrameData& f, uint32_t stamp) {
    if (!frameStamps_) return;
    const uint32_t first = static_cast<uint32_t>(&f - frames_) * kFrameStamps;
    if (stamp == 0) vkCmdResetQueryPool(cmd, frameStamps_, first, kFrameStamps);
    // the third one comes after the wait for the window's image, which holds back the color output only
    const bool target = stamp == 2;
    if (useSync2_)
        vkCmdWriteTimestamp2(cmd, target ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, frameStamps_, first + stamp);
    else
        vkCmdWriteTimestamp(cmd, target ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, frameStamps_, first + stamp);
}

// The times of the frame that used this slot before; its fence was waited for.
void VulkanContext::readFrameStamps(FrameData& f) {
    frameTimes_.gpuFrame = UINT64_MAX;
    const uint64_t frame = std::exchange(f.timed, UINT64_MAX);
    if (frame == UINT64_MAX || !frameStamps_) return;
    uint64_t t[kFrameStamps] = {};
    const uint32_t slot = static_cast<uint32_t>(&f - frames_);
    if (vkGetQueryPoolResults(device_, frameStamps_, slot * kFrameStamps, kFrameStamps, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
    const auto ms = [&](uint64_t from, uint64_t to) {  // (either sign; the counter may start over)
        const uint64_t d = (to - from) & stampMask_;
        const bool back = d > stampMask_ / 2;
        return (back ? -static_cast<double>((from - to) & stampMask_) : static_cast<double>(d)) * caps_.timestampPeriodNs * 1e-6;
    };
    const bool follows = lastEndFrame_ != UINT64_MAX && lastEndFrame_ + 1 == frame;
    frameTimes_.gpuFrame = frame;
    frameTimes_.gpuTargetMs = std::max(ms(t[2], t[3]), 0.0);
    frameTimes_.gpuMs = std::max(ms(t[0], t[1]), 0.0) + frameTimes_.gpuTargetMs;
    frameTimes_.gpuIntervalMs = follows ? std::max(ms(lastEnd_, t[3]), 0.0) : 0.0;
    lastEnd_ = t[3];
    lastEndFrame_ = frame;
    // the clocks drift apart by some millionths, so a pair of them is good for a few seconds
    if (clockSampleIn_-- <= 0) {
        clockSampleIn_ = 240;
        uint64_t gpuNs = 0;
        int64_t cpuNs = 0;
        gpuClockKnown_ = calibrateTimestamps(gpuNs, cpuNs);
        if (gpuClockKnown_) gpuClockOffset_ = cpuNs - static_cast<int64_t>(gpuNs);
    }
    frameTimes_.gpuQueueMs = -1;
    if (gpuClockKnown_ && submitTimes_[slot] != 0) {
        const int64_t began = static_cast<int64_t>(static_cast<double>(t[0]) * caps_.timestampPeriodNs) + gpuClockOffset_;
        frameTimes_.gpuQueueMs = std::max(static_cast<double>(began - submitTimes_[slot]) * 1e-6, 0.0);
    }
}

bool VulkanContext::beginFrame(Frame& out) {
    if (offscreen_ && !ensureOffscreenTarget()) return false;
    if (!offscreen_ && (swapchainDirty_ || !swapchain_)) {
        if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) return false;
        if (!rebuildSwapchain()) return false;
    }

    const uint32_t slot = (frameIndex_ + 1) % kFramesInFlight;
    FrameData& f = frames_[slot];
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point a) { return std::chrono::duration<double, std::milli>(Clock::now() - a).count(); };
    {
        ME_PROFILE_WAIT("Wait for GPU");  // the frame that used this slot (kFramesInFlight ago)
        const auto t0 = Clock::now();
        if (const VkResult w = vkWaitForFences(device_, 1, &f.inFlight, VK_TRUE, UINT64_MAX); w != VK_SUCCESS) {
            logError("Vulkan: waiting for a frame failed: {}", resultName(w));
            checkLost(w, "waiting for a frame");
        }
        frameTimes_.waitGpuMs = ms(t0);
    }
    readFrameStamps(f);
    if (!async_.empty()) finished(async_.back().ticket);  // lists nobody asks about (uploads) give their fences back here
    frameIndex_ = slot;
    // Everything deferred before this slot's last frame was submitted is now safe to destroy.
    auto deletions = std::move(f.deletions);
    f.deletions.clear();
    for (auto& fn : deletions) fn();
    // What was deferred since the last beginFrame() waits for this frame: its UI was built before it began and may
    // draw a texture released meanwhile (a preview whose window was just closed).
    f.deletions = std::move(pendingDeletions_);
    pendingDeletions_.clear();

    if (offscreen_) {  // no swapchain image: the offscreen image, nothing to wait for
        frameTimes_.acquireMs = 0;
        vkResetFences(device_, 1, &f.inFlight);
        f.commands.reset();
        targetView_ = reinterpret_cast<VkImageView>(static_cast<uintptr_t>(offscreenView_.value));
        targetFramebuffer_ = offscreenFramebuffer_;
        targetExtent_ = offscreenExtent_;
        out.commands = &f.commands;
        out.frameIndex = slot;
        out.swapchainImage = nativeImage(offscreenTexture_);
        out.swapchainView = targetView_;
        out.extent = offscreenExtent_;
        return true;
    }

    VkResult r;
    {
        ME_PROFILE_WAIT("Acquire swapchain image");
        const auto t0 = Clock::now();
        r = generator_ ? generator_->acquire(*this, swapchain_, f.imageAcquired, &imageIndex_)
                       : vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX, f.imageAcquired, VK_NULL_HANDLE, &imageIndex_);
        frameTimes_.acquireMs = ms(t0);
    }
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        sendAsync();  // (no frame to go with, and what they use is freed with this slot)
        swapchainDirty_ = true;
        return false;
    }
    if (r == VK_SUBOPTIMAL_KHR) {
        swapchainDirty_ = true;  // still usable this frame
    } else if (r != VK_SUCCESS) {  // no image: there is nothing to draw into
        logError("Vulkan: no swapchain image: {}", resultName(r));
        checkLost(r, "acquiring a swapchain image");
        surfaceLost_ = r == VK_ERROR_SURFACE_LOST_KHR;
        sendAsync();
        swapchainDirty_ = true;
        return false;
    }

    vkResetFences(device_, 1, &f.inFlight);
    f.commands.reset();
    out.commands = &f.commands;
    out.frameIndex = slot;
    out.swapchainImage = swapchainImages_[imageIndex_];
    out.swapchainView = swapchainViews_[imageIndex_];
    out.extent = swapchainExtent_;
    targetView_ = swapchainViews_[imageIndex_];
    targetFramebuffer_ = useDynamicRendering_ ? VK_NULL_HANDLE : swapchainFramebuffers_[imageIndex_];
    targetExtent_ = swapchainExtent_;
    return true;
}

namespace {
void swapchainBarrier(bool sync2, VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage,
                      VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
    if (!sync2) {  // Vulkan 1.1: the same stage / access bits (low 32 bits), NONE as top / bottom of pipe
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = static_cast<VkAccessFlags>(srcAccess);
        b.dstAccessMask = static_cast<VkAccessFlags>(dstAccess);
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        vkCmdPipelineBarrier(cmd, srcStage ? static_cast<VkPipelineStageFlags>(srcStage) : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             dstStage ? static_cast<VkPipelineStageFlags>(dstStage) : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &b);
        return;
    }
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

VkCommandBuffer VulkanContext::beginPart(uint32_t part) {
    std::vector<VkCommandBuffer>& all = parts_[frameIndex_];
    if (part >= all.size()) {
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = frames_[frameIndex_].pool;
        info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        info.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(device_, &info, &cmd);
        all.push_back(cmd);
    }
    vkResetCommandBuffer(all[part], 0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(all[part], &begin);
    return all[part];
}

void VulkanContext::endFrame(const Frame& frame, const std::function<void(VkCommandBuffer)>& drawTarget) {
    FrameData& f = frames_[frame.frameIndex];
    vkResetCommandBuffer(f.cmd, 0);
    vkResetCommandBuffer(f.targetCmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(f.cmd, &bi);
    const auto translateStart = std::chrono::steady_clock::now();
    VkCommandBuffer lastPart = f.cmd;  // the one submitted together with the pass on the window's image
    uint32_t moreParts = 0;
    {
        ME_PROFILE_SCOPE("Translate commands (Vulkan)");
        stampFrame(f.cmd, f, 0);
        const uint32_t parts = holdsFrames() ? presentParts_ : frameParts_;
        lastPart = translate(f.cmd, f.commands, parts, parts > 1 ? &moreParts : nullptr);
        lastFrameParts_ = moreParts + 1;
        stampFrame(lastPart, f, 1);
        vkEndCommandBuffer(lastPart);
        vkBeginCommandBuffer(f.targetCmd, &bi);
        swapchainBarrier(useSync2_, f.targetCmd, frame.swapchainImage, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        stampFrame(f.targetCmd, f, 2);
        drawTarget(f.targetCmd);
        f.timed = frameStamps_ ? frameNumber_ : UINT64_MAX;
    }
    lastTranslateMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - translateStart).count();
    frameTimes_.translateMs = lastTranslateMs_;
    const auto submitPart = [&](uint32_t i) {  // one call each: the batches of one call may reach the GPU as one
        VkSubmitInfo part{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        part.commandBufferCount = 1;
        part.pCommandBuffers = i == 0 ? &f.cmd : &parts_[frame.frameIndex][i - 1];
        if (const VkResult s = vkQueueSubmit(queue_, 1, &part, VK_NULL_HANDLE); s != VK_SUCCESS) {
            logError("Vulkan: frame submit failed: {}", resultName(s));
            checkLost(s, "submitting a frame");
        }
    };
    uint32_t sentParts = 0;
    held_ = {};
    if (holdsFrames()) {
        // The frame before, and its present, get the GPU to themselves (AppWindow::holdSubmits). With the driver presenting
        // through DXGI (NVIDIA, Windows), a present stood behind the frame that was queued after it.
        ME_PROFILE_WAIT("Wait for GPU (before the submit)");
        const auto t0 = std::chrono::steady_clock::now();
        const VkFence before = frames_[(frame.frameIndex + kFramesInFlight - 1) % kFramesInFlight].inFlight;
        if (const VkResult w = vkWaitForFences(device_, 1, &before, VK_TRUE, UINT64_MAX); w != VK_SUCCESS) {
            logError("Vulkan: waiting for a frame failed: {}", resultName(w));
            checkLost(w, "waiting for a frame");
        }
        if (moreParts > 0 && presentPending_) {  // the GPU has a little of this frame to do while the present comes
            sendAsync();
            std::lock_guard lock(queueMutex_);
            submitPart(sentParts++);
        }
        waitForPresent();
        const auto done = std::chrono::steady_clock::now();
        held_.ms = std::chrono::duration<double, std::milli>(done - t0).count();
        held_.untilNs = std::chrono::duration_cast<std::chrono::nanoseconds>(done.time_since_epoch()).count();
        frameTimes_.waitGpuMs += held_.ms;
    }
    sendAsync();  // the uploads this frame needs, held back until now
    const auto submitStart = std::chrono::steady_clock::now();
    submitTimes_[frame.frameIndex % kFramesInFlight] = std::chrono::duration_cast<std::chrono::nanoseconds>(submitStart.time_since_epoch()).count();
    ME_PROFILE_SCOPE("Submit");
    const auto submitFirstParts = [&] {
        for (uint32_t i = sentParts; i < moreParts; ++i) submitPart(i);
    };
    if (offscreen_) {
        // kept for readOffscreen(): ready to be copied
        swapchainBarrier(useSync2_, f.targetCmd, frame.swapchainImage, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                         VK_ACCESS_2_TRANSFER_READ_BIT);
        stampFrame(f.targetCmd, f, 3);
        vkEndCommandBuffer(f.targetCmd);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};  // nothing acquired, nothing presented: no semaphores
        const VkCommandBuffer commands[] = {lastPart, f.targetCmd};
        si.commandBufferCount = 2;
        si.pCommandBuffers = commands;
        std::unique_lock queueLock(queueMutex_);
        submitFirstParts();
        const VkResult s = vkQueueSubmit(queue_, 1, &si, f.inFlight);
        queueLock.unlock();
        if (s != VK_SUCCESS) {
            logError("Vulkan: frame submit failed: {}", resultName(s));
            checkLost(s, "submitting a frame");
        }
        frameTimes_.submitMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - submitStart).count();
        frameTimes_.presentMs = 0;
        offscreenDrawn_ = true;
        ++frameNumber_;
        beginPipelineFrame();
        maybeSavePipelineCache();
        return;
    }
    swapchainBarrier(useSync2_, f.targetCmd, frame.swapchainImage, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_NONE, 0);
    stampFrame(f.targetCmd, f, 3);
    vkEndCommandBuffer(f.targetCmd);

    // Two batches of one submission: a semaphore holds back everything in its batch, so the frame's commands go first
    // without it. (In one batch the first color pass may stand still until the display gives the image back, and
    // the frame's GPU time then changes with the moment the frame was sent, not with the work in it.)
    FrameGeneration& generation = FrameGeneration::instance();
    generation.marker(FrameMarker::RenderSubmitStart, frameNumber_);
    VkResult submitted;
    std::unique_lock queueLock(queueMutex_);
    submitFirstParts();
    if (!useSync2_) {  // Vulkan 1.1
        const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si[2] = {{VK_STRUCTURE_TYPE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SUBMIT_INFO}};
        si[0].commandBufferCount = 1;
        si[0].pCommandBuffers = &lastPart;
        si[1].waitSemaphoreCount = 1;
        si[1].pWaitSemaphores = &f.imageAcquired;
        si[1].pWaitDstStageMask = &waitStage;
        si[1].commandBufferCount = 1;
        si[1].pCommandBuffers = &f.targetCmd;
        si[1].signalSemaphoreCount = 1;
        si[1].pSignalSemaphores = &renderFinished_[imageIndex_];
        submitted = vkQueueSubmit(queue_, 2, si, f.inFlight);
    } else {
        VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        wait.semaphore = f.imageAcquired;
        wait.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        signal.semaphore = renderFinished_[imageIndex_];
        signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkCommandBufferSubmitInfo commands[2] = {{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO}};
        commands[0].commandBuffer = lastPart;
        commands[1].commandBuffer = f.targetCmd;
        VkSubmitInfo2 submits[2] = {{VK_STRUCTURE_TYPE_SUBMIT_INFO_2}, {VK_STRUCTURE_TYPE_SUBMIT_INFO_2}};
        submits[0].commandBufferInfoCount = 1;
        submits[0].pCommandBufferInfos = &commands[0];
        submits[1].waitSemaphoreInfoCount = 1;
        submits[1].pWaitSemaphoreInfos = &wait;
        submits[1].commandBufferInfoCount = 1;
        submits[1].pCommandBufferInfos = &commands[1];
        submits[1].signalSemaphoreInfoCount = 1;
        submits[1].pSignalSemaphoreInfos = &signal;
        submitted = vkQueueSubmit2(queue_, 2, submits, f.inFlight);
    }
    queueLock.unlock();
    generation.marker(FrameMarker::RenderSubmitEnd, frameNumber_);
    if (submitted != VK_SUCCESS) {
        logError("Vulkan: frame submit failed: {}", resultName(submitted));
        checkLost(submitted, "submitting a frame");
    }

    frameTimes_.submitMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - submitStart).count();
    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &renderFinished_[imageIndex_];
    present.swapchainCount = 1;
    present.pSwapchains = &swapchain_;
    present.pImageIndices = &imageIndex_;
    // what the next frame waits for (waitForPresent)
    presentPending_ = false;
    const uint32_t presentSlot = frame.frameIndex % kFramesInFlight;
    VkPresentIdKHR id{VK_STRUCTURE_TYPE_PRESENT_ID_KHR};
    VkSwapchainPresentFenceInfoKHR fence{VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR};
    if (holdsFrames() && !settings_.vsync && presentHold_ == WindowBackend::PresentHold::Shown) {
        ++presentId_;
        id.swapchainCount = 1;
        id.pPresentIds = &presentId_;
        present.pNext = &id;
        presentPending_ = true;
    } else if (holdsFrames() && !settings_.vsync && presentHold_ == WindowBackend::PresentHold::Released) {
        // (the fence of two presents ago: not done yet only when its wait ran out of time)
        if (!presentFenceUsed_[presentSlot] || vkGetFenceStatus(device_, presentFence_[presentSlot]) == VK_SUCCESS) {
            if (presentFenceUsed_[presentSlot]) vkResetFences(device_, 1, &presentFence_[presentSlot]);
            presentFenceUsed_[presentSlot] = true;
            fence.swapchainCount = 1;
            fence.pFences = &presentFence_[presentSlot];
            present.pNext = &fence;
            presentPending_ = true;
        }
    } else {
        presentPending_ = presentHold_ == WindowBackend::PresentHold::Pause;
    }
    VkResult r;
    {
        ME_PROFILE_WAIT("Present");  // with vsync: may wait for the display
        const auto presentStart = std::chrono::steady_clock::now();
        generation.marker(FrameMarker::PresentStart, frameNumber_);
        if (generator_) {  // (it may submit to our queue itself, through submitShared)
            r = generator_->present(*this, queue_, present);
        } else {
            std::lock_guard lock(queueMutex_);
            r = vkQueuePresentKHR(queue_, &present);
        }
        generation.marker(FrameMarker::PresentEnd, frameNumber_);
        frameTimes_.presentMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - presentStart).count();
    }
    if (r != VK_SUCCESS) swapchainDirty_ = true;
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) presentPending_ = false;  // never shown
    if (r != VK_SUCCESS && r != VK_ERROR_OUT_OF_DATE_KHR && r != VK_SUBOPTIMAL_KHR) {
        logError("Vulkan: a frame was not presented: {}", resultName(r));
        checkLost(r, "presenting a frame");
        surfaceLost_ = r == VK_ERROR_SURFACE_LOST_KHR;
    }
    ++frameNumber_;
    beginPipelineFrame();      // the frame's pipeline counters (performance statistics, profiler)
    maybeSavePipelineCache();  // new pipelines: written in the background every 30 s at most
}

// ---------------------------------------------------------------- offscreen frames

void VulkanContext::setOffscreen(bool on, uint32_t width, uint32_t height) {
    width = std::max(width, 1u);
    height = std::max(height, 1u);
    if (on == offscreen_ && (!on || (width == offscreenExtent_.width && height == offscreenExtent_.height))) return;
    if (on && (width != offscreenExtent_.width || height != offscreenExtent_.height)) {
        offscreenExtent_ = {width, height};
        offscreenDrawn_ = false;  // made again at the new size in the next beginFrame
    }
    offscreen_ = on;  // back to the window: a swapchain that no longer fits says so when acquired (rebuilt then)
}

bool VulkanContext::ensureOffscreenTarget() {
    if (offscreenTexture_) {
        const rhi::TextureDesc& d = textureDesc(offscreenTexture_);
        if (d.width == offscreenExtent_.width && d.height == offscreenExtent_.height) return true;
        idle();
        destroyOffscreenTarget();
    }
    if (sdrFormat_ == VK_FORMAT_UNDEFINED) sdrFormat_ = VK_FORMAT_B8G8R8A8_UNORM;
    rhi::TextureDesc desc;
    desc.format = static_cast<rhi::Format>(sdrFormat_);  // rhi::Format values are VkFormat values
    desc.width = offscreenExtent_.width;
    desc.height = offscreenExtent_.height;
    desc.usage = rhi::texture_usage::ColorAttachment | rhi::texture_usage::TransferSrc | rhi::texture_usage::Sampled;
    desc.dedicated = true;
    desc.name = "Offscreen frame";
    offscreenTexture_ = createTexture(desc);
    if (!offscreenTexture_) {
        logError("Vulkan: the offscreen frame ({}x{}) could not be made", offscreenExtent_.width, offscreenExtent_.height);
        return false;
    }
    offscreenView_ = createView(offscreenTexture_, {});
    if (!useDynamicRendering_ && swapchainPass_) {
        VkImageView view = reinterpret_cast<VkImageView>(static_cast<uintptr_t>(offscreenView_.value));
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fb.renderPass = swapchainPass_;
        fb.attachmentCount = 1;
        fb.pAttachments = &view;
        fb.width = offscreenExtent_.width;
        fb.height = offscreenExtent_.height;
        fb.layers = 1;
        vkCreateFramebuffer(device_, &fb, nullptr, &offscreenFramebuffer_);
    }
    offscreenDrawn_ = false;
    return true;
}

void VulkanContext::destroyOffscreenTarget() {
    if (!device_) return;
    if (offscreenFramebuffer_) vkDestroyFramebuffer(device_, offscreenFramebuffer_, nullptr);
    offscreenFramebuffer_ = VK_NULL_HANDLE;
    if (offscreenView_) destroyViewImpl(offscreenView_);
    offscreenView_ = {};
    if (offscreenTexture_) destroyTextureImpl(offscreenTexture_);
    offscreenTexture_ = {};
    offscreenDrawn_ = false;
}

bool VulkanContext::readOffscreen(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) {
    if (!offscreenTexture_ || !offscreenDrawn_) return false;
    idle();  // the frame that drew it is done
    width = offscreenExtent_.width;
    height = offscreenExtent_.height;
    const uint64_t bytes = uint64_t{width} * height * 4;
    const rhi::Buffer buffer = createBuffer({bytes, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Offscreen readback"});
    if (!buffer) return false;
    const rhi::Texture image = offscreenTexture_;
    const uint32_t w = width, h = height;
    immediate([&](rhi::CommandList& cmd) {
        rhi::BufferTextureCopy copy{};
        copy.texture.aspect = rhi::aspect::Color;
        copy.texture.layerCount = 1;
        copy.texture.width = w;
        copy.texture.height = h;
        copy.texture.depth = 1;
        cmd.copyTextureToBuffer(image, rhi::Layout::TransferSrc, buffer, std::span<const rhi::BufferTextureCopy>(&copy, 1));
    });
    invalidate(buffer, 0, bytes);
    const auto* pixels = static_cast<const uint8_t*>(mapped(buffer));
    rgba.assign(pixels, pixels + bytes);
    destroyBuffer(buffer);
    const bool bgra = sdrFormat_ == VK_FORMAT_B8G8R8A8_UNORM || sdrFormat_ == VK_FORMAT_B8G8R8A8_SRGB;
    for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
        if (bgra) std::swap(rgba[i], rgba[i + 2]);
        rgba[i + 3] = 255;  // opaque picture
    }
    return true;
}

void VulkanContext::defer(std::function<void()> fn) { pendingDeletions_.push_back(std::move(fn)); }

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
    sendAsync();  // (it may read what they upload)
    VkResult submitted;
    std::unique_lock queueLock(queueMutex_);
    if (useSync2_) {
        VkCommandBufferSubmitInfo cmdInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        cmdInfo.commandBuffer = cmd;
        VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        submit.commandBufferInfoCount = 1;
        submit.pCommandBufferInfos = &cmdInfo;
        submitted = vkQueueSubmit2(queue_, 1, &submit, immediateFence_);
    } else {
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        submitted = vkQueueSubmit(queue_, 1, &si, immediateFence_);
    }
    queueLock.unlock();
    if (submitted != VK_SUCCESS) {
        logError("Vulkan: one-off submit failed: {}", resultName(submitted));
        checkLost(submitted, "a one-off submit");
    } else {  // (the fence of a failed submit is never signaled)
        checkLost(vkWaitForFences(device_, 1, &immediateFence_, VK_TRUE, UINT64_MAX), "waiting for a one-off submit");
        vkResetFences(device_, 1, &immediateFence_);
    }
    vkFreeCommandBuffers(device_, immediatePool_, 1, &cmd);
}

uint64_t VulkanContext::submitAsync(const std::function<void(rhi::CommandList&)>& recordFn) {
    if (async_.size() >= 64) finished(async_.back().ticket);  // (many uploads between two frames: take back what is done)
    rhi::CommandList list;
    recordFn(list);
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = immediatePool_;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    AsyncSubmit a;
    vkAllocateCommandBuffers(device_, &cai, &a.cmd);
    if (!freeFences_.empty()) {
        a.fence = freeFences_.back();
        freeFences_.pop_back();
    } else {
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vkCreateFence(device_, &fci, nullptr, &a.fence);
    }
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(a.cmd, &bi);
    record(a.cmd, list);
    vkEndCommandBuffer(a.cmd);
    a.ticket = nextTicket_++;
    async_.push_back(a);
    // Beside held frames it goes with the next one: sent now, in the middle of a frame, it would stand between the frame
    // before and its present, and that picture would come late, together with the next (holdSubmits in endFrame).
    constexpr size_t kMostHeld = 64;  // (no frames: a minimized window)
    if (!holdsFrames() || async_.size() >= kMostHeld) sendAsync();
    return a.ticket;
}

void VulkanContext::sendAsync() {
    for (size_t i = 0; i < async_.size();) {
        AsyncSubmit& a = async_[i];
        if (a.sent) {
            ++i;
            continue;
        }
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &a.cmd;
        std::unique_lock queueLock(queueMutex_);
        const VkResult r = vkQueueSubmit(queue_, 1, &si, a.fence);
        queueLock.unlock();
        if (r != VK_SUCCESS) {  // (its fence is never signaled: the ticket counts as finished)
            logError("Vulkan: one-off submit failed: {}", resultName(r));
            checkLost(r, "a background submit");
            retire(i);
            continue;
        }
        a.sent = true;
        ++i;
    }
}

void VulkanContext::retire(size_t index) {
    AsyncSubmit a = async_[index];
    async_.erase(async_.begin() + static_cast<std::ptrdiff_t>(index));
    vkFreeCommandBuffers(device_, immediatePool_, 1, &a.cmd);
    vkResetFences(device_, 1, &a.fence);
    freeFences_.push_back(a.fence);
}

bool VulkanContext::finished(uint64_t ticket) {
    if (!ticket) return true;
    // older tickets finish first (one queue): retire every one that is done
    bool done = true;
    for (size_t i = 0; i < async_.size();) {
        if (!async_[i].sent) {  // held until the next frame
            if (async_[i].ticket == ticket) done = false;
            ++i;
            continue;
        }
        const VkResult r = vkGetFenceStatus(device_, async_[i].fence);
        if (r == VK_SUCCESS || r == VK_ERROR_DEVICE_LOST) {
            checkLost(r, "a background submit");
            retire(i);
            continue;
        }
        if (async_[i].ticket == ticket) done = false;
        ++i;
    }
    return done;
}

void VulkanContext::wait(uint64_t ticket) {
    sendAsync();
    for (size_t i = 0; i < async_.size(); ++i)
        if (async_[i].ticket == ticket) {
            checkLost(vkWaitForFences(device_, 1, &async_[i].fence, VK_TRUE, UINT64_MAX), "waiting for a background submit");
            break;
        }
    finished(ticket);
}

void VulkanContext::checkLost(VkResult result, const char* where) {
    if (result != VK_ERROR_DEVICE_LOST) return;
    std::string details = std::string("VK_ERROR_DEVICE_LOST ") + where;
    if (deviceFault_ && vkGetDeviceFaultInfoEXT) {
        VkDeviceFaultCountsEXT counts{VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
        if (vkGetDeviceFaultInfoEXT(device_, &counts, nullptr) == VK_SUCCESS) {
            std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
            std::vector<VkDeviceFaultVendorInfoEXT> vendor(counts.vendorInfoCount);
            VkDeviceFaultInfoEXT info{VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
            info.pAddressInfos = addresses.data();
            info.pVendorInfos = vendor.data();
            counts.vendorBinarySize = 0;
            if (const VkResult fr = vkGetDeviceFaultInfoEXT(device_, &counts, &info); fr == VK_SUCCESS || fr == VK_INCOMPLETE) {
                details += std::string("; driver: ") + info.description;
                for (const VkDeviceFaultAddressInfoEXT& a : addresses)
                    details += std::format("; address 0x{:x} (+/- 0x{:x}), type {}", a.reportedAddress, a.addressPrecision, static_cast<int>(a.addressType));
                for (const VkDeviceFaultVendorInfoEXT& v : vendor) details += std::format("; {} (code {}, data {})", v.description, v.vendorFaultCode, v.vendorFaultData);
            }
        }
    }
    rhi::diagnostics::deviceLost(details);
}

void VulkanContext::waitIdle() {
    if (device_) idle();
}

void VulkanContext::flushDeferred() {
    if (!device_) return;
    idle();
    for (FrameData& f : frames_) {
        auto deletions = std::move(f.deletions);
        f.deletions.clear();
        for (auto& fn : deletions) fn();
    }
    while (!pendingDeletions_.empty()) {  // a deletion may defer more work
        auto deletions = std::move(pendingDeletions_);
        pendingDeletions_.clear();
        for (auto& fn : deletions) fn();
    }
}

VulkanContext::~VulkanContext() { shutdown(); }

void VulkanContext::shutdown() {
    if (!instance_) return;
    if (device_) {
        stopPipelineThreads();  // background compiles finish (they use the device and the cache)
        idle();
        destroyOffscreenTarget();  // its image is freed with the deletions below
        if (everyDraw_) destroyBuffer(everyDraw_);
        everyDraw_ = {};
        flushDeferred();
        for (std::vector<VkCommandBuffer>& parts : parts_) parts.clear();
        for (FrameData& f : frames_) {
            vkDestroyCommandPool(device_, f.pool, nullptr);
            vkDestroyFence(device_, f.inFlight, nullptr);
            vkDestroySemaphore(device_, f.imageAcquired, nullptr);
        }
        if (frameStamps_) vkDestroyQueryPool(device_, frameStamps_, nullptr);
        frameStamps_ = VK_NULL_HANDLE;
        for (size_t i = async_.size(); i-- > 0;) retire(i);
        for (VkFence f : freeFences_) vkDestroyFence(device_, f, nullptr);
        freeFences_.clear();
        vkDestroyCommandPool(device_, immediatePool_, nullptr);
        vkDestroyFence(device_, immediateFence_, nullptr);
        destroySwapchain();  // waits for the fences of its last presents
        for (VkFence& f : presentFence_) {
            vkDestroyFence(device_, f, nullptr);
            f = VK_NULL_HANDLE;
        }
        for (VulkanAddon* addon : addonsTold_)
            if (std::find(vulkanAddons().begin(), vulkanAddons().end(), addon) != vulkanAddons().end()) addon->deviceDestroyed(*this);
        addonsTold_.clear();
        for (const FramebufferEntry& e : framebuffers_) vkDestroyFramebuffer(device_, e.framebuffer, nullptr);
        framebuffers_.clear();
        for (const auto& [key, pass] : renderPasses_) vkDestroyRenderPass(device_, pass, nullptr);
        renderPasses_.clear();
        if (swapchainPass_) vkDestroyRenderPass(device_, swapchainPass_, nullptr);
        swapchainPass_ = VK_NULL_HANDLE;
        if (pipelineCache_) {
            if (pipelinesSinceSave() > 0) writePipelineCache();
            vkDestroyPipelineCache(device_, pipelineCache_, nullptr);
            pipelineCache_ = VK_NULL_HANDLE;
        }
        {
            std::lock_guard lock(jobUsesMutex_);  // postponed destructions (no compile is left)
            for (uint64_t h : doomedShaders_) vkDestroyShaderModule(device_, reinterpret_cast<VkShaderModule>(static_cast<uintptr_t>(h)), nullptr);
            for (uint64_t h : doomedLayouts_) vkDestroyPipelineLayout(device_, reinterpret_cast<VkPipelineLayout>(static_cast<uintptr_t>(h)), nullptr);
            for (VkSampler s : doomedSamplers_) vkDestroySampler(device_, s, nullptr);
            doomedSamplers_.clear();
            doomedShaders_.clear();
            doomedLayouts_.clear();
            jobUses_.clear();
        }
        extraQueues_.clear();
        if (allocator_) vmaDestroyAllocator(allocator_);
        vkDestroyDevice(device_, nullptr);
    }
    if (surface_) SDL_Vulkan_DestroySurface(instance_, surface_, nullptr);
    if (messenger_) vkDestroyDebugUtilsMessengerEXT(instance_, messenger_, nullptr);
    vkDestroyInstance(instance_, nullptr);
    instance_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
}

rhi::Device::MemoryInfo VulkanContext::memoryInfo() const {
    MemoryInfo info;
    if (!allocator_) return info;
    const VkPhysicalDeviceMemoryProperties* props = nullptr;
    vmaGetMemoryProperties(allocator_, &props);
    VmaBudget budgets[VK_MAX_MEMORY_HEAPS] = {};
    vmaGetHeapBudgets(allocator_, budgets);
    for (uint32_t i = 0; i < props->memoryHeapCount; ++i) {
        if (!(props->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
        info.used += budgets[i].usage;
        info.budget += budgets[i].budget;
    }
    return info;
}

std::vector<rhi::Device::HeapInfo> VulkanContext::memoryHeaps() const {
    std::vector<HeapInfo> out;
    if (!allocator_) return out;
    const VkPhysicalDeviceMemoryProperties* props = nullptr;
    vmaGetMemoryProperties(allocator_, &props);
    VmaBudget budgets[VK_MAX_MEMORY_HEAPS] = {};
    vmaGetHeapBudgets(allocator_, budgets);
    for (uint32_t i = 0; i < props->memoryHeapCount; ++i)
        out.push_back({budgets[i].usage, budgets[i].budget, props->memoryHeaps[i].size, (props->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0});
    return out;
}

bool VulkanContext::calibrateTimestamps(uint64_t& gpuNs, int64_t& cpuNs) {
    if (!calibratedTimestamps_ || !device_) return false;
    if (hostTimeDomain_ == -1) {  // once: which CPU clock the driver can pair with the GPU's
        hostTimeDomain_ = -2;
        uint32_t count = 0;
        auto domainsFn = calibratedKhr_ ? vkGetPhysicalDeviceCalibrateableTimeDomainsKHR : vkGetPhysicalDeviceCalibrateableTimeDomainsEXT;
        if (domainsFn && domainsFn(gpu_, &count, nullptr) == VK_SUCCESS && count) {
            std::vector<VkTimeDomainKHR> domains(count);
            domainsFn(gpu_, &count, domains.data());
#ifdef _WIN32
            const VkTimeDomainKHR host = VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR;
#else
            const VkTimeDomainKHR host = VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR;
#endif
            bool device = false, cpu = false;
            for (VkTimeDomainKHR d : domains) {
                device |= d == VK_TIME_DOMAIN_DEVICE_KHR;
                cpu |= d == host;
            }
            if (device && cpu) hostTimeDomain_ = static_cast<int>(host);
        }
        profiling::setGpuClockNote(hostTimeDomain_ >= 0 ? "calibrated timestamps" : "estimated from submits");
    }
    if (hostTimeDomain_ < 0) return false;
    VkCalibratedTimestampInfoKHR infos[2] = {{VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR}, {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR}};
    infos[0].timeDomain = VK_TIME_DOMAIN_DEVICE_KHR;
    infos[1].timeDomain = static_cast<VkTimeDomainKHR>(hostTimeDomain_);
    uint64_t ts[2] = {}, deviation = 0;
    auto fn = calibratedKhr_ ? vkGetCalibratedTimestampsKHR : vkGetCalibratedTimestampsEXT;
    if (!fn || fn(device_, 2, infos, ts, &deviation) != VK_SUCCESS) return false;
    gpuNs = static_cast<uint64_t>(static_cast<double>(ts[0]) * caps_.timestampPeriodNs);
#ifdef _WIN32
    // steady_clock is the performance counter scaled to ns (MSVC): the same conversion
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    const uint64_t f = static_cast<uint64_t>(freq.QuadPart);
    cpuNs = static_cast<int64_t>((ts[1] / f) * 1000000000ull + (ts[1] % f) * 1000000000ull / f);
#else
    cpuNs = static_cast<int64_t>(ts[1]);  // CLOCK_MONOTONIC = steady_clock
#endif
    return true;
}

}  // namespace me::render
