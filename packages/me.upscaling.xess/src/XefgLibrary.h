#pragma once
// Intel's XeSS Frame Generation (libxess_fg.dll) and Xe Low Latency (libxell.dll), loaded at run time like XeSS itself
// (XessLibrary.h). Windows and Direct3D 12 only.
//
// The headers of XeSS Frame Generation are not under a license that lets the engine carry them (those of XeSS and XeLL
// are MIT). What this package calls is declared here in its own words, after Intel's developer guide; a version that
// does not answer to these names is not used.
#ifdef _WIN32
#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>

#include <xell/xell_d3d12.h>

namespace me::render::xess {

struct FgContext;  // Intel's handle

// (below 0: an error, above: a warning)
enum class FgResult : int32_t {
    Ok = 0,
    UnsupportedDevice = -1,
    UnsupportedDriver = -2,
    OutOfMemory = -5,
    LatencyReduction = -15,
};
inline bool failed(FgResult r) { return static_cast<int32_t>(r) < 0; }

enum class FgImage : uint32_t { Hudless = 0, Depth = 1, Motion = 2 };
enum class FgLifetime : uint32_t { UntilNextPresent = 0, OnlyNow = 1 };
inline constexpr uint32_t kFgInvertedDepth = 1u << 0;  // initialization flag

struct FgSize {
    uint32_t x = 0, y = 0;
};

struct FgInit {
    IDXGISwapChain* applicationSwapchain = nullptr;  // null: made from a description
    uint32_t flags = 0;
    uint32_t maxFrames = 1;
    uint32_t creationNodes = 0, visibleNodes = 0;
    ID3D12Heap* bufferHeap = nullptr;  // null: its own memory
    uint64_t bufferHeapOffset = 0;
    ID3D12Heap* textureHeap = nullptr;
    uint64_t textureHeapOffset = 0;
    void* pipelines = nullptr;  // ID3D12PipelineLibrary: not used
    uint32_t uiMode = 0;  // automatic
};

struct FgResource {
    FgImage type = FgImage::Hudless;
    FgLifetime lifetime = FgLifetime::UntilNextPresent;
    FgSize base, size;
    ID3D12Resource* resource = nullptr;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
};

struct FgConstants {
    float view[16] = {}, projection[16] = {};  // rows of row vectors, without the jitter
    float jitterX = 0.0f, jitterY = 0.0f;
    float motionScaleX = 1.0f, motionScaleY = 1.0f;  // to pixels, from this frame to the last one
    uint32_t reset = 0;
    float frameMs = 0.0f;
};

struct FgProperties {
    uint32_t descriptors = 0;
    uint64_t bufferHeapSize = 0, textureHeapSize = 0, constantsSize = 0;
    uint32_t maxFrames = 0;
};

struct FgPresentStatus {
    uint32_t framesPresented = 0;  // by the last present: the drawn and the new ones
    FgResult result = FgResult::Ok;
    uint32_t enabled = 0;
};

// what Intel's library was built with
static_assert(sizeof(void*) == 8 && sizeof(FgInit) == 72 && sizeof(FgResource) == 40 && sizeof(FgConstants) == 152 && sizeof(FgProperties) == 40 &&
              sizeof(FgPresentStatus) == 12);

using FgLog = void (*)(const char* message, int32_t level, void* user);

struct FgLibrary {
    FgResult (*xefgSwapChainD3D12CreateContext)(ID3D12Device*, FgContext**) = nullptr;
    FgResult (*xefgSwapChainD3D12InitFromSwapChainDesc)(FgContext*, HWND, const DXGI_SWAP_CHAIN_DESC1*, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*,
                                                        ID3D12CommandQueue*, IDXGIFactory2*, const FgInit*) = nullptr;
    FgResult (*xefgSwapChainD3D12GetSwapChainPtr)(FgContext*, REFIID, void**) = nullptr;
    FgResult (*xefgSwapChainD3D12TagFrameResource)(FgContext*, ID3D12CommandList*, uint32_t, const FgResource*) = nullptr;
    FgResult (*xefgSwapChainTagFrameConstants)(FgContext*, uint32_t, const FgConstants*) = nullptr;
    FgResult (*xefgSwapChainGetProperties)(FgContext*, FgProperties*) = nullptr;
    FgResult (*xefgSwapChainGetLastPresentStatus)(FgContext*, FgPresentStatus*) = nullptr;
    FgResult (*xefgSwapChainSetEnabled)(FgContext*, uint32_t) = nullptr;
    FgResult (*xefgSwapChainSetPresentId)(FgContext*, uint32_t) = nullptr;
    FgResult (*xefgSwapChainSetNumInterpolatedFrames)(FgContext*, uint32_t) = nullptr;
    FgResult (*xefgSwapChainSetLatencyReduction)(FgContext*, void*) = nullptr;
    FgResult (*xefgSwapChainSetLoggingCallback)(FgContext*, int32_t, FgLog, void*) = nullptr;
    FgResult (*xefgSwapChainDestroy)(FgContext*) = nullptr;

    decltype(&::xellD3D12CreateContext) xellD3D12CreateContext = nullptr;
    decltype(&::xellDestroyContext) xellDestroyContext = nullptr;
    decltype(&::xellSetSleepMode) xellSetSleepMode = nullptr;
    decltype(&::xellSleep) xellSleep = nullptr;
    decltype(&::xellAddMarkerData) xellAddMarkerData = nullptr;

    // Windows' own, loaded here so that the engine does not need Direct3D 12 to start
    PFN_D3D12_CREATE_DEVICE createDevice = nullptr;
    HRESULT(WINAPI* createFactory)(UINT, REFIID, void**) = nullptr;

    bool loaded = false;
    explicit operator bool() const { return loaded; }
};

/// The libraries, loaded with the first call; `why`: in words for the player, when they are not there.
const FgLibrary& fgLibrary(std::string* why = nullptr);
std::string fgResultText(FgResult result);

}  // namespace me::render::xess
#endif
