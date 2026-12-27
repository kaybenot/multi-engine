#ifdef _WIN32
#define ME_FSR_DIRECT3D  // AMD's headers for it (FsrHeaders.h)
#include "FsrPresenter.h"

#include <algorithm>
#include <chrono>

#include "me/core/Log.h"

namespace me::render::fsr {

bool FsrPresenter::usable(VulkanContext& context, std::string& why) {
    const Library& lib = direct3DLibrary(&why);
    if (!lib) return false;
    const ComPtr<ID3D12Device> device = probe(context, why);
    if (!device) return false;
    uint64_t count = 0;
    ffxQueryDescGetVersions query{};
    query.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    query.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    query.device = device.Get();
    query.outputCount = &count;
    if (lib.query(nullptr, &query.header) == FFX_API_RETURN_OK && count > 0) return true;
    why = "FSR Frame Generation does not run on this graphics card";
    return false;
}

bool FsrPresenter::createSwapchain(HWND window, const DXGI_SWAP_CHAIN_DESC1& desc, const VkSwapchainCreateInfoKHR& info, std::string& why) {
    const Library& lib = direct3DLibrary(&why);
    if (!lib) return false;
    // AMD's shaders write the new frame into a picture of the window's format
    D3D12_FEATURE_DATA_FORMAT_SUPPORT can{desc.Format, D3D12_FORMAT_SUPPORT1_NONE, D3D12_FORMAT_SUPPORT2_NONE};
    if (FAILED(device_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &can, sizeof(can))) || !(can.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE)) {
        why = "the window's format";
        return false;
    }
    format_ = desc.Format;
    DXGI_SWAP_CHAIN_DESC1 wanted = desc;
    if (!tryingFrameGeneration("fsr-buffers"))
    wanted.BufferCount = 2;  // (AMD: enough, it has three more for the display; a third is only a frame more of delay)
    ffxCreateContextDescFrameGenerationSwapChainVersionDX12 version{};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12;
    version.version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION;
    ffxCreateContextDescFrameGenerationSwapChainForHwndDX12 create{};
    create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12;
    create.header.pNext = &version.header;
    create.swapchain = swapchain_.ReleaseAndGetAddressOf();
    create.hwnd = window;
    create.desc = &wanted;
    create.dxgiFactory = factory_.Get();
    create.gameQueue = queue_.Get();
    if (const ffxReturnCode_t r = lib.create(&swapchainContext_, &create.header, nullptr); r != FFX_API_RETURN_OK || !swapchain_) {
        why = std::string("its swapchain: ") + resultText(r);
        return false;
    }
    transfer_ = info.imageColorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT             ? FFX_API_BACKBUFFER_TRANSFER_FUNCTION_PQ
                : info.imageColorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT ? FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SCRGB
                                                                                 : FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
    presents_ = 0;
    if (tryingFrameGeneration("fsr-tuning")) {
        FfxApiSwapchainFramePacingTuning tuning{0.01f, 0.3f, false, 2, false};
        ffxConfigureDescFrameGenerationSwapChainKeyValueDX12 set{};
        set.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_KEYVALUE_DX12;
        set.key = FFX_API_CONFIGURE_FG_SWAPCHAIN_KEY_FRAMEPACINGTUNING;
        set.ptr = &tuning;
        lib.configure(&swapchainContext_, &set.header);
    }
    if (const char* const what = std::getenv("ME_FG_TRY")) logInfo("FSR Frame Generation: trying {}", what);
    return true;
}

// AMD's order: no more generated frames, the last presents, the generator, the swapchain's context, the swapchain.
void FsrPresenter::destroySwapchain() {
    destroyGenerator();
    if (swapchainContext_) direct3DLibrary().destroy(&swapchainContext_, nullptr);
    swapchainContext_ = nullptr;
    swapchain_.Reset();
    maxRenderWidth_ = maxRenderHeight_ = 0;
}

