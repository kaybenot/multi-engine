#include "me/render/Direct3DPresenter.h"

#ifdef _WIN32
#include <algorithm>
#include <cstring>
#include <mutex>

#include <SDL3/SDL_video.h>

#include "me/core/Log.h"
#include "me/packages/Package.h"
#include "me/render/TemporalFrame.h"
#include "me/render/VulkanContext.h"

namespace me::render {
namespace {

constexpr DWORD kPatienceMs = 5000;  // for the GPU: longer means it is lost

DXGI_FORMAT dxgiFormat(VkFormat format) {
    if (format == VK_FORMAT_B8G8R8A8_UNORM) return DXGI_FORMAT_B8G8R8A8_UNORM;
    if (format == VK_FORMAT_R8G8B8A8_UNORM) return DXGI_FORMAT_R8G8B8A8_UNORM;
    if (format == VK_FORMAT_A2B10G10R10_UNORM_PACK32) return DXGI_FORMAT_R10G10B10A2_UNORM;  // HDR10
    if (format == VK_FORMAT_R16G16B16A16_SFLOAT) return DXGI_FORMAT_R16G16B16A16_FLOAT;      // scRGB
    return DXGI_FORMAT_UNKNOWN;
}

// Direct3D 12, loaded when it is first needed: most games never do.
struct Direct3D {
    PFN_D3D12_CREATE_DEVICE createDevice = nullptr;
    HRESULT(WINAPI* createFactory)(UINT, REFIID, void**) = nullptr;
    explicit operator bool() const { return createDevice && createFactory; }
};

const Direct3D& direct3D() {
    static const Direct3D loaded = [] {
        Direct3D d;
        std::string problem;
        void* const d3d = native::open("d3d12.dll", &problem);
        void* const dxgi = d3d ? native::open("dxgi.dll", &problem) : nullptr;
        if (dxgi) {
            d.createDevice = reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(native::symbol(d3d, "D3D12CreateDevice"));
            d.createFactory = reinterpret_cast<decltype(d.createFactory)>(native::symbol(dxgi, "CreateDXGIFactory2"));
        } else {
            logWarn("Direct3D 12 could not be loaded: {}", problem);
        }
        return d;
    }();
    return loaded;
}

}  // namespace

std::string Direct3DPresenter::code(HRESULT r) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08lX", static_cast<unsigned long>(r));
    return text;
}

// Direct3D 12 on the graphics card the Vulkan device is of.
bool Direct3DPresenter::device(VulkanContext& context, ComPtr<IDXGIFactory4>& factory, ComPtr<ID3D12Device>& out, std::string& why) {
    const Direct3D& lib = direct3D();
    if (!lib) {
        why = "Direct3D 12 is not on this computer";
        return false;
    }
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(vulkanFunction(context, "vkGetPhysicalDeviceProperties2"));
    VkPhysicalDeviceIDProperties ids{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &ids};
    if (properties) properties(context.physicalDevice(), &all);
    if (!ids.deviceLUIDValid) {
        why = "the graphics driver does not share pictures with Direct3D 12";
        return false;
    }
    LUID luid;
    static_assert(sizeof(luid) == VK_LUID_SIZE);
    std::memcpy(&luid, ids.deviceLUID, sizeof(luid));
    ComPtr<IDXGIAdapter1> adapter;
    HRESULT r = lib.createFactory(0, IID_PPV_ARGS(factory.ReleaseAndGetAddressOf()));
    if (SUCCEEDED(r)) r = factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(adapter.GetAddressOf()));
    if (SUCCEEDED(r)) r = lib.createDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(out.ReleaseAndGetAddressOf()));
    if (FAILED(r)) why = "Direct3D 12 does not start on this graphics card (" + code(r) + ")";
    return SUCCEEDED(r);
}

