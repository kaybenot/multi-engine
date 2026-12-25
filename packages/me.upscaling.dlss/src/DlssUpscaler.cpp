#include "DlssUpscaler.h"

#include <algorithm>

#include "me/core/Log.h"
#include "me/render/VulkanAddon.h"

namespace me::render::dlss {

bool DlssUpscaler::functions() {
    Streamline& sl = Streamline::instance();
    return sl.feature(sl::kFeatureDLSS, "slDLSSGetOptimalSettings", optimalSettings_) && sl.feature(sl::kFeatureDLSS, "slDLSSSetOptions", setOptions_);
}

bool DlssUpscaler::available(rhi::Device& device, std::string* reason) {
    if (asked_ != &device) {
        reason_.clear();
        VulkanContext* context = vulkanContext(device);
        if (!context) reason_ = "DLSS needs Vulkan";
        else if (Streamline::instance().supported(*context, sl::kFeatureDLSS, &reason_) && !functions()) reason_ = "NVIDIA's DLSS library is another version";
        if (Streamline::instance().running() || !context) asked_ = &device;
    }
    if (reason) *reason = reason_;
    return reason_.empty();
}

bool DlssUpscaler::prepare(rhi::Device& device, const TemporalFrame& frame, std::string* error) {
    if (!available(device, error)) return false;
    View& view = views_[frame.view];
    if (view.mode != sl::DLSSMode::eOff && view.renderWidth == frame.renderWidth && view.renderHeight == frame.renderHeight &&
        view.outputWidth == frame.outputWidth && view.outputHeight == frame.outputHeight)
        return true;
    dropView(device, frame.view);
    if (frame.renderWidth > frame.outputWidth || frame.renderHeight > frame.outputHeight) {
        if (error) *error = "the picture is drawn larger than it is shown";
        return false;
    }
    // the mode whose own size is the nearest and that takes this one
    View made;
    uint32_t best = UINT32_MAX;
    if (frame.renderWidth == frame.outputWidth && frame.renderHeight == frame.outputHeight) {
        made.mode = sl::DLSSMode::eDLAA;
    } else {
        for (const sl::DLSSMode mode : {sl::DLSSMode::eMaxQuality, sl::DLSSMode::eBalanced, sl::DLSSMode::eMaxPerformance, sl::DLSSMode::eUltraPerformance}) {
            sl::DLSSOptions options;
            options.mode = mode;
            options.outputWidth = frame.outputWidth;
            options.outputHeight = frame.outputHeight;
            sl::DLSSOptimalSettings s;
            if (optimalSettings_(options, s) != sl::Result::eOk || s.optimalRenderWidth == 0) continue;
            // (a pixel of rounding either way)
            const uint32_t minWidth = std::min(s.renderWidthMin, s.optimalRenderWidth), maxWidth = std::max(s.renderWidthMax, s.optimalRenderWidth);
            if (frame.renderWidth + 1 < minWidth || frame.renderWidth > maxWidth + 1) continue;
            const uint32_t away = std::max(s.optimalRenderWidth, frame.renderWidth) - std::min(s.optimalRenderWidth, frame.renderWidth);
            if (away >= best) continue;
            best = away;
            made.mode = mode;
        }
    }
    if (made.mode == sl::DLSSMode::eOff) {
        if (error) *error = "DLSS takes pictures from a third of the size up to the full size";
        return false;
    }
    made.renderWidth = frame.renderWidth;
    made.renderHeight = frame.renderHeight;
    made.outputWidth = frame.outputWidth;
    made.outputHeight = frame.outputHeight;
    logInfo("DLSS: {}x{} -> {}x{}", made.renderWidth, made.renderHeight, made.outputWidth, made.outputHeight);
    views_[frame.view] = made;
    return true;
}

void DlssUpscaler::record(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame) {
    const auto at = views_.find(frame.view);
    VulkanContext* context = vulkanContext(device);
    if (at == views_.end() || !context) return;
    Streamline& streamline = Streamline::instance();
    sl::FrameToken* token = streamline.token(frame.frame);
    if (!token) return;
    const sl::ViewportHandle viewport(frame.view);
    sl::DLSSOptions options;
    options.mode = at->second.mode;
    options.outputWidth = frame.outputWidth;
    options.outputHeight = frame.outputHeight;
    options.colorBuffersHDR = sl::eTrue;
    options.useAutoExposure = sl::eTrue;  // (the exposure in the picture is the camera's, its range the scene's)
    report("options", setOptions_(viewport, options));
    TemporalFrame constants = frame;
    constants.reset = frame.reset || at->second.fresh;
    at->second.fresh = false;
    streamline.setConstants(constants, viewport);

    struct Images {
        sl::Resource color, depth, motion, output;
    };
    const Images images{resource(*context, frame.color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
                        resource(*context, frame.depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
                        resource(*context, frame.motion, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL), resource(*context, frame.output, VK_IMAGE_LAYOUT_GENERAL)};
    const sl::Extent small{0, 0, frame.renderWidth, frame.renderHeight}, full{0, 0, frame.outputWidth, frame.outputHeight};
    recordVulkan(*context, cmd, [images, small, full, viewport, token](VkCommandBuffer list) {
        Images i = images;
        const auto life = sl::ResourceLifecycle::eValidUntilEvaluate;
        sl::ResourceTag color(&i.color, sl::kBufferTypeScalingInputColor, life, &small);
        sl::ResourceTag output(&i.output, sl::kBufferTypeScalingOutputColor, life, &full);
        sl::ResourceTag depth(&i.depth, sl::kBufferTypeDepth, life, &small);
        sl::ResourceTag motion(&i.motion, sl::kBufferTypeMotionVectors, life, &small);
        const sl::BaseStructure* inputs[] = {&viewport, &color, &output, &depth, &motion};
        report("upscaling", Streamline::instance().slEvaluateFeature(sl::kFeatureDLSS, *token, inputs, static_cast<uint32_t>(std::size(inputs)), list));
    });
}

void DlssUpscaler::dropView(rhi::Device& device, uint32_t view) {
    const auto at = views_.find(view);
    if (at == views_.end()) return;
    if (at->second.mode != sl::DLSSMode::eOff && !at->second.fresh) {
        vulkanContext(device)->idle();  // (Streamline frees at once; the view may be drawn again under the same number)
        Streamline::instance().slFreeResources(sl::kFeatureDLSS, sl::ViewportHandle(view));
    }
    views_.erase(at);
}

void DlssUpscaler::forgetDevice() {
    views_.clear();  // (slShutdown frees everything)
    asked_ = nullptr;
}

}  // namespace me::render::dlss