void FsrPresenter::destroyGenerator() {
    const Library& lib = direct3DLibrary();
    if (generator_) set(false, nullptr);
    if (swapchainContext_) {
        ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 wait{};
        wait.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12;
        lib.dispatch(&swapchainContext_, &wait.header);
    }
    if (generator_) {
        waitIdle();
        lib.destroy(&generator_, nullptr);
    }
    generator_ = nullptr;
}

bool FsrPresenter::createGenerator() {
    if (generator_ && frame_.renderSize.width <= maxRenderWidth_ && frame_.renderSize.height <= maxRenderHeight_) return true;
    destroyGenerator();  // the picture is drawn larger than before
    maxRenderWidth_ = std::max({maxRenderWidth_, frame_.renderSize.width, extent_.width});
    maxRenderHeight_ = std::max({maxRenderHeight_, frame_.renderSize.height, extent_.height});
    ffxCreateBackendDX12Desc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.device = device_.Get();
    ffxCreateContextDescFrameGenerationVersion version{};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
    version.header.pNext = &backend.header;
    version.version = FFX_FRAMEGENERATION_VERSION;
    ffxCreateContextDescFrameGeneration create{};
    create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    create.header.pNext = &version.header;
    create.flags = FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED;
    create.displaySize = {extent_.width, extent_.height};
    create.maxRenderSize = {maxRenderWidth_, maxRenderHeight_};
    create.backBufferFormat = ffxApiGetSurfaceFormatDX12(format_);  // (the picture without the UI has it too: Direct3DPresenter)
    if (const ffxReturnCode_t r = direct3DLibrary().create(&generator_, &create.header, nullptr); r != FFX_API_RETURN_OK || !generator_) {
        logError("FSR Frame Generation could not start: {}", resultText(r));
        generator_ = nullptr;
        return false;
    }
    return true;
}

void FsrPresenter::describe(const TemporalFrame& frame) {
    ffxDispatchDescFrameGenerationPrepareV2& d = frame_;
    d = {};
    d.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
    d.renderSize = {frame.renderWidth, frame.renderHeight};
    d.jitterOffset = {frame.jitterX, frame.jitterY};
    d.motionVectorScale = {-static_cast<float>(frame.renderWidth), -static_cast<float>(frame.renderHeight)};
    d.frameTimeDelta = std::clamp(frame.deltaTime * 1000.0f, 0.1f, 1000.0f);
    d.reset = frame.reset;
    d.cameraNear = frame.nearClip;
    d.cameraFar = frame.farClip;
    d.cameraFovAngleVertical = frame.verticalFov;
    d.viewSpaceToMetersFactor = 1.0f;
    const auto put = [](float (&out)[3], const Vec3& v) { out[0] = v.x, out[1] = v.y, out[2] = v.z; };
    put(d.cameraPosition, frame.cameraPosition);
    put(d.cameraUp, frame.cameraUp);
    put(d.cameraRight, frame.cameraRight);
    put(d.cameraForward, frame.cameraForward);
    peak_ = frame.hdrPeak;
}

bool FsrPresenter::configure(uint32_t frames) {
    if (frames > 0) return createGenerator();  // (AMD wants to be told again for every frame: record)
    return !generator_ || set(false, nullptr);
}

bool FsrPresenter::set(bool on, ID3D12Resource* hudless) {
    ffxConfigureDescFrameGeneration c{};
    c.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    c.swapChain = swapchain_.Get();
    c.frameGenerationEnabled = on;
    if (on) {
        c.frameGenerationCallback = [](ffxDispatchDescFrameGeneration* params, void* user) -> ffxReturnCode_t {
            auto& self = *static_cast<FsrPresenter*>(user);
            if (self.transfer_ != FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB) {
                params->backbufferTransferFunction = self.transfer_;
                params->minMaxLuminance[0] = 0.0f;
                params->minMaxLuminance[1] = self.peak_;
            }
            return direct3DLibrary().dispatch(&self.generator_, &params->header);
        };
        c.frameGenerationCallbackUserContext = this;
        if (!tryingFrameGeneration("fsr-nohudless"))
        c.HUDLessColor = ffxApiGetResourceDX12(hudless, FFX_API_RESOURCE_STATE_COMMON);
    }
    c.allowAsyncWorkloads = false;  // on our queue: the renderer's next frame waits for it (Direct3DPresenter::acquire)
    c.generationRect = {0, 0, static_cast<int32_t>(extent_.width), static_cast<int32_t>(extent_.height)};
    c.frameID = frameId_;
    if (const ffxReturnCode_t r = direct3DLibrary().configure(&generator_, &c.header); r != FFX_API_RETURN_OK) {
        logError("FSR Frame Generation stopped: {}", resultText(r));
        return false;
    }
    return true;
}

