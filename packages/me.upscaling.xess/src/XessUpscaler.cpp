#include "XessUpscaler.h"

#include <algorithm>
#include <cmath>

#include "me/core/Log.h"
#include "me/render/VulkanAddon.h"
#include "me/render/VulkanContext.h"

namespace me::render::xess {
namespace {

void message(const char* text, xess_logging_level_t level) {
    if (level == XESS_LOGGING_LEVEL_ERROR) logError("XeSS: {}", text);
    else logWarn("XeSS: {}", text);
}

xess_vk_image_view_info image(const VulkanContext& context, const FrameImage& from, VkImageAspectFlags aspect) {
    const rhi::TextureDesc& d = context.textureDesc(from.texture);
    xess_vk_image_view_info info{};
    info.imageView = context.nativeView(from.view);
    info.image = context.nativeImage(from.texture);
    info.subresourceRange = {aspect, 0, 1, 0, 1};
    info.format = static_cast<VkFormat>(d.format);
    info.width = d.width;
    info.height = d.height;
    return info;
}

}  // namespace

bool qualityFor(const Library& lib, xess_context_handle_t context, uint32_t renderWidth, uint32_t renderHeight, uint32_t outputWidth, uint32_t outputHeight,
                xess_quality_settings_t& out) {
    const xess_2d_t output{outputWidth, outputHeight};
    uint32_t best = UINT32_MAX;
    for (int q = XESS_QUALITY_SETTING_ULTRA_PERFORMANCE; q <= XESS_QUALITY_SETTING_AA; ++q) {
        xess_2d_t optimal{}, least{}, most{};
        if (lib.xessGetOptimalInputResolution(context, &output, static_cast<xess_quality_settings_t>(q), &optimal, &least, &most) < 0) continue;
        // (a pixel of rounding either way)
        if (renderWidth + 1 < least.x || renderHeight + 1 < least.y || renderWidth > most.x + 1 || renderHeight > most.y + 1) continue;
        const uint32_t away = optimal.x > renderWidth ? optimal.x - renderWidth : renderWidth - optimal.x;
        if (away >= best) continue;
        best = away;
        out = static_cast<xess_quality_settings_t>(q);
    }
    return best != UINT32_MAX;
}

bool XessUpscaler::available(rhi::Device& device, std::string* reason) {
    if (asked_ != &device) {
        reason_.clear();
        VulkanContext* context = vulkanContext(device);
        const Library& lib = library(&reason_);
        if (!context) {
            reason_ = "XeSS needs Vulkan";
        } else if (lib) {
            xess_context_handle_t probe = nullptr;
            const xess_result_t r = lib.xessVKCreateContext(context->instance(), context->physicalDevice(), context->device(), &probe);
            if (r < 0 || !probe) reason_ = resultText(r);
            else lib.xessDestroyContext(probe);
        }
        if (lib) asked_ = &device;  // (else asked again: the files may come)
    }
    if (reason) *reason = reason_;
    return reason_.empty();
}

int XessUpscaler::preference(rhi::Device& device) { return vulkanVendorId(device) == 0x8086 ? 3 : 1; }

float XessUpscaler::mipBias(float scale) const { return std::log2(std::clamp(scale, 0.01f, 1.0f)); }  // (Intel's own advice: no more than this)

bool XessUpscaler::prepare(rhi::Device& device, const TemporalFrame& frame, std::string* error) {
    if (!available(device, error)) return false;
    View& view = views_[frame.view];
    if (view.context && view.renderWidth == frame.renderWidth && view.renderHeight == frame.renderHeight && view.outputWidth == frame.outputWidth &&
        view.outputHeight == frame.outputHeight)
        return true;
    dropView(device, frame.view);
    const Library& lib = library();
    VulkanContext& context = *vulkanContext(device);
    View made;
    xess_result_t r = lib.xessVKCreateContext(context.instance(), context.physicalDevice(), context.device(), &made.context);
    if (r < 0 || !made.context) {
        if (error) *error = resultText(r);
        return false;
    }
    lib.xessSetLoggingCallback(made.context, XESS_LOGGING_LEVEL_WARNING, &message);
    xess_vk_init_params_t init{};
    init.outputResolution = {frame.outputWidth, frame.outputHeight};
    init.initFlags = XESS_INIT_FLAG_INVERTED_DEPTH;
    if (!qualityFor(lib, made.context, frame.renderWidth, frame.renderHeight, frame.outputWidth, frame.outputHeight, init.qualitySetting)) {
        lib.xessDestroyContext(made.context);
        if (error) *error = "XeSS takes pictures from a third of the size up to the full size";
        return false;
    }
    r = lib.xessVKInit(made.context, &init);
    // ours: now - before in uv; XeSS's: the way back, in pixels
    if (r >= 0) r = lib.xessSetVelocityScale(made.context, -static_cast<float>(frame.renderWidth), -static_cast<float>(frame.renderHeight));
    if (r < 0) {
        lib.xessDestroyContext(made.context);
        if (error) *error = resultText(r);
        return false;
    }
    made.renderWidth = frame.renderWidth;
    made.renderHeight = frame.renderHeight;
    made.outputWidth = frame.outputWidth;
    made.outputHeight = frame.outputHeight;
    xess_version_t version{};
    lib.xessGetVersion(&version);
    logInfo("XeSS {}.{}.{}: {}x{} -> {}x{}", version.major, version.minor, version.patch, made.renderWidth, made.renderHeight, made.outputWidth,
            made.outputHeight);
    views_[frame.view] = made;
    return true;
}

void XessUpscaler::record(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame) {
    const auto at = views_.find(frame.view);
    VulkanContext* context = vulkanContext(device);
    if (at == views_.end() || !at->second.context || !context) return;
    xess_vk_execute_params_t p{};
    p.colorTexture = image(*context, frame.color, VK_IMAGE_ASPECT_COLOR_BIT);
    p.velocityTexture = image(*context, frame.motion, VK_IMAGE_ASPECT_COLOR_BIT);
    p.depthTexture = image(*context, frame.depth, VK_IMAGE_ASPECT_DEPTH_BIT);
    p.outputTexture = image(*context, frame.output, VK_IMAGE_ASPECT_COLOR_BIT);
    p.jitterOffsetX = frame.jitterX;
    p.jitterOffsetY = frame.jitterY;
    p.exposureScale = 1.0f;  // (the picture comes with the camera's exposure in it)
    p.resetHistory = frame.reset || at->second.fresh ? 1 : 0;
    p.inputWidth = frame.renderWidth;
    p.inputHeight = frame.renderHeight;
    at->second.fresh = false;
    recordVulkan(*context, cmd, [p, xess = at->second.context](VkCommandBuffer list) {
        if (const xess_result_t r = library().xessVKExecute(xess, list, &p); r < 0) {
            static xess_result_t said = XESS_RESULT_SUCCESS;
            if (said != r) logError("XeSS: upscaling failed: {}", resultText(r));
            said = r;
        }
    });
}

void XessUpscaler::dropView(rhi::Device& device, uint32_t view) {
    const auto at = views_.find(view);
    if (at == views_.end()) return;
    if (xess_context_handle_t old = at->second.context) device.defer([old] { library().xessDestroyContext(old); });
    views_.erase(at);
}

void XessUpscaler::forgetDevice() {
    for (auto& [id, view] : views_)
        if (view.context) library().xessDestroyContext(view.context);
    views_.clear();
    asked_ = nullptr;
}

}  // namespace me::render::xess