Direct3DPresenter::ComPtr<ID3D12Device> Direct3DPresenter::probe(VulkanContext& context, std::string& why) {
    ComPtr<ID3D12Device> made;
    for (const char* function : {"vkGetMemoryWin32HandlePropertiesKHR", "vkImportSemaphoreWin32HandleKHR"})
        if (!vulkanDeviceProcAddr()(context.device(), function)) {
            // (the device was made before the package was there, or the driver cannot)
            why = "frame generation works after the next start";
            return made;
        }
    // the fence, as Vulkan sees it
    const auto semaphores =
        reinterpret_cast<PFN_vkGetPhysicalDeviceExternalSemaphoreProperties>(vulkanFunction(context, "vkGetPhysicalDeviceExternalSemaphoreProperties"));
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkPhysicalDeviceExternalSemaphoreInfo asked{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO, &type};
    asked.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
    VkExternalSemaphoreProperties can{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    if (semaphores) semaphores(context.physicalDevice(), &asked, &can);
    if (!(can.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT)) {
        why = "the graphics driver does not share pictures with Direct3D 12";
        return made;
    }
    ComPtr<IDXGIFactory4> factory;
    if (!device(context, factory, made, why)) made.Reset();
    return made;
}

uint32_t Direct3DPresenter::memoryType(VulkanContext& context, uint32_t bits) const {
    VkPhysicalDeviceMemoryProperties memory{};
    vk_.vkGetPhysicalDeviceMemoryProperties(context.physicalDevice(), &memory);
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) return i;
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if (bits & (1u << i)) return i;
    return 0;
}

bool Direct3DPresenter::share(VulkanContext& context, Shared& out, uint32_t width, uint32_t height, DXGI_FORMAT format, VkFormat vulkanFormat, std::string& why) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    HRESULT r = device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(out.resource.ReleaseAndGetAddressOf()));
    HANDLE handle = nullptr;
    if (SUCCEEDED(r)) r = device_->CreateSharedHandle(out.resource.Get(), nullptr, GENERIC_ALL, nullptr, &handle);
    if (FAILED(r)) {
        why = "no picture to share (" + code(r) + ")";
        return false;
    }
    VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &external};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = vulkanFormat;
    info.extent = {width, height, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkResult v = vk_.vkCreateImage(context.device(), &info, nullptr, &out.image);
    if (v == VK_SUCCESS) {
        VkMemoryRequirements needs{};
        vk_.vkGetImageMemoryRequirements(context.device(), out.image, &needs);
        VkMemoryWin32HandlePropertiesKHR may{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
        vk_.vkGetMemoryWin32HandlePropertiesKHR(context.device(), VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, handle, &may);
        const uint32_t both = needs.memoryTypeBits & may.memoryTypeBits;
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.image = out.image;
        VkImportMemoryWin32HandleInfoKHR import{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &dedicated};
        import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
        import.handle = handle;
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &import};
        allocate.allocationSize = needs.size;
        allocate.memoryTypeIndex = memoryType(context, both ? both : needs.memoryTypeBits);
        v = vk_.vkAllocateMemory(context.device(), &allocate, nullptr, &out.memory);
        if (v == VK_SUCCESS) v = vk_.vkBindImageMemory(context.device(), out.image, out.memory, 0);
    }
    CloseHandle(handle);  // (Vulkan holds the picture itself, not the handle)
    if (v != VK_SUCCESS) why = "Vulkan does not take a picture of Direct3D 12 (" + std::to_string(v) + ")";
    return v == VK_SUCCESS;
}

void Direct3DPresenter::drop(VulkanContext& context, Shared& shared) {
    if (shared.image) vk_.vkDestroyImage(context.device(), shared.image, nullptr);
    if (shared.memory) vk_.vkFreeMemory(context.device(), shared.memory, nullptr);
    shared = {};
}

