#include "XessFrameGenerator.h"

#include "XessPresenter.h"
#include "me/core/Log.h"
#include "me/render/VulkanContext.h"

namespace me::render::xess {

XessFrameGenerator::XessFrameGenerator() = default;
XessFrameGenerator::~XessFrameGenerator() = default;

#ifdef _WIN32

void XessFrameGenerator::requestDevice(VulkanDeviceRequest& request) {
    if (request.apiVersion < VK_API_VERSION_1_2 || !fgLibrary()) return;
    for (const char* extension : Presenter::kDeviceExtensions) request.enable(extension);
}

bool XessFrameGenerator::available(rhi::Device& device, std::string* reason) {
    if (asked_ != &device) {
        reason_.clear();
        maxFrames_ = 1;
        VulkanContext* context = vulkanContext(device);
        if (!context || context->apiVersion() < VK_API_VERSION_1_2) reason_ = "XeSS Frame Generation needs Vulkan 1.2";
        else if (fgLibrary(&reason_)) maxFrames_ = Presenter::probe(*context, reason_);
        if (fgLibrary()) asked_ = &device;  // (else asked again: the files may come)
    }
    if (reason) *reason = reason_;
    return reason_.empty();
}

uint32_t XessFrameGenerator::maxFrames(rhi::Device& device) { return available(device, nullptr) ? maxFrames_ : 1; }

void XessFrameGenerator::prepare(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame, uint32_t frames) {
    VulkanContext* context = vulkanContext(device);
    if (context && presenter_ && frames > 0) presenter_->prepare(*context, cmd, frame, frames);
}

void XessFrameGenerator::marker(FrameMarker marker, uint64_t frame) {
    if (presenter_) presenter_->marker(marker, frame);
}

VkResult XessFrameGenerator::createSwapchain(VulkanContext& context, const VkSwapchainCreateInfoKHR& info, VkSwapchainKHR* swapchain, std::string* error) {
    auto made = std::make_unique<Presenter>(*this);
    std::string why;
    if (!made->create(context, info, maxFrames_, why)) {
        made->destroy(context);
        if (error) *error = why;
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    presenter_ = std::move(made);
    // (never given to Vulkan: the renderer only asks whether there is one)
    *swapchain = reinterpret_cast<VkSwapchainKHR>(presenter_.get());
    logInfo("XeSS Frame Generation: on, {}x{}, up to {} new frames for a drawn one", info.imageExtent.width, info.imageExtent.height, maxFrames_);
    return VK_SUCCESS;
}

void XessFrameGenerator::destroySwapchain(VulkanContext& context, VkSwapchainKHR) {
    if (!presenter_) return;
    context.idle();
    presenter_->destroy(context);
    presenter_.reset();
}

VkResult XessFrameGenerator::swapchainImages(VulkanContext&, VkSwapchainKHR, uint32_t* count, VkImage* images) {
    return presenter_ ? presenter_->images(count, images) : VK_ERROR_SURFACE_LOST_KHR;
}

VkResult XessFrameGenerator::acquire(VulkanContext& context, VkSwapchainKHR, VkSemaphore semaphore, uint32_t* image) {
    return presenter_ ? presenter_->acquire(context, semaphore, image) : VK_ERROR_OUT_OF_DATE_KHR;
}

VkResult XessFrameGenerator::present(VulkanContext& context, VkQueue queue, const VkPresentInfoKHR& info) {
    return presenter_ ? presenter_->present(context, queue, info) : VK_ERROR_OUT_OF_DATE_KHR;
}

void XessFrameGenerator::waitIdle(VulkanContext&) {
    if (presenter_) presenter_->waitIdle();
}

#else

void XessFrameGenerator::requestDevice(VulkanDeviceRequest&) {}
bool XessFrameGenerator::available(rhi::Device&, std::string* reason) {
    reason_ = "XeSS Frame Generation runs on Windows only";
    if (reason) *reason = reason_;
    return false;
}
uint32_t XessFrameGenerator::maxFrames(rhi::Device&) { return maxFrames_; }
void XessFrameGenerator::prepare(rhi::Device&, rhi::CommandList&, const TemporalFrame&, uint32_t) {}
void XessFrameGenerator::marker(FrameMarker, uint64_t) {}
VkResult XessFrameGenerator::createSwapchain(VulkanContext&, const VkSwapchainCreateInfoKHR&, VkSwapchainKHR*, std::string*) {
    return VK_ERROR_INITIALIZATION_FAILED;
}
void XessFrameGenerator::destroySwapchain(VulkanContext&, VkSwapchainKHR) {}
VkResult XessFrameGenerator::swapchainImages(VulkanContext&, VkSwapchainKHR, uint32_t*, VkImage*) { return VK_ERROR_SURFACE_LOST_KHR; }
VkResult XessFrameGenerator::acquire(VulkanContext&, VkSwapchainKHR, VkSemaphore, uint32_t*) { return VK_ERROR_SURFACE_LOST_KHR; }
VkResult XessFrameGenerator::present(VulkanContext&, VkQueue, const VkPresentInfoKHR&) { return VK_ERROR_SURFACE_LOST_KHR; }
void XessFrameGenerator::waitIdle(VulkanContext&) {}

#endif

void XessFrameGenerator::forgetDevice() { asked_ = nullptr; }

}  // namespace me::render::xess
