#include "FsrFrameGenerator.h"

#include <algorithm>
#include <mutex>

#include "FsrPresenter.h"
#include "me/core/Log.h"

namespace me::render::fsr {

#ifndef _WIN32
class FsrPresenter {};
#endif

VulkanContext* FsrFrameGenerator::shared_ = nullptr;

#ifdef _WIN32
// Submissions a drawn frame is split into: at 16 ms of drawing the queue is free for AMD's about every millisecond.
constexpr uint32_t kFrameParts = 24;
#endif

FsrFrameGenerator::FsrFrameGenerator() = default;
FsrFrameGenerator::~FsrFrameGenerator() = default;

void FsrFrameGenerator::requestDevice([[maybe_unused]] VulkanDeviceRequest& request) {
#ifdef _WIN32
    if (request.apiVersion < VK_API_VERSION_1_2 || !direct3DInstalled()) return;
    for (const char* extension : FsrPresenter::kDeviceExtensions) request.enable(extension);
#endif
}

// AMD's swapchain presents from threads of its own: beside the renderer's queue it needs one to compute on, one to present
// from and one to wait for the display's images on, all different.
FsrFrameGenerator::Queues FsrFrameGenerator::queues(const VulkanContext& context) {
    Queues q;
    const auto& all = context.extraQueues();
    const auto taken = [&](const VulkanContext::ExtraQueue& e) { return &e == q.compute || &e == q.present; };
    // the queues only for computing first: the drawing goes on beside them
    for (const bool graphics : {false, true})
        for (const VulkanContext::ExtraQueue& e : all)
            if (!q.compute && (e.flags & VK_QUEUE_COMPUTE_BIT) && ((e.flags & VK_QUEUE_GRAPHICS_BIT) != 0) == graphics) q.compute = &e;
    for (const VkQueueFlags wanted : {VkQueueFlags(VK_QUEUE_COMPUTE_BIT), VkQueueFlags(VK_QUEUE_TRANSFER_BIT)})
        for (const VulkanContext::ExtraQueue& e : all)
            if (!q.present && !taken(e) && e.present && (e.flags & wanted)) q.present = &e;
    for (const VulkanContext::ExtraQueue& e : all)
        if (!q.acquire && !taken(e)) q.acquire = &e;
    return q;
}

bool FsrFrameGenerator::available(rhi::Device& device, std::string* reason) {
    if (asked_ != &device) {
        reason_.clear();
        useDirect3D_ = false;
        VulkanContext* context = vulkanContext(device);
        if (!context || context->apiVersion() < VK_API_VERSION_1_2) reason_ = "FSR Frame Generation needs Vulkan 1.2";
        else if (!library(&reason_)) {}
#ifdef _WIN32
        else if (std::string why; FsrPresenter::usable(*context, why)) useDirect3D_ = true;
#endif
        else if (versions(*context, FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION) == 0) reason_ = "FSR Frame Generation does not run on this graphics card";
        else if (!queues(*context))
            reason_ = context->extraQueues().empty() ? "FSR Frame Generation works after the next start" : "this graphics driver has too few queues for FSR Frame Generation";
        if (library()) asked_ = &device;
    }
    if (reason) *reason = reason_;
    return reason_.empty();
}

VkResult FsrFrameGenerator::submitShared(uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
    if (!shared_) return VK_ERROR_DEVICE_LOST;
    static PFN_vkQueueSubmit submit = nullptr;
    static VkDevice device = VK_NULL_HANDLE;
    std::lock_guard lock(shared_->queueMutex());
    if (device != shared_->device()) {
        device = shared_->device();
        submit = reinterpret_cast<PFN_vkQueueSubmit>(vulkanFunction(*shared_, "vkQueueSubmit"));
    }
    return submit(shared_->queue(), count, submits, fence);
}

VkResult FsrFrameGenerator::createSwapchain(VulkanContext& context, const VkSwapchainCreateInfoKHR& info, VkSwapchainKHR* swapchain, std::string* error) {
#ifdef _WIN32
    if (useDirect3D_) {
        auto made = std::make_unique<FsrPresenter>(*this);
        std::string why;
        if (made->create(context, info, why)) {
            direct3D_ = std::move(made);
            // AMD puts the drawn picture together on its own queue half a frame late, while the card is at the next frame:
            // in one piece that frame would hold it back until its end.
            context.setFrameParts(tryingFrameGeneration("fsr-whole") ? 0 : kFrameParts);
            // (never given to Vulkan: the renderer only asks whether there is one)
            *swapchain = reinterpret_cast<VkSwapchainKHR>(direct3D_.get());
            logInfo("FSR Frame Generation: on, {}x{}, presents with Direct3D 12", info.imageExtent.width, info.imageExtent.height);
            return VK_SUCCESS;
        }
        made->destroy(context);
        useDirect3D_ = false;
        logWarn("FSR Frame Generation presents with Vulkan, not Direct3D 12: {}", why);
    }
#endif
    const Queues q = queues(context);
    if (!library(error)) return VK_ERROR_INITIALIZATION_FAILED;
    if (!q) {
        if (error) *error = "too few queues";
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    shared_ = &context;
    ffxCreateContextDescFrameGenerationSwapChainVersionVK version{};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_VK;
    version.version = FFX_FRAMEGENERATION_SWAPCHAIN_VK_VERSION;
    ffxCreateContextDescFrameGenerationSwapChainVK create{};
    create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_VK;
    create.header.pNext = &version.header;
    create.physicalDevice = context.physicalDevice();
    create.device = context.device();
    VkSwapchainKHR made = VK_NULL_HANDLE;
    create.swapchain = &made;
    create.createInfo = info;
    create.gameQueue = {context.queue(), context.queueFamily(), &submitShared};
    create.asyncComputeQueue = {q.compute->queue, q.compute->family, nullptr};
    create.presentQueue = {q.present->queue, q.present->family, nullptr};
    create.imageAcquireQueue = {q.acquire->queue, q.acquire->family, nullptr};
    ffxReturnCode_t r = library().create(&swapchainContext_, &create.header, nullptr);
    if (r == FFX_API_RETURN_OK && made) {
        functions_ = {};
        functions_.header.type = FFX_API_QUERY_DESC_TYPE_FGSWAPCHAIN_FUNCTIONS_VK;
        r = library().query(&swapchainContext_, &functions_.header);
        if (r == FFX_API_RETURN_OK && !(functions_.pOutDestroySwapchainFFXAPI && functions_.pOutGetSwapchainImagesKHR && functions_.pOutAcquireNextImageKHR &&
                                        functions_.pOutQueuePresentKHR))
            r = FFX_API_RETURN_ERROR;
    }
    if (r != FFX_API_RETURN_OK || !made) {
        if (error) *error = std::string("its swapchain: ") + resultText(r);
        if (swapchainContext_) library().destroy(&swapchainContext_, nullptr);
        swapchainContext_ = nullptr;
        if (made && functions_.pOutDestroySwapchainFFXAPI) functions_.pOutDestroySwapchainFFXAPI(context.device(), made, nullptr, reinterpret_cast<void*>(made));
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    swapchain_ = *swapchain = made;
    info_ = info;
    info_.pNext = nullptr;
    info_.pQueueFamilyIndices = nullptr;
    transfer_ = info.imageColorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT             ? FFX_API_BACKBUFFER_TRANSFER_FUNCTION_PQ
                : info.imageColorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT ? FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SCRGB
                                                                                 : FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
    failed_ = prepared_ = on_ = false;
    presents_ = 0;
    logInfo("FSR Frame Generation: on, {}x{}, presents with Vulkan", info.imageExtent.width, info.imageExtent.height);
    return VK_SUCCESS;
}

bool FsrFrameGenerator::createGenerator(VulkanContext& context, uint32_t renderWidth, uint32_t renderHeight) {
    if (failed_) return false;
    if (generator_ && renderWidth <= maxRenderWidth_ && renderHeight <= maxRenderHeight_) return true;
    if (generator_) {  // the picture is drawn larger than before
        configure(false, {});
        context.idle();
        library().destroy(&generator_, nullptr);
        generator_ = nullptr;
    }
    maxRenderWidth_ = std::max({maxRenderWidth_, renderWidth, info_.imageExtent.width});
    maxRenderHeight_ = std::max({maxRenderHeight_, renderHeight, info_.imageExtent.height});
    ffxCreateBackendVKDesc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    backend.deviceContext = deviceContext(context);
    ffxCreateContextDescFrameGenerationHudless hudless{};  // the renderer's picture is RGBA8, the window's images may be BGRA8 (in HDR they are the same)
    hudless.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_HUDLESS;
    hudless.header.pNext = &backend.header;
    hudless.hudlessBackBufferFormat = transfer_ == FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB ? uint32_t{FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM}
                                                                                            : ffxApiGetSurfaceFormatVK(info_.imageFormat);
    ffxCreateContextDescFrameGenerationVersion version{};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
    version.header.pNext = &hudless.header;
    version.version = FFX_FRAMEGENERATION_VERSION;
    ffxCreateContextDescFrameGeneration create{};
    create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    create.header.pNext = &version.header;
    create.flags = FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED;
    create.displaySize = {info_.imageExtent.width, info_.imageExtent.height};
    create.maxRenderSize = {maxRenderWidth_, maxRenderHeight_};
    create.backBufferFormat = ffxApiGetSurfaceFormatVK(info_.imageFormat);
    if (const ffxReturnCode_t r = library().create(&generator_, &create.header, nullptr); r != FFX_API_RETURN_OK || !generator_) {
        logError("FSR Frame Generation could not start: {}", resultText(r));
        generator_ = nullptr;
        failed_ = true;
        return false;
    }
    return true;
}

void FsrFrameGenerator::configure(bool on, const FfxApiResource& picture) {
    if (!generator_) return;
    ffxConfigureDescFrameGeneration c{};
    c.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    c.swapChain = reinterpret_cast<void*>(swapchain_);
    c.frameGenerationEnabled = on;
    if (on) {
        c.frameGenerationCallback = [](ffxDispatchDescFrameGeneration* params, void* user) -> ffxReturnCode_t {
            auto& self = *static_cast<FsrFrameGenerator*>(user);
            if (self.transfer_ != FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB) {
                params->backbufferTransferFunction = self.transfer_;
                params->minMaxLuminance[0] = 0.0f;
                params->minMaxLuminance[1] = self.peak_;
            }
            return library().dispatch(&self.generator_, &params->header);
        };
        c.frameGenerationCallbackUserContext = this;
        c.HUDLessColor = picture;
    }
    // (on the renderer's queue: the picture without the UI is one texture, drawn over by the next frame)
    c.allowAsyncWorkloads = false;
    c.generationRect = {0, 0, static_cast<int32_t>(info_.imageExtent.width), static_cast<int32_t>(info_.imageExtent.height)};
    c.frameID = frame_;
    if (const ffxReturnCode_t r = library().configure(&generator_, &c.header); r != FFX_API_RETURN_OK) {
        logError("FSR Frame Generation stopped: {}", resultText(r));
        failed_ = true;
        on = false;
    }
    on_ = on;
}

void FsrFrameGenerator::prepare(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame, uint32_t frames) {
    VulkanContext* context = vulkanContext(device);
#ifdef _WIN32
    if (context && direct3D_ && frames > 0) return direct3D_->prepare(*context, cmd, frame, frames);
#endif
    if (!context || !swapchain_ || frames == 0) return;
    // the UI is told from the game by comparing the two pictures: they have one size
    if (frame.outputWidth != info_.imageExtent.width || frame.outputHeight != info_.imageExtent.height) return;
    if (!createGenerator(*context, frame.renderWidth, frame.renderHeight)) return;
    ++frame_;
    peak_ = frame.hdrPeak;
    configure(true, resource(*context, frame.hudless, FFX_API_RESOURCE_STATE_COMPUTE_READ));
    if (!on_) return;
    prepared_ = true;
    ffxDispatchDescFrameGenerationPrepareV2 d{};
    d.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
    d.frameID = frame_;
    d.renderSize = {frame.renderWidth, frame.renderHeight};
    d.jitterOffset = {frame.jitterX, frame.jitterY};
    d.motionVectorScale = {-static_cast<float>(frame.renderWidth), -static_cast<float>(frame.renderHeight)};
    d.frameTimeDelta = std::clamp(frame.deltaTime * 1000.0f, 0.1f, 1000.0f);
    d.reset = frame.reset;
    d.cameraNear = frame.nearClip;
    d.cameraFar = frame.farClip;
    d.cameraFovAngleVertical = frame.verticalFov;
    d.viewSpaceToMetersFactor = 1.0f;
    d.depth = resource(*context, frame.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.motionVectors = resource(*context, frame.motion, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    const auto put = [](float (&out)[3], const Vec3& v) { out[0] = v.x, out[1] = v.y, out[2] = v.z; };
    put(d.cameraPosition, frame.cameraPosition);
    put(d.cameraUp, frame.cameraUp);
    put(d.cameraRight, frame.cameraRight);
    put(d.cameraForward, frame.cameraForward);
    recordVulkan(*context, cmd, [this, d](VkCommandBuffer list) mutable {
        d.commandList = list;
        if (generator_) library().dispatch(&generator_, &d.header);
    });
}

VkResult FsrFrameGenerator::present([[maybe_unused]] VulkanContext& context, VkQueue queue, const VkPresentInfoKHR& info) {
#ifdef _WIN32
    if (direct3D_) return direct3D_->present(context, queue, info);
#endif
    if (!prepared_ && on_) configure(false, {});  // a menu, a loading screen: only the drawn frames
    prepared_ = false;
    const VkResult r = functions_.pOutQueuePresentKHR(queue, &info);
    if (functions_.pOutGetLastPresentCountFFXAPI) {  // (its thread presents a little later: these are of the frames before)
        const uint64_t presents = functions_.pOutGetLastPresentCountFFXAPI(swapchain_);
        FrameGeneration::instance().shown(static_cast<uint32_t>(presents - presents_));
        presents_ = presents;
    }
    return r;
}

VkResult FsrFrameGenerator::acquire(VulkanContext& context, VkSwapchainKHR swapchain, VkSemaphore semaphore, uint32_t* image) {
#ifdef _WIN32
    if (direct3D_) return direct3D_->acquire(context, semaphore, image);
#endif
    return functions_.pOutAcquireNextImageKHR(context.device(), swapchain, UINT64_MAX, semaphore, VK_NULL_HANDLE, image);
}

VkResult FsrFrameGenerator::swapchainImages(VulkanContext& context, VkSwapchainKHR swapchain, uint32_t* count, VkImage* images) {
#ifdef _WIN32
    if (direct3D_) return direct3D_->images(count, images);
#endif
    return functions_.pOutGetSwapchainImagesKHR(context.device(), swapchain, count, images);
}

void FsrFrameGenerator::setHdrMetadata(VulkanContext& context, VkSwapchainKHR swapchain, const VkHdrMetadataEXT& metadata) {
#ifdef _WIN32
    if (direct3D_) return direct3D_->setHdrMetadata(metadata);
#endif
    if (functions_.pOutSetHdrMetadataEXT) functions_.pOutSetHdrMetadataEXT(context.device(), 1, &swapchain, &metadata);
}

void FsrFrameGenerator::waitIdle(VulkanContext&) {
#ifdef _WIN32
    if (direct3D_) return direct3D_->waitIdle();
#endif
    if (!swapchainContext_) return;
    ffxDispatchDescFrameGenerationSwapChainWaitForPresentsVK wait{};
    wait.header.type = FFX_API_DISPATCH_DESC_TYPE_FGSWAPCHAIN_WAIT_FOR_PRESENTS_VK;
    library().dispatch(&swapchainContext_, &wait.header);
}

void FsrFrameGenerator::destroySwapchain(VulkanContext& context, VkSwapchainKHR swapchain) {
#ifdef _WIN32
    if (direct3D_) {
        context.idle();
        context.setFrameParts(0);
        direct3D_->destroy(context);
        direct3D_.reset();
        return;
    }
#endif
    // AMD's order: no more generated frames, the last presents, the generator, the swapchain's context, the swapchain
    configure(false, {});
    context.idle();
    if (generator_) library().destroy(&generator_, nullptr);
    if (swapchainContext_) library().destroy(&swapchainContext_, nullptr);
    generator_ = swapchainContext_ = nullptr;
    if (functions_.pOutDestroySwapchainFFXAPI) functions_.pOutDestroySwapchainFFXAPI(context.device(), swapchain, nullptr, reinterpret_cast<void*>(swapchain));
    functions_ = {};
    swapchain_ = VK_NULL_HANDLE;
    maxRenderWidth_ = maxRenderHeight_ = 0;
    on_ = prepared_ = false;
    shared_ = nullptr;
}

void FsrFrameGenerator::forgetDevice() { asked_ = nullptr; }

}  // namespace me::render::fsr