bool FsrPresenter::record(ID3D12GraphicsCommandList* list, const Slot& slot) {
    if (!createGenerator()) return false;
    ++frameId_;
    if (!set(true, slot.hudless.resource.Get())) return false;
    frame_.frameID = frameId_;
    frame_.commandList = list;
    frame_.depth = ffxApiGetResourceDX12(slot.depth.resource.Get(), FFX_API_RESOURCE_STATE_COMMON);
    frame_.motionVectors = ffxApiGetResourceDX12(slot.motion.resource.Get(), FFX_API_RESOURCE_STATE_COMMON);
    if (const ffxReturnCode_t r = direct3DLibrary().dispatch(&generator_, &frame_.header); r != FFX_API_RETURN_OK) {
        logError("FSR Frame Generation stopped: {}", resultText(r));
        return false;
    }
    return true;
}

void FsrPresenter::presented() {  // (its thread presents a little later: these are of the frames before)
    UINT presents = 0;
    if (!swapchain_ || FAILED(swapchain_->GetLastPresentCount(&presents))) return;
    if (tryingFrameGeneration("fsr-hold")) {
        // the next frame is begun only when the new picture is out: the drawn one is put together right after it
        static UINT due = 0;
        due = std::max(due, presents_) + (FrameGeneration::instance().frames() > 0 ? 2 : 1);
        if (due > presents + 4) due = presents + 2;
        const auto from = std::chrono::steady_clock::now();
        while (presents + 1 < due) {
            if (std::chrono::steady_clock::now() - from > std::chrono::milliseconds(40)) {
                due = presents;
                break;
            }
            SwitchToThread();
            if (FAILED(swapchain_->GetLastPresentCount(&presents))) break;
        }
    }
    FrameGeneration::instance().shown(presents - presents_);
    presents_ = presents;
}

void FsrPresenter::setHdrMetadata(const VkHdrMetadataEXT& m) {
    if (!swapchain_) return;
    const auto xy = [](float v) { return static_cast<UINT16>(std::clamp(v, 0.0f, 1.0f) * 50000.0f); };
    DXGI_HDR_METADATA_HDR10 d{};
    d.RedPrimary[0] = xy(m.displayPrimaryRed.x), d.RedPrimary[1] = xy(m.displayPrimaryRed.y);
    d.GreenPrimary[0] = xy(m.displayPrimaryGreen.x), d.GreenPrimary[1] = xy(m.displayPrimaryGreen.y);
    d.BluePrimary[0] = xy(m.displayPrimaryBlue.x), d.BluePrimary[1] = xy(m.displayPrimaryBlue.y);
    d.WhitePoint[0] = xy(m.whitePoint.x), d.WhitePoint[1] = xy(m.whitePoint.y);
    d.MaxMasteringLuminance = static_cast<UINT>(m.maxLuminance);
    d.MinMasteringLuminance = static_cast<UINT>(m.minLuminance * 10000.0f);
    d.MaxContentLightLevel = static_cast<UINT16>(std::clamp(m.maxContentLightLevel, 0.0f, 65535.0f));
    d.MaxFrameAverageLightLevel = static_cast<UINT16>(std::clamp(m.maxFrameAverageLightLevel, 0.0f, 65535.0f));
    swapchain_->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(d), &d);
}

}  // namespace me::render::fsr
#endif