// Depth and motion of every slot, and the buffer depth goes through, large enough for this size.
bool Direct3DPresenter::inputs(VulkanContext& context, uint32_t width, uint32_t height, std::string& why) {
    if (width <= inputWidth_ && height <= inputHeight_) return true;
    if (inputWidth_) context.idle();
    width = std::max(width, inputWidth_);
    height = std::max(height, inputHeight_);
    inputWidth_ = inputHeight_ = 0;
    for (Slot& s : slots_) {
        drop(context, s.depth);
        drop(context, s.motion);
        if (!share(context, s.depth, width, height, DXGI_FORMAT_R32_FLOAT, VK_FORMAT_R32_SFLOAT, why) ||
            !share(context, s.motion, width, height, DXGI_FORMAT_R16G16_FLOAT, VK_FORMAT_R16G16_SFLOAT, why))
            return false;
    }
    if (depthBuffer_) vk_.vkDestroyBuffer(context.device(), depthBuffer_, nullptr);
    if (depthMemory_) vk_.vkFreeMemory(context.device(), depthMemory_, nullptr);
    depthBuffer_ = VK_NULL_HANDLE;
    depthMemory_ = VK_NULL_HANDLE;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = VkDeviceSize{width} * height * sizeof(float);
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkResult v = vk_.vkCreateBuffer(context.device(), &info, nullptr, &depthBuffer_);
    if (v == VK_SUCCESS) {
        VkMemoryRequirements needs{};
        vk_.vkGetBufferMemoryRequirements(context.device(), depthBuffer_, &needs);
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = needs.size;
        allocate.memoryTypeIndex = memoryType(context, needs.memoryTypeBits);
        v = vk_.vkAllocateMemory(context.device(), &allocate, nullptr, &depthMemory_);
        if (v == VK_SUCCESS) v = vk_.vkBindBufferMemory(context.device(), depthBuffer_, depthMemory_, 0);
    }
    if (v != VK_SUCCESS) {
        why = "out of graphics memory";
        return false;
    }
    inputWidth_ = width;
    inputHeight_ = height;
    return true;
}

