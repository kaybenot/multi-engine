#include "DlssFrameGenerator.h"

#include <algorithm>

#include "me/core/Log.h"

namespace me::render::dlss {
namespace {

const sl::ViewportHandle kViewport(0x4D45u);  // its own: the views of the upscaler have numbers from 0

}  // namespace

bool DlssFrameGenerator::available(rhi::Device& device, std::string* reason) {
    if (asked_ != &device) {
        reason_.clear();
        VulkanContext* context = vulkanContext(device);
        Streamline& s = Streamline::instance();
        if (!context) reason_ = "DLSS Frame Generation needs Vulkan";
        else if (s.supported(*context, sl::kFeatureDLSS_G, &reason_)) s.supported(*context, sl::kFeatureReflex, &reason_);
        if (s.running() || !context) asked_ = &device;
    }
    if (reason) *reason = reason_;
    return reason_.empty();
}

void DlssFrameGenerator::deviceCreated(VulkanContext&) {
    Streamline& s = Streamline::instance();
    if (!s.running()) return;
    loaded_ = s.slSetFeatureLoaded(sl::kFeatureDLSS_G, false) != sl::Result::eOk;  // (loaded, it costs a copy of every frame)
}

VkResult DlssFrameGenerator::createSwapchain(VulkanContext& context, const VkSwapchainCreateInfoKHR& info, VkSwapchainKHR* swapchain, std::string* error) {
    Streamline& s = Streamline::instance();
    if (!loaded_) loaded_ = s.running() && s.slSetFeatureLoaded(sl::kFeatureDLSS_G, true) == sl::Result::eOk;
    if (!loaded_ || !s.feature(sl::kFeatureDLSS_G, "slDLSSGSetOptions", setOptions_) || !s.feature(sl::kFeatureDLSS_G, "slDLSSGGetState", getState_) ||
        !s.feature(sl::kFeatureReflex, "slReflexSetOptions", reflexOptions_) || !s.feature(sl::kFeatureReflex, "slReflexSleep", reflexSleep_) ||
        !s.feature(sl::kFeaturePCL, "slPCLSetMarker", setMarker_)) {
        if (error) *error = "NVIDIA's libraries did not load it";
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    // with Vulkan it paces the frames itself and does not go with vsync
    VkSwapchainCreateInfoKHR create = info;
    if (create.presentMode == VK_PRESENT_MODE_FIFO_KHR || create.presentMode == VK_PRESENT_MODE_FIFO_RELAXED_KHR) {
        const auto modes = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>(vulkanFunction(context, "vkGetPhysicalDeviceSurfacePresentModesKHR"));
        uint32_t count = 0;
        if (modes) modes(context.physicalDevice(), context.surface(), &count, nullptr);
        std::vector<VkPresentModeKHR> all(count);
        if (modes) modes(context.physicalDevice(), context.surface(), &count, all.data());
        for (const VkPresentModeKHR wanted : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR})
            if (std::find(all.begin(), all.end(), wanted) != all.end()) create.presentMode = wanted;
    }
    const VkResult r = VulkanFrameGenerator::createSwapchain(context, create, swapchain, error);
    if (r != VK_SUCCESS) return r;
    extent_ = info.imageExtent;
    sl::ReflexOptions reflex;
    reflex.mode = sl::eLowLatency;
    report("Reflex", reflexOptions_(reflex));
    sl::DLSSGState state;
    if (getState_(kViewport, state, nullptr) == sl::Result::eOk) maxFrames_ = std::max(state.numFramesToGenerateMax, 1u);
    logInfo("DLSS Frame Generation: on, up to {} new frames for a drawn one", maxFrames_);
    return r;
}

void DlssFrameGenerator::destroySwapchain(VulkanContext& context, VkSwapchainKHR swapchain) {
    set(0);
    context.idle();
    Streamline& s = Streamline::instance();
    if (reflexOptions_) reflexOptions_(sl::ReflexOptions{});
    if (s.running()) s.slFreeResources(sl::kFeatureDLSS_G, kViewport);
    VulkanFrameGenerator::destroySwapchain(context, swapchain);
    if (s.running()) loaded_ = s.slSetFeatureLoaded(sl::kFeatureDLSS_G, false) != sl::Result::eOk;
    setOptions_ = nullptr;
    getState_ = nullptr;
    reflexOptions_ = nullptr;
    reflexSleep_ = nullptr;
    setMarker_ = nullptr;
    prepared_ = false;
}

void DlssFrameGenerator::set(uint32_t frames) {
    if (frames == on_ || !setOptions_) return;
    sl::DLSSGOptions options;
    options.mode = frames ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff;
    options.numFramesToGenerate = std::max(frames, 1u);
    options.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;  // (a menu opened and closed: no hitch)
    const sl::Result r = setOptions_(kViewport, options);
    report("frame generation", r);
    on_ = r == sl::Result::eOk ? frames : 0;
}

void DlssFrameGenerator::prepare(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame, uint32_t frames) {
    VulkanContext* context = vulkanContext(device);
    Streamline& s = Streamline::instance();
    if (!context || !setOptions_ || frames == 0) return;
    if (frame.outputWidth != extent_.width || frame.outputHeight != extent_.height) return;  // the picture and the window have one size
    sl::FrameToken* token = s.token(frame.frame);
    if (!token) return;
    s.setConstants(frame, kViewport);
    set(std::min(frames, maxFrames_));
    prepared_ = true;
    struct Images {
        sl::Resource depth, motion, hudless;
    };
    const Images images{resource(*context, frame.depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
                        resource(*context, frame.motion, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
                        resource(*context, frame.hudless, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)};
    const sl::Extent small{0, 0, frame.renderWidth, frame.renderHeight}, full{0, 0, frame.outputWidth, frame.outputHeight};
    recordVulkan(*context, cmd, [images, small, full, token](VkCommandBuffer list) {
        Images i = images;
        // (the render graph may use the images again later in the frame: Streamline copies what it needs)
        const sl::ResourceTag tags[] = {{&i.depth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow, &small},
                                        {&i.motion, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow, &small},
                                        {&i.hudless, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eOnlyValidNow, &full}};
        report("frame generation", Streamline::instance().slSetTagForFrame(*token, kViewport, tags, static_cast<uint32_t>(std::size(tags)), list));
    });
}

VkResult DlssFrameGenerator::present(VulkanContext& context, VkQueue queue, const VkPresentInfoKHR& info) {
    if (!prepared_) set(0);  // a menu, a loading screen: only the drawn frames
    prepared_ = false;
    const VkResult r = VulkanFrameGenerator::present(context, queue, info);
    sl::DLSSGState state;  // (it counts since the last time it was asked)
    if (on_ && getState_ && getState_(kViewport, state, nullptr) == sl::Result::eOk && state.numFramesActuallyPresented > 0)
        FrameGeneration::instance().shown(state.numFramesActuallyPresented);
    return r;
}

void DlssFrameGenerator::marker(FrameMarker marker, uint64_t frame) {
    if (!setMarker_) return;
    sl::FrameToken* token = Streamline::instance().token(frame);
    if (!token) return;
    switch (marker) {
        case FrameMarker::FrameStart: reflexSleep_(*token); break;
        case FrameMarker::SimulationStart: setMarker_(sl::PCLMarker::eSimulationStart, *token); break;
        case FrameMarker::SimulationEnd: setMarker_(sl::PCLMarker::eSimulationEnd, *token); break;
        case FrameMarker::RenderSubmitStart: setMarker_(sl::PCLMarker::eRenderSubmitStart, *token); break;
        case FrameMarker::RenderSubmitEnd: setMarker_(sl::PCLMarker::eRenderSubmitEnd, *token); break;
        case FrameMarker::PresentStart: setMarker_(sl::PCLMarker::ePresentStart, *token); break;
        case FrameMarker::PresentEnd: setMarker_(sl::PCLMarker::ePresentEnd, *token); break;
    }
}

}  // namespace me::render::dlss
