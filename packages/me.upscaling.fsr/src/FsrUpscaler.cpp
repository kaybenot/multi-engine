#include "FsrUpscaler.h"

#include <algorithm>

#include "me/core/Log.h"
#include "me/render/VulkanAddon.h"

namespace me::render::fsr {

bool FsrUpscaler::available(rhi::Device& device, std::string* reason) {
    if (asked_ != &device) {
        reason_.clear();
        VulkanContext* context = vulkanContext(device);
        if (!context || context->apiVersion() < VK_API_VERSION_1_2) reason_ = "FSR needs Vulkan 1.2";
        else if (!library(&reason_)) {}
        else if (versions(*context, FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE) == 0) reason_ = "FSR does not run on this graphics card";
        if (library()) asked_ = &device;  // (else asked again: the files may come)
    }
    if (reason) *reason = reason_;
    return reason_.empty();
}

int FsrUpscaler::preference(rhi::Device& device) {
    return vulkanVendorId(device) == 0x1002 ? 3 : 2;  // AMD's own cards have a version of it with a network of its own
}

bool FsrUpscaler::prepare(rhi::Device& device, const TemporalFrame& frame, std::string* error) {
    if (!available(device, error)) return false;
    View& view = views_[frame.view];
    if (view.context && view.renderWidth == frame.renderWidth && view.renderHeight == frame.renderHeight && view.outputWidth == frame.outputWidth &&
        view.outputHeight == frame.outputHeight)
        return true;
    dropView(device, frame.view);
    if (frame.renderWidth > frame.outputWidth || frame.renderHeight > frame.outputHeight) {
        if (error) *error = "the picture is drawn larger than it is shown";
        return false;
    }
    VulkanContext& context = *vulkanContext(device);
    ffxCreateBackendVKDesc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    backend.deviceContext = deviceContext(context);
    ffxCreateContextDescUpscaleVersion version{};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
    version.header.pNext = &backend.header;
    version.version = FFX_UPSCALER_VERSION;
    ffxCreateContextDescUpscale create{};
    create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    create.header.pNext = &version.header;
    // (no auto exposure: the picture comes with the camera's exposure in it)
    create.flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_DEPTH_INVERTED;
    create.maxRenderSize = {frame.renderWidth, frame.renderHeight};
    create.maxUpscaleSize = {frame.outputWidth, frame.outputHeight};
    create.fpMessage = &message;
    View made;
    if (const ffxReturnCode_t r = library().create(&made.context, &create.header, nullptr); r != FFX_API_RETURN_OK || !made.context) {
        if (error) *error = resultText(r);
        return false;
    }
    made.renderWidth = frame.renderWidth;
    made.renderHeight = frame.renderHeight;
    made.outputWidth = frame.outputWidth;
    made.outputHeight = frame.outputHeight;
    ffxQueryGetProviderVersion provider{};
    provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (library().query(&made.context, &provider.header) == FFX_API_RETURN_OK && provider.versionName)
        logInfo("FSR {}: {}x{} -> {}x{}", provider.versionName, made.renderWidth, made.renderHeight, made.outputWidth, made.outputHeight);
    views_[frame.view] = made;
    return true;
}

void FsrUpscaler::record(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame) {
    const auto at = views_.find(frame.view);
    VulkanContext* context = vulkanContext(device);
    if (at == views_.end() || !at->second.context || !context) return;
    ffxDispatchDescUpscale d{};
    d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    d.color = resource(*context, frame.color, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.depth = resource(*context, frame.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.motionVectors = resource(*context, frame.motion, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.output = resource(*context, frame.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    d.jitterOffset = {frame.jitterX, frame.jitterY};
    // ours: now - before in uv; FSR's: the way back, in pixels
    d.motionVectorScale = {-static_cast<float>(frame.renderWidth), -static_cast<float>(frame.renderHeight)};
    d.renderSize = {frame.renderWidth, frame.renderHeight};
    d.upscaleSize = {frame.outputWidth, frame.outputHeight};
    d.enableSharpening = frame.sharpness > 0.0f;
    d.sharpness = std::clamp(frame.sharpness, 0.0f, 1.0f);
    d.frameTimeDelta = std::clamp(frame.deltaTime * 1000.0f, 0.1f, 1000.0f);
    d.preExposure = std::max(frame.preExposure, 1e-30f);
    d.reset = frame.reset || at->second.fresh;
    d.cameraNear = frame.nearClip;
    d.cameraFar = frame.farClip;
    d.cameraFovAngleVertical = frame.verticalFov;
    d.viewSpaceToMetersFactor = 1.0f;
    at->second.fresh = false;
    recordVulkan(*context, cmd, [d, ffx = at->second.context](VkCommandBuffer list) mutable {
        d.commandList = list;
        if (const ffxReturnCode_t r = library().dispatch(&ffx, &d.header); r != FFX_API_RETURN_OK) {
            static ffxReturnCode_t said = FFX_API_RETURN_OK;
            if (said != r) logError("FSR: upscaling failed: {}", resultText(r));
            said = r;
        }
    });
}

void FsrUpscaler::dropView(rhi::Device& device, uint32_t view) {
    const auto at = views_.find(view);
    if (at == views_.end()) return;
    if (ffxContext old = at->second.context)
        device.defer([old]() mutable { library().destroy(&old, nullptr); });
    views_.erase(at);
}

void FsrUpscaler::forgetDevice() {
    for (auto& [id, view] : views_)
        if (view.context) library().destroy(&view.context, nullptr);
    views_.clear();
    asked_ = nullptr;
}

}  // namespace me::render::fsr