bool Direct3DPresenter::create(VulkanContext& context, const VkSwapchainCreateInfoKHR& info, std::string& why) {
#define ME_SHARED_LOAD(name)                                                                                                               \
    vk_.name = reinterpret_cast<PFN_##name>(vulkanFunction(context, #name));                                                             \
    if (!vk_.name) {                                                                                                                     \
        why = "the graphics driver has no " #name;                                                                                       \
        return false;                                                                                                                    \
    }
    ME_SHARED_VULKAN(ME_SHARED_LOAD)
#undef ME_SHARED_LOAD
    const DXGI_FORMAT format = dxgiFormat(info.imageFormat);
    const HWND window = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(context.window()), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (format == DXGI_FORMAT_UNKNOWN || !window) {
        why = "the window's format";
        return false;
    }
    if (!device(context, factory_, device_, why)) return false;
    extent_ = info.imageExtent;

    // the queue, the fence and its Vulkan side
    D3D12_COMMAND_QUEUE_DESC queue{};
    queue.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (!tryingFrameGeneration("fsr-normal"))
    queue.Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH;  // before the game's next frame
    HRESULT r = device_->CreateCommandQueue(&queue, IID_PPV_ARGS(queue_.GetAddressOf()));
    if (SUCCEEDED(r)) r = device_->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(fence_.GetAddressOf()));
    for (Slot& s : slots_)
        if (SUCCEEDED(r)) r = device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(s.allocator.GetAddressOf()));
    if (SUCCEEDED(r)) r = device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slots_[0].allocator.Get(), nullptr, IID_PPV_ARGS(list_.GetAddressOf()));
    if (SUCCEEDED(r)) r = list_->Close();
    HANDLE handle = nullptr;
    if (SUCCEEDED(r)) r = device_->CreateSharedHandle(fence_.Get(), nullptr, GENERIC_ALL, nullptr, &handle);
    if (FAILED(r)) {
        why = "Direct3D 12 does not start (" + code(r) + ")";
        return false;
    }
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    const VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
    VkResult v = vk_.vkCreateSemaphore(context.device(), &semaphore, nullptr, &timeline_);
    if (v == VK_SUCCESS) {
        VkImportSemaphoreWin32HandleInfoKHR import{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
        import.semaphore = timeline_;
        import.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
        import.handle = handle;
        v = vk_.vkImportSemaphoreWin32HandleKHR(context.device(), &import);
    }
    CloseHandle(handle);
    if (v == VK_SUCCESS) {
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool.queueFamilyIndex = context.queueFamily();
        v = vk_.vkCreateCommandPool(context.device(), &pool, nullptr, &pool_);
    }
    if (v == VK_SUCCESS) {
        VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocate.commandPool = pool_;
        allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate.commandBufferCount = 1;
        for (Slot& s : slots_)
            for (VkCommandBuffer* list : {&s.hold, &s.release})
                if (v == VK_SUCCESS) v = vk_.vkAllocateCommandBuffers(context.device(), &allocate, list);
    }
    if (v != VK_SUCCESS) {
        why = "Vulkan does not share with Direct3D 12 (" + std::to_string(v) + ")";
        return false;
    }
    for (Slot& s : slots_)
        if (!share(context, s.picture, extent_.width, extent_.height, format, info.imageFormat, why) ||
            !share(context, s.hudless, extent_.width, extent_.height, format, info.imageFormat, why))
            return false;

    // the library's swapchain
    BOOL tearing = FALSE;
    ComPtr<IDXGIFactory5> factory5;
    if (SUCCEEDED(factory_.As(&factory5)) && FAILED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing)))) tearing = FALSE;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = extent_.width;
    desc.Height = extent_.height;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = kSlots;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
    desc.Flags = tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    syncInterval_ = info.presentMode == VK_PRESENT_MODE_FIFO_KHR || info.presentMode == VK_PRESENT_MODE_FIFO_RELAXED_KHR ? 1 : 0;
    presentFlags_ = tearing && info.presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR ? DXGI_PRESENT_ALLOW_TEARING : 0;
    if (!createSwapchain(window, desc, info, why)) return false;
    if (info.imageColorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {  // HDR
        const DXGI_COLOR_SPACE_TYPE space =
            info.imageColorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
        UINT support = 0;
        if (FAILED(swapchain_->CheckColorSpaceSupport(space, &support)) || !(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) ||
            FAILED(swapchain_->SetColorSpace1(space))) {
            why = "it does not present in HDR on this display";
            return false;
        }
    }
    factory_->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);  // (full screen is the engine's, without a mode of its own)
    return true;
}

void Direct3DPresenter::destroy(VulkanContext& context) {
    waitIdle();
    enable(0);
    destroySwapchain();
    swapchain_.Reset();
    for (Slot& s : slots_) {
        for (Shared* shared : {&s.picture, &s.depth, &s.motion, &s.hudless}) drop(context, *shared);
        s.allocator.Reset();
        s.hold = s.release = VK_NULL_HANDLE;
        s.done = 0;
    }
    if (depthBuffer_) vk_.vkDestroyBuffer(context.device(), depthBuffer_, nullptr);
    if (depthMemory_) vk_.vkFreeMemory(context.device(), depthMemory_, nullptr);
    if (pool_) vk_.vkDestroyCommandPool(context.device(), pool_, nullptr);
    if (timeline_) vk_.vkDestroySemaphore(context.device(), timeline_, nullptr);
    if (event_) CloseHandle(event_);
    depthBuffer_ = VK_NULL_HANDLE;
    depthMemory_ = VK_NULL_HANDLE;
    pool_ = VK_NULL_HANDLE;
    timeline_ = VK_NULL_HANDLE;
    event_ = nullptr;
    inputWidth_ = inputHeight_ = 0;
    list_.Reset();
    fence_.Reset();
    queue_.Reset();
    device_.Reset();
    factory_.Reset();
}

VkResult Direct3DPresenter::images(uint32_t* count, VkImage* out) const {
    if (out)
        for (uint32_t i = 0; i < std::min(*count, kSlots); ++i) out[i] = slots_[i].picture.image;
    *count = kSlots;
    return VK_SUCCESS;
}

bool Direct3DPresenter::waitFor(uint64_t value) {
    if (!fence_ || fence_->GetCompletedValue() >= value) return true;  // (a lost device: UINT64_MAX)
    if (FAILED(fence_->SetEventOnCompletion(value, event_))) return false;
    return WaitForSingleObject(event_, kPatienceMs) == WAIT_OBJECT_0;
}

void Direct3DPresenter::waitIdle() {
    if (!queue_ || !fence_) return;
    if (SUCCEEDED(queue_->Signal(fence_.Get(), ++value_)) && !waitFor(value_)) logWarn("{}: the graphics card does not finish", owner_.name());
}

// The game goes on without generated frames: the swapchain is made again, by Vulkan.
VkResult Direct3DPresenter::lost(const char* what, HRESULT result) {
    FrameGeneration::instance().failed(&owner_, std::string(what) + " (" + code(result) + ")");
    return VK_ERROR_OUT_OF_DATE_KHR;
}

VkResult Direct3DPresenter::acquire(VulkanContext& context, VkSemaphore semaphore, uint32_t* image) {
    const uint32_t next = (slot_ + 1) % kSlots;
    if (!waitFor(slots_[next].done)) return lost("the graphics card does not finish", device_->GetDeviceRemovedReason());
    slot_ = next;
    prepared_ = false;
    *image = next;
    // the renderer waits for this one before it draws into the picture: it is free already
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &semaphore;
    // everything Vulkan draws from here on: after the new frames of the last one
    const uint64_t signalled = 0;  // (a binary semaphore: no value)
    const VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo values{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    if (generated_ > 0) {
        const VkCommandBuffer list = slots_[next].hold;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk_.vkBeginCommandBuffer(list, &begin);
        const VkMemoryBarrier order{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        vk_.vkCmdPipelineBarrier(list, all, all, 0, 1, &order, 0, nullptr, 0, nullptr);
        vk_.vkEndCommandBuffer(list);
        values.waitSemaphoreValueCount = 1;
        values.pWaitSemaphoreValues = &generated_;
        values.signalSemaphoreValueCount = 1;
        values.pSignalSemaphoreValues = &signalled;
        submit.pNext = &values;
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &timeline_;
        submit.pWaitDstStageMask = &all;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &slots_[next].hold;
    }
    std::lock_guard lock(context.queueMutex());
    return vk_.vkQueueSubmit(context.queue(), 1, &submit, VK_NULL_HANDLE);
}

void Direct3DPresenter::prepare(VulkanContext& context, rhi::CommandList& cmd, const TemporalFrame& frame, uint32_t frames) {
    // the picture without the UI and the window's have one size
    if (failed_ || frame.outputWidth != extent_.width || frame.outputHeight != extent_.height) return;
    if (std::string why; !inputs(context, std::max(frame.renderWidth, extent_.width), std::max(frame.renderHeight, extent_.height), why)) {
        logError("{} stopped: {}", owner_.name(), why);
        failed_ = true;
        return;
    }
    describe(frame);
    enable(frames);
    prepared_ = true;

    struct Copy {
        VkImage depth, motion, hudless, toDepth, toMotion, toHudless;
        VkBuffer buffer;
        uint32_t width, height, fullWidth, fullHeight, family;
    };
    const Slot& s = slots_[slot_];
    const Copy c{context.nativeImage(frame.depth.texture), context.nativeImage(frame.motion.texture), context.nativeImage(frame.hudless.texture),
                 s.depth.image, s.motion.image, s.hudless.image, depthBuffer_,
                 frame.renderWidth, frame.renderHeight, extent_.width, extent_.height, context.queueFamily()};
    recordVulkan(context, cmd, [c, vk = vk_](VkCommandBuffer list) {
        const auto barrier = [](VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to, VkAccessFlags before, VkAccessFlags after) {
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b.image = image;
            b.subresourceRange = {aspect, 0, 1, 0, 1};
            b.oldLayout = from;
            b.newLayout = to;
            b.srcAccessMask = before;
            b.dstAccessMask = after;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            return b;
        };
        const auto run = [&](std::initializer_list<VkImageMemoryBarrier> barriers) {
            vk.vkCmdPipelineBarrier(list, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr,
                                    static_cast<uint32_t>(barriers.size()), barriers.begin());
        };
        constexpr VkImageAspectFlags kColor = VK_IMAGE_ASPECT_COLOR_BIT, kDepth = VK_IMAGE_ASPECT_DEPTH_BIT;
        constexpr VkImageLayout kRead = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kFrom = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                kTo = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kNew = VK_IMAGE_LAYOUT_UNDEFINED;
        constexpr VkAccessFlags kAll = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        run({barrier(c.depth, kDepth, kRead, kFrom, kAll, VK_ACCESS_TRANSFER_READ_BIT), barrier(c.motion, kColor, kRead, kFrom, kAll, VK_ACCESS_TRANSFER_READ_BIT),
             barrier(c.hudless, kColor, kRead, kFrom, kAll, VK_ACCESS_TRANSFER_READ_BIT), barrier(c.toDepth, kColor, kNew, kTo, 0, VK_ACCESS_TRANSFER_WRITE_BIT),
             barrier(c.toMotion, kColor, kNew, kTo, 0, VK_ACCESS_TRANSFER_WRITE_BIT), barrier(c.toHudless, kColor, kNew, kTo, 0, VK_ACCESS_TRANSFER_WRITE_BIT)});

        // (a blit turns RGBA16F into RG16F, and RGBA8 into the window's BGRA8)
        const auto blit = [&](VkImage from, VkImage to, uint32_t width, uint32_t height) {
            VkImageBlit b{};
            b.srcSubresource = b.dstSubresource = {kColor, 0, 0, 1};
            b.srcOffsets[1] = b.dstOffsets[1] = {static_cast<int32_t>(width), static_cast<int32_t>(height), 1};
            vk.vkCmdBlitImage(list, from, kFrom, to, kTo, 1, &b, VK_FILTER_NEAREST);
        };
        blit(c.motion, c.toMotion, c.width, c.height);
        blit(c.hudless, c.toHudless, c.fullWidth, c.fullHeight);

        VkBufferImageCopy copy{};
        copy.imageExtent = {c.width, c.height, 1};
        copy.imageSubresource = {kDepth, 0, 0, 1};
        // (the frame before used the buffer too)
        VkMemoryBarrier written{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
        vk.vkCmdPipelineBarrier(list, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &written, 0, nullptr, 0, nullptr);
        vk.vkCmdCopyImageToBuffer(list, c.depth, kFrom, c.buffer, 1, &copy);
        written.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        written.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vk.vkCmdPipelineBarrier(list, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &written, 0, nullptr, 0, nullptr);
        copy.imageSubresource.aspectMask = kColor;
        vk.vkCmdCopyBufferToImage(list, c.buffer, c.toDepth, kTo, 1, &copy);

        const auto give = [&](VkImage image) {  // to the other device
            VkImageMemoryBarrier b = barrier(image, kColor, kTo, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
            b.srcQueueFamilyIndex = c.family;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
            return b;
        };
        run({barrier(c.depth, kDepth, kFrom, kRead, 0, kAll), barrier(c.motion, kColor, kFrom, kRead, 0, kAll), barrier(c.hudless, kColor, kFrom, kRead, 0, kAll),
             give(c.toDepth), give(c.toMotion), give(c.toHudless)});
    });
}

void Direct3DPresenter::enable(uint32_t frames) {
    if (frames == frames_ || !swapchain_) return;
    if (!configure(frames)) {
        failed_ = true;
        if (frames_ > 0) configure(0);
        frames = 0;
    }
    frames_ = frames;
}

VkResult Direct3DPresenter::present(VulkanContext& context, VkQueue queue, const VkPresentInfoKHR& info) {
    if (!prepared_) enable(0);  // a menu, a loading screen: only the drawn frames
    Slot& s = slots_[slot_];
    const uint64_t drawn = ++value_;

    // Vulkan: the picture goes to the other device
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VkImageMemoryBarrier give{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    give.image = s.picture.image;
    give.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    give.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;  // as the renderer leaves it
    give.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    give.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    give.srcQueueFamilyIndex = context.queueFamily();
    give.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    vk_.vkBeginCommandBuffer(s.release, &begin);
    vk_.vkCmdPipelineBarrier(s.release, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &give);
    vk_.vkEndCommandBuffer(s.release);
    const std::vector<VkPipelineStageFlags> stages(info.waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    const std::vector<uint64_t> waits(info.waitSemaphoreCount, 0);  // (binary ones: no value)
    VkTimelineSemaphoreSubmitInfo values{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    values.waitSemaphoreValueCount = info.waitSemaphoreCount;
    values.pWaitSemaphoreValues = waits.data();
    values.signalSemaphoreValueCount = 1;
    values.pSignalSemaphoreValues = &drawn;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, &values};
    submit.waitSemaphoreCount = info.waitSemaphoreCount;
    submit.pWaitSemaphores = info.pWaitSemaphores;
    submit.pWaitDstStageMask = stages.data();
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &s.release;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &timeline_;
    {
        std::lock_guard lock(context.queueMutex());
        if (const VkResult r = vk_.vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE); r != VK_SUCCESS) {
            fence_->Signal(drawn);  // (nobody waits for a frame that never comes)
            return r;
        }
    }

    // Direct3D 12: into the library's swapchain
    ComPtr<ID3D12Resource> back;
    HRESULT r = queue_->Wait(fence_.Get(), drawn);
    if (SUCCEEDED(r)) r = swapchain_->GetBuffer(swapchain_->GetCurrentBackBufferIndex(), IID_PPV_ARGS(back.GetAddressOf()));
    if (SUCCEEDED(r)) r = s.allocator->Reset();
    if (SUCCEEDED(r)) r = list_->Reset(s.allocator.Get(), nullptr);
    if (SUCCEEDED(r)) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = back.Get();
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        list_->ResourceBarrier(1, &barrier);
        list_->CopyResource(back.Get(), s.picture.resource.Get());  // (from the common state: it is promoted and decays)
        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        list_->ResourceBarrier(1, &barrier);
        if (prepared_ && frames_ > 0 && !record(list_.Get(), s)) {
            failed_ = true;
            enable(0);
        }
        r = list_->Close();
    }
    if (SUCCEEDED(r)) {
        ID3D12CommandList* const lists[] = {list_.Get()};
        queue_->ExecuteCommandLists(1, lists);
        if (!beforePresent(s, prepared_ && frames_ > 0)) {
            failed_ = true;
            enable(0);
        }
        back.Reset();
        r = swapchain_->Present(syncInterval_, presentFlags_);
    }
    prepared_ = false;
    s.done = ++value_;
    queue_->Signal(fence_.Get(), s.done);
    generated_ = frames_ > 0 && !tryingFrameGeneration("fsr-nowait") ? s.done : 0;
    if (FAILED(r)) return lost("Direct3D 12 does not present", r);
    presented();
    return VK_SUCCESS;
}

}  // namespace me::render
#endif
