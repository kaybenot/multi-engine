#include "WebGpuDevice.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>

#include <SDL3/SDL.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <dxgi1_4.h>
#include <windows.h>
#endif

#include "me/core/Profiler.h"
#ifdef __EMSCRIPTEN_PTHREADS__
#include <emscripten/em_js.h>
#include <emscripten/threading.h>
#include <pthread.h>

#include "me/core/WebPage.h"
#endif
#include "me/core/Log.h"
#include "me/render/WebGpuBackend.h"

namespace me::webgpu {

namespace {

constexpr uint32_t kMaxQueriesPerSet = 4096;  // the WebGPU spec's limit of a GPUQuerySet's count

WGPUStringView sv(const char* s) { return WGPUStringView{s, s ? WGPU_STRLEN : 0}; }
WGPUStringView sv(const std::string& s) { return WGPUStringView{s.data(), s.size()}; }
std::string text(WGPUStringView s) {
    if (!s.data) return {};
    return s.length == WGPU_STRLEN ? std::string(s.data) : std::string(s.data, s.length);
}

uint64_t alignUp(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

template <class T>
T* rec(uint64_t value) {
    return reinterpret_cast<T*>(static_cast<uintptr_t>(value));
}
template <class H, class T>
H handle(T* p) {
    H h;
    h.value = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(p));
    return h;
}

#ifdef _WIN32
// dawn::native::DawnInstanceDescriptor (C++) with the same layout in C: where Dawn looks for
// d3dcompiler_47.dll (D3D shaders) and vulkan-1.dll, and Dawn's own messages.
struct SearchPath {
    const char* data;
    size_t size;
};
struct DawnInstanceDescriptorC {
    WGPUChainedStruct chain;
    const SearchPath* paths;
    size_t pathCount;
    void* platform;
    int backendValidationLevel;  // 0 full, 1 partial, 2 disabled
    bool beginCaptureOnStartup;
    WGPULoggingCallbackInfo logging;
};
// dawn::native::d3d::RequestAdapterOptionsLUID: one DXGI adapter (WARP is found only this way)
struct AdapterLuidC {
    WGPUChainedStruct chain;
    LUID luid;
};
bool warpLuid(LUID& out) {
    IDXGIFactory4* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void**>(&factory)))) return false;
    IDXGIAdapter1* adapter = nullptr;
    const bool ok = SUCCEEDED(factory->EnumWarpAdapter(__uuidof(IDXGIAdapter1), reinterpret_cast<void**>(&adapter)));
    if (ok) {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        out = desc.AdapterLuid;
        adapter->Release();
    }
    factory->Release();
    return ok;
}
#endif

const char* backendName(WGPUBackendType t) {
    switch (t) {
        case WGPUBackendType_D3D12: return "D3D12";
        case WGPUBackendType_D3D11: return "D3D11";
        case WGPUBackendType_Vulkan: return "Vulkan";
        case WGPUBackendType_Metal: return "Metal";
        case WGPUBackendType_WebGPU: return "browser";
        default: return "other";
    }
}

WGPUBufferUsage bufferUsage(rhi::BufferUsage u) {
    WGPUBufferUsage out = WGPUBufferUsage_CopyDst | WGPUBufferUsage_CopySrc;
    if (u & rhi::buffer_usage::Uniform) out |= WGPUBufferUsage_Uniform;
    if (u & rhi::buffer_usage::Storage) out |= WGPUBufferUsage_Storage;
    if (u & rhi::buffer_usage::Index) out |= WGPUBufferUsage_Index;
    if (u & rhi::buffer_usage::Vertex) out |= WGPUBufferUsage_Vertex;
    if (u & rhi::buffer_usage::Indirect) out |= WGPUBufferUsage_Indirect;
    return out;
}

WGPUCompareFunction compare(rhi::CompareOp op) {
    switch (op) {
        case rhi::CompareOp::Never: return WGPUCompareFunction_Never;
        case rhi::CompareOp::Less: return WGPUCompareFunction_Less;
        case rhi::CompareOp::Equal: return WGPUCompareFunction_Equal;
        case rhi::CompareOp::LessOrEqual: return WGPUCompareFunction_LessEqual;
        case rhi::CompareOp::Greater: return WGPUCompareFunction_Greater;
        case rhi::CompareOp::NotEqual: return WGPUCompareFunction_NotEqual;
        case rhi::CompareOp::GreaterOrEqual: return WGPUCompareFunction_GreaterEqual;
        default: return WGPUCompareFunction_Always;
    }
}

WGPUAddressMode address(rhi::AddressMode m) {
    switch (m) {
        case rhi::AddressMode::Repeat: return WGPUAddressMode_Repeat;
        case rhi::AddressMode::MirroredRepeat: return WGPUAddressMode_MirrorRepeat;
        default: return WGPUAddressMode_ClampToEdge;  // WebGPU has no border color
    }
}

WGPUBlendFactor blendFactor(rhi::BlendFactor f) {
    switch (f) {
        case rhi::BlendFactor::Zero: return WGPUBlendFactor_Zero;
        case rhi::BlendFactor::One: return WGPUBlendFactor_One;
        case rhi::BlendFactor::SrcColor: return WGPUBlendFactor_Src;
        case rhi::BlendFactor::OneMinusSrcColor: return WGPUBlendFactor_OneMinusSrc;
        case rhi::BlendFactor::DstColor: return WGPUBlendFactor_Dst;
        case rhi::BlendFactor::OneMinusDstColor: return WGPUBlendFactor_OneMinusDst;
        case rhi::BlendFactor::SrcAlpha: return WGPUBlendFactor_SrcAlpha;
        case rhi::BlendFactor::OneMinusSrcAlpha: return WGPUBlendFactor_OneMinusSrcAlpha;
        case rhi::BlendFactor::DstAlpha: return WGPUBlendFactor_DstAlpha;
        case rhi::BlendFactor::OneMinusDstAlpha: return WGPUBlendFactor_OneMinusDstAlpha;
    }
    return WGPUBlendFactor_One;
}

WGPUBlendOperation blendOp(rhi::BlendOp op) {
    switch (op) {
        case rhi::BlendOp::Subtract: return WGPUBlendOperation_Subtract;
        case rhi::BlendOp::ReverseSubtract: return WGPUBlendOperation_ReverseSubtract;
        case rhi::BlendOp::Min: return WGPUBlendOperation_Min;
        case rhi::BlendOp::Max: return WGPUBlendOperation_Max;
        default: return WGPUBlendOperation_Add;
    }
}

WGPUVertexFormat vertexFormat(rhi::Format f) {
    switch (f) {
        case rhi::Format::R32Float: return WGPUVertexFormat_Float32;
        case rhi::Format::RG32Float: return WGPUVertexFormat_Float32x2;
        case rhi::Format::RGB32Float: return WGPUVertexFormat_Float32x3;
        case rhi::Format::RGBA32Float: return WGPUVertexFormat_Float32x4;
        case rhi::Format::RGBA8Unorm: return WGPUVertexFormat_Unorm8x4;
        case rhi::Format::RGBA8Snorm: return WGPUVertexFormat_Snorm8x4;
        case rhi::Format::RG16Float: return WGPUVertexFormat_Float16x2;
        case rhi::Format::RG16Unorm: return WGPUVertexFormat_Unorm16x2;
        case rhi::Format::RGBA16Float: return WGPUVertexFormat_Float16x4;
        case rhi::Format::R32Uint: return WGPUVertexFormat_Uint32;
        case rhi::Format::RG32Uint: return WGPUVertexFormat_Uint32x2;
        case rhi::Format::RG8Unorm: return WGPUVertexFormat_Unorm8x2;
        case rhi::Format::RGB10A2Unorm: return WGPUVertexFormat_Unorm10_10_10_2;
        default: return WGPUVertexFormat_Float32x4;
    }
}

WGPUTextureViewDimension viewDimension(rhi::ViewType t) {
    switch (t) {
        case rhi::ViewType::Tex3D: return WGPUTextureViewDimension_3D;
        case rhi::ViewType::Cube: return WGPUTextureViewDimension_Cube;
        case rhi::ViewType::Tex2DArray: return WGPUTextureViewDimension_2DArray;
        case rhi::ViewType::CubeArray: return WGPUTextureViewDimension_CubeArray;
        default: return WGPUTextureViewDimension_2D;
    }
}

bool isFloat32(WGPUTextureFormat f) {
    return f == WGPUTextureFormat_R32Float || f == WGPUTextureFormat_RG32Float || f == WGPUTextureFormat_RGBA32Float;
}

// The other format views of 8-bit RGBA / BGRA textures may use (sRGB <-> linear).
WGPUTextureFormat srgbPartner(WGPUTextureFormat f) {
    switch (f) {
        case WGPUTextureFormat_RGBA8Unorm: return WGPUTextureFormat_RGBA8UnormSrgb;
        case WGPUTextureFormat_RGBA8UnormSrgb: return WGPUTextureFormat_RGBA8Unorm;
        case WGPUTextureFormat_BGRA8Unorm: return WGPUTextureFormat_BGRA8UnormSrgb;
        case WGPUTextureFormat_BGRA8UnormSrgb: return WGPUTextureFormat_BGRA8Unorm;
        default: return WGPUTextureFormat_Undefined;
    }
}

bool renderable(WGPUTextureFormat f, bool rg11b10) {
    switch (f) {
        case WGPUTextureFormat_RG11B10Ufloat: return rg11b10;
        case WGPUTextureFormat_RGB9E5Ufloat:
        case WGPUTextureFormat_RGBA8Snorm: return false;
        default: return f < WGPUTextureFormat_BC1RGBAUnorm;  // compressed formats come after
    }
}

#ifdef __EMSCRIPTEN__
// A browser answers only once the page's task has ended: nothing waits, answers come to AllowSpontaneous
// callbacks (WebGpuDevice::PendingMap). Asyncify would make waiting possible but breaks the .NET runtime.
constexpr bool kCanWait = false;
#else
constexpr bool kCanWait = true;
#endif

// Waits for a future with the instance (callbacks are WaitAnyOnly). Never in a browser (kCanWait).
void waitFor(WGPUInstance instance, WGPUFuture future) {
    WGPUFutureWaitInfo w{future, false};
    wgpuInstanceWaitAny(instance, 1, &w, UINT64_MAX);
}

// The optional features the renderer uses when the adapter has them (the device asks for these).
constexpr WGPUFeatureName kOptionalFeatures[] = {WGPUFeatureName_TimestampQuery,         WGPUFeatureName_Float32Filterable,
                                                 WGPUFeatureName_DepthClipControl,       WGPUFeatureName_RG11B10UfloatRenderable,
                                                 WGPUFeatureName_TextureCompressionBC,   WGPUFeatureName_Depth32FloatStencil8};

std::vector<WGPUFeatureName> optionalFeatures(WGPUAdapter adapter) {
    std::vector<WGPUFeatureName> out;
    for (WGPUFeatureName f : kOptionalFeatures)
        if (wgpuAdapterHasFeature(adapter, f)) out.push_back(f);
    return out;
}

#ifdef __EMSCRIPTEN__
// The browser's adapter and device: asked for before the window exists (render::prepareBrowserDevice), since
// their promises are answered only after the page's task ends; WebGpuDevice::init takes them.
struct BrowserDevice {
    render::BrowserDeviceState state = render::BrowserDeviceState::Pending;
    bool started = false;
    bool allowCpu = false;
    std::string error;
    WGPUInstance instance = nullptr;
    WGPUAdapter adapter = nullptr;
    WGPUDevice device = nullptr;
    WebGpuDevice* owner = nullptr;  // the device that took it: uncaptured errors count there
    std::vector<WGPUFeatureName> features;
    WGPULimits limits = WGPU_LIMITS_INIT;
};
BrowserDevice& browserDevice() {
    static BrowserDevice b;
    return b;
}

void requestBrowserDevice() {
    BrowserDevice& b = browserDevice();
    WGPURequestAdapterOptions ao = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    ao.powerPreference = WGPUPowerPreference_HighPerformance;
    WGPURequestAdapterCallbackInfo acb = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    acb.mode = WGPUCallbackMode_AllowSpontaneous;
    acb.callback = [](WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message, void*, void*) {
        BrowserDevice& b = browserDevice();
        auto failed = [&](const std::string& why) {
            b.error = why;
            b.state = render::BrowserDeviceState::Failed;
        };
        if (status != WGPURequestAdapterStatus_Success || !adapter)
            return failed("this browser gives no WebGPU adapter" + (text(message).empty() ? std::string() : " (" + text(message) + ")"));
        WGPUAdapterInfo found = WGPU_ADAPTER_INFO_INIT;
        wgpuAdapterGetInfo(adapter, &found);
        const bool cpu = found.adapterType == WGPUAdapterType_CPU;
        wgpuAdapterInfoFreeMembers(found);
        if (cpu && !b.allowCpu) {
            wgpuAdapterRelease(adapter);
            return failed("the browser's WebGPU adapter draws on the processor (a game is not playable that way)");
        }
        b.adapter = adapter;
        b.features = optionalFeatures(adapter);
        wgpuAdapterGetLimits(adapter, &b.limits);
        b.limits.maxImmediateSize = WGPU_LIMIT_U32_UNDEFINED;  // push constants are uniform blocks (WgslFixup.h)
        WGPUDeviceDescriptor dd = WGPU_DEVICE_DESCRIPTOR_INIT;
        dd.label = sv("Multi Engine");
        dd.requiredFeatureCount = b.features.size();
        dd.requiredFeatures = b.features.data();
        dd.requiredLimits = &b.limits;
        dd.uncapturedErrorCallbackInfo.callback = [](WGPUDevice const*, WGPUErrorType type, WGPUStringView message, void*, void*) {
            if (WebGpuDevice* owner = browserDevice().owner) owner->countError();
            logError("[webgpu] {} error: {}",
                     type == WGPUErrorType_Validation ? "validation" : type == WGPUErrorType_OutOfMemory ? "out-of-memory" : "internal", text(message));
        };
        dd.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
        dd.deviceLostCallbackInfo.callback = [](WGPUDevice const*, WGPUDeviceLostReason reason, WGPUStringView message, void*, void*) {
            if (reason != WGPUDeviceLostReason_Destroyed && reason != WGPUDeviceLostReason_CallbackCancelled)
                logError("[webgpu] device lost: {}", text(message));
        };
        WGPURequestDeviceCallbackInfo dcb = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
        dcb.mode = WGPUCallbackMode_AllowSpontaneous;
        dcb.callback = [](WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void*, void*) {
            BrowserDevice& b = browserDevice();
            if (status != WGPURequestDeviceStatus_Success || !device) {
                b.error = "the browser gives no WebGPU device (" + text(message) + ")";
                b.state = render::BrowserDeviceState::Failed;
                return;
            }
            b.device = device;
            b.state = render::BrowserDeviceState::Ready;
        };
        wgpuAdapterRequestDevice(adapter, &dd, dcb);
    };
    wgpuInstanceRequestAdapter(b.instance, &ao, acb);
}
#endif


}  // namespace

#ifdef __EMSCRIPTEN_PTHREADS__
// With threads the engine runs in a worker (WebPage.h), which can only draw into a canvas the page has handed over. SDL
// still needs one on the page, for its size and the input: the page gets a second one of the same size under #canvas,
// and hands that over. In the worker "#canvas" then means the one to draw into.
EM_JS_DEPS(me_picture, "$PThread,$specialHTMLTargets");
EM_JS(void, meAwaitPicture, (), {
    self.addEventListener('message', (e) => {
        if (!e.data || !e.data.mePicture) return;
        e.stopImmediatePropagation();
        specialHTMLTargets['#canvas'] = e.data.mePicture;
    }, true);
});
EM_JS(int, meHavePicture, (), { return specialHTMLTargets['#canvas'] ? 1 : 0; });
EM_JS(void, meSendPicture, (pthread_t thread), {
    const canvas = document.getElementById('canvas');
    const picture = document.createElement('canvas');
    picture.id = 'picture';
    picture.style.cssText = 'display: block; position: absolute; inset: 0; width: 100%; height: 100%;';
    canvas.style.position = 'relative';
    canvas.before(picture);
    const drawnInto = picture.transferControlToOffscreen();
    PThread.pthreads[thread].postMessage({ mePicture: drawnInto }, [drawnInto]);
});
#endif

WGPUTextureFormat toWgpu(rhi::Format f) {
    switch (f) {
        case rhi::Format::R8Unorm: return WGPUTextureFormat_R8Unorm;
        case rhi::Format::R8Uint: return WGPUTextureFormat_R8Uint;
        case rhi::Format::RG8Unorm: return WGPUTextureFormat_RG8Unorm;
        case rhi::Format::RGBA8Unorm: return WGPUTextureFormat_RGBA8Unorm;
        case rhi::Format::RGBA8Snorm: return WGPUTextureFormat_RGBA8Snorm;
        case rhi::Format::RGBA8Srgb: return WGPUTextureFormat_RGBA8UnormSrgb;
        case rhi::Format::BGRA8Unorm: return WGPUTextureFormat_BGRA8Unorm;
        case rhi::Format::BGRA8Srgb: return WGPUTextureFormat_BGRA8UnormSrgb;
        case rhi::Format::RGB10A2Unorm: return WGPUTextureFormat_RGB10A2Unorm;
        case rhi::Format::R16Float: return WGPUTextureFormat_R16Float;
        case rhi::Format::RG16Float: return WGPUTextureFormat_RG16Float;
        case rhi::Format::RGBA16Uint: return WGPUTextureFormat_RGBA16Uint;
        case rhi::Format::RGBA16Float: return WGPUTextureFormat_RGBA16Float;
        case rhi::Format::R32Uint: return WGPUTextureFormat_R32Uint;
        case rhi::Format::RG32Uint: return WGPUTextureFormat_RG32Uint;
        case rhi::Format::R32Float: return WGPUTextureFormat_R32Float;
        case rhi::Format::RG32Float: return WGPUTextureFormat_RG32Float;
        case rhi::Format::RGBA32Float: return WGPUTextureFormat_RGBA32Float;
        case rhi::Format::RG11B10Float: return WGPUTextureFormat_RG11B10Ufloat;
        case rhi::Format::RGB9E5Float: return WGPUTextureFormat_RGB9E5Ufloat;
        case rhi::Format::BC1Unorm: return WGPUTextureFormat_BC1RGBAUnorm;
        case rhi::Format::BC1Srgb: return WGPUTextureFormat_BC1RGBAUnormSrgb;
        case rhi::Format::BC5Unorm: return WGPUTextureFormat_BC5RGUnorm;
        case rhi::Format::BC6HUfloat: return WGPUTextureFormat_BC6HRGBUfloat;
        case rhi::Format::BC7Unorm: return WGPUTextureFormat_BC7RGBAUnorm;
        case rhi::Format::BC7Srgb: return WGPUTextureFormat_BC7RGBAUnormSrgb;
        case rhi::Format::D16Unorm: return WGPUTextureFormat_Depth16Unorm;
        case rhi::Format::X8D24Unorm: return WGPUTextureFormat_Depth24Plus;
        case rhi::Format::D32Float: return WGPUTextureFormat_Depth32Float;
        case rhi::Format::D16UnormS8Uint:
        case rhi::Format::D24UnormS8Uint: return WGPUTextureFormat_Depth24PlusStencil8;
        case rhi::Format::D32FloatS8Uint: return WGPUTextureFormat_Depth32FloatStencil8;
        default: return WGPUTextureFormat_Undefined;
    }
}

bool isDepthOrStencil(WGPUTextureFormat f) {
    return f == WGPUTextureFormat_Depth16Unorm || f == WGPUTextureFormat_Depth24Plus || f == WGPUTextureFormat_Depth24PlusStencil8 ||
           f == WGPUTextureFormat_Depth32Float || f == WGPUTextureFormat_Depth32FloatStencil8 || f == WGPUTextureFormat_Stencil8;
}

// ================================================================================ device

WebGpuDevice::WebGpuDevice() = default;
WebGpuDevice::~WebGpuDevice() { shutdown(); }

bool WebGpuDevice::init(SDL_Window* window, const render::ContextSettings& settings, std::string* error) {
    window_ = window;
#ifndef __EMSCRIPTEN__
    cacheSettings_ = settings.pipelineCache;
#endif
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    // ---- instance
#ifdef __EMSCRIPTEN__
    BrowserDevice& prepared = browserDevice();
    if (prepared.state != render::BrowserDeviceState::Ready || !prepared.device)
        return fail(prepared.state == render::BrowserDeviceState::Failed ? prepared.error
                                                                         : "the browser's WebGPU device is not ready (render::prepareBrowserDevice first)");
    instance_ = prepared.instance;
    wgpuInstanceAddRef(instance_);
#else
    const WGPUInstanceFeatureName instanceFeatures[] = {WGPUInstanceFeatureName_TimedWaitAny};
    WGPUInstanceDescriptor id = WGPU_INSTANCE_DESCRIPTOR_INIT;
    id.requiredFeatureCount = 1;
    id.requiredFeatures = instanceFeatures;
#ifdef _WIN32
    static char system[MAX_PATH] = {};
    const UINT n = GetSystemDirectoryA(system, MAX_PATH);
    if (n && n + 1 < MAX_PATH) {
        system[n] = '\\';
        system[n + 1] = 0;
    }
    static SearchPath path{system, std::strlen(system)};
    DawnInstanceDescriptorC dawn{};
    dawn.chain.sType = WGPUSType_DawnInstanceDescriptor;
    dawn.paths = &path;
    dawn.pathCount = 1;
    dawn.backendValidationLevel = settings.validation ? 0 : 2;
    dawn.logging.callback = [](WGPULoggingType type, WGPUStringView message, void*, void*) {
        const std::string m = text(message);
        if (m.find("ReShade") != std::string::npos) return;  // an overlay some players have installed
        if (type == WGPULoggingType_Error) logError("[webgpu] {}", m);
        else if (type == WGPULoggingType_Warning) logWarn("WebGPU: {}", m);
    };
    id.nextInChain = &dawn.chain;
#endif
    instance_ = wgpuCreateInstance(&id);
    if (!instance_) return fail("wgpuCreateInstance failed");
#endif

    // ---- surface: the window's HWND
#ifdef _WIN32
    void* hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    if (!hwnd) return fail("the window has no HWND");
    WGPUSurfaceSourceWindowsHWND source = WGPU_SURFACE_SOURCE_WINDOWS_HWND_INIT;
    source.hinstance = GetModuleHandleA(nullptr);
    source.hwnd = hwnd;
    WGPUSurfaceDescriptor sd = WGPU_SURFACE_DESCRIPTOR_INIT;
    sd.nextInChain = &source.chain;
    surface_ = wgpuInstanceCreateSurface(instance_, &sd);
#elif defined(__EMSCRIPTEN__)
    // the browser: the page's canvas (#canvas, as SDL3 and the Emscripten shell use it)
    (void)window;
    WGPUEmscriptenSurfaceSourceCanvasHTMLSelector source = WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT;
    source.selector = sv("#canvas");
    WGPUSurfaceDescriptor sd = WGPU_SURFACE_DESCRIPTOR_INIT;
    sd.nextInChain = &source.chain;
    surface_ = wgpuInstanceCreateSurface(instance_, &sd);
#endif
    if (!surface_) return fail("wgpuInstanceCreateSurface failed (this platform needs its surface source)");

    // ---- adapter and device: the native API asked for (--rhi=webgpu-d3d11, ...), else the first of
    // D3D12, D3D11, Vulkan with a graphics card that gives a device. WARP (Direct3D on the CPU) only
    // when asked for: a game drawn by the processor is not playable, a clear message is better.
    const std::string& want = settings.webgpuAdapter;
    WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
#ifdef __EMSCRIPTEN__
    // the browser's, asked for before the window (prepareBrowserDevice): references of our own
    adapter_ = prepared.adapter;
    device_ = prepared.device;
    wgpuAdapterAddRef(adapter_);
    wgpuDeviceAddRef(device_);
    prepared.owner = this;
    wgpuAdapterGetInfo(adapter_, &info);
#else
    const bool automatic = want.empty();
    std::vector<WGPUFeatureName> features;
    auto open = [&](const std::string& name, std::string* why) {
        WGPURequestAdapterOptions ao = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
        ao.powerPreference = WGPUPowerPreference_HighPerformance;
        ao.compatibleSurface = surface_;
#ifndef __EMSCRIPTEN__
        ao.backendType = name == "d3d11" ? WGPUBackendType_D3D11 : name == "vulkan" ? WGPUBackendType_Vulkan : WGPUBackendType_D3D12;
#endif
#ifdef _WIN32
        AdapterLuidC luid{};
        if (name == "warp") {
            if (!warpLuid(luid.luid)) {
                *why = "WARP (Direct3D on the CPU) is not available on this computer";
                return false;
            }
            luid.chain.sType = WGPUSType_RequestAdapterOptionsLUID;
            ao.nextInChain = &luid.chain;
        }
#endif
        struct AdapterResult {
            WGPUAdapter adapter = nullptr;
            std::string message;
        } ar;
        WGPURequestAdapterCallbackInfo acb = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
        acb.mode = WGPUCallbackMode_WaitAnyOnly;
        acb.callback = [](WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message, void* u, void*) {
            auto* r = static_cast<AdapterResult*>(u);
            if (status == WGPURequestAdapterStatus_Success) r->adapter = adapter;
            else r->message = text(message);
        };
        acb.userdata1 = &ar;
        waitFor(instance_, wgpuInstanceRequestAdapter(instance_, &ao, acb));
        if (!ar.adapter) {
            *why = "no adapter" + (ar.message.empty() ? std::string() : " (" + ar.message + ")");
            return false;
        }
        WGPUAdapterInfo found = WGPU_ADAPTER_INFO_INIT;
        wgpuAdapterGetInfo(ar.adapter, &found);
        if (automatic && found.adapterType == WGPUAdapterType_CPU) {
            *why = "only a CPU adapter (" + text(found.device) + ")";
            wgpuAdapterInfoFreeMembers(found);
            wgpuAdapterRelease(ar.adapter);
            return false;
        }
        WGPULimits adapterLimits = WGPU_LIMITS_INIT;
        wgpuAdapterGetLimits(ar.adapter, &adapterLimits);

        // the device: the optional features the renderer uses when they exist, the adapter's limits
        features = optionalFeatures(ar.adapter);
        adapterLimits.maxImmediateSize = WGPU_LIMIT_U32_UNDEFINED;  // push constants are uniform blocks (WgslFixup.h)
        WGPUDeviceDescriptor dd = WGPU_DEVICE_DESCRIPTOR_INIT;
#ifndef __EMSCRIPTEN__  // (in a browser the browser compiles shaders itself)
        // D3D: shaders through FXC (d3dcompiler_47.dll, part of Windows), not DXC (not installed on players' computers)
        static const char* disabledToggles[] = {"use_dxc"};
        WGPUDawnTogglesDescriptor toggles = WGPU_DAWN_TOGGLES_DESCRIPTOR_INIT;
        toggles.disabledToggleCount = 1;
        toggles.disabledToggles = disabledToggles;
        dd.nextInChain = &toggles.chain;
#endif
#ifndef __EMSCRIPTEN__
        // the persistent pipeline cache: Dawn loads and stores what it compiles through us (one file per
        // adapter, read before the device exists: Dawn may ask for blobs while it is made)
        {
            std::lock_guard lock(cacheMutex_);
            cacheBlobs_.clear();  // (an adapter tried before this one)
        }
        setCacheIdentity(found.vendorID, found.deviceID, text(found.device), text(found.description), text(found.architecture),
                         static_cast<int>(found.backendType));
        loadPipelineCache();
        WGPUDawnCacheDeviceDescriptor cacheDescriptor;
        if (!cacheSettings_.directory.empty()) chainCacheDescriptor(dd, cacheDescriptor);
#endif
        dd.label = sv("Multi Engine");
        dd.requiredFeatureCount = features.size();
        dd.requiredFeatures = features.data();
        dd.requiredLimits = &adapterLimits;
        dd.uncapturedErrorCallbackInfo.callback = [](WGPUDevice const*, WGPUErrorType type, WGPUStringView message, void* u, void*) {
            auto* self = static_cast<WebGpuDevice*>(u);
            ++self->errors_;
            logError("[webgpu] {} error: {}",
                     type == WGPUErrorType_Validation ? "validation" : type == WGPUErrorType_OutOfMemory ? "out-of-memory" : "internal", text(message));
        };
        dd.uncapturedErrorCallbackInfo.userdata1 = this;
        dd.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
        dd.deviceLostCallbackInfo.callback = [](WGPUDevice const*, WGPUDeviceLostReason reason, WGPUStringView message, void*, void*) {
            if (reason != WGPUDeviceLostReason_Destroyed && reason != WGPUDeviceLostReason_CallbackCancelled)
                logError("[webgpu] device lost: {}", text(message));
        };
        struct DeviceResult {
            WGPUDevice device = nullptr;
            std::string message;
        } dr;
        WGPURequestDeviceCallbackInfo dcb = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
        dcb.mode = WGPUCallbackMode_WaitAnyOnly;
        dcb.callback = [](WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void* u, void*) {
            auto* r = static_cast<DeviceResult*>(u);
            if (status == WGPURequestDeviceStatus_Success) r->device = device;
            else r->message = text(message);
        };
        dcb.userdata1 = &dr;
        waitFor(instance_, wgpuAdapterRequestDevice(ar.adapter, &dd, dcb));
        if (!dr.device) {
            *why = text(found.device) + ": no device (" + dr.message + ")";
            wgpuAdapterInfoFreeMembers(found);
            wgpuAdapterRelease(ar.adapter);
            return false;
        }
        adapter_ = ar.adapter;
        device_ = dr.device;
        info = found;
        return true;
    };
    std::string skipped;  // the native APIs tried before the one that worked
    const std::vector<std::string> candidates = automatic ? std::vector<std::string>{"d3d12", "d3d11", "vulkan"} : std::vector<std::string>{want};
    for (const std::string& name : candidates) {
        std::string why;
        if (open(name, &why)) break;
        logInfo("WebGPU: {} cannot be used: {}", name, why);
        skipped += (skipped.empty() ? "" : "; ") + name + ": " + why;
    }
    if (!device_) return fail("no WebGPU device (" + skipped + ")");
    if (!skipped.empty()) caps_.adapterReason = "WebGPU skipped " + skipped;
#endif
    timestampQueries_ = wgpuDeviceHasFeature(device_, WGPUFeatureName_TimestampQuery);
    float32Filterable_ = wgpuDeviceHasFeature(device_, WGPUFeatureName_Float32Filterable);
    depthClip_ = wgpuDeviceHasFeature(device_, WGPUFeatureName_DepthClipControl);
    rg11b10Renderable_ = wgpuDeviceHasFeature(device_, WGPUFeatureName_RG11B10UfloatRenderable);
    queue_ = wgpuDeviceGetQueue(device_);
    limits_ = WGPU_LIMITS_INIT;
    wgpuDeviceGetLimits(device_, &limits_);

    // ---- what the renderer may use (rhi::Caps): WebGPU is always the Compat tier
    caps_.backend = rhi::Backend::WebGPU;
    caps_.tier = rhi::Tier::Compat;
    caps_.tierReason = "WebGPU (the Compat tier)";
    caps_.rayQueryReason = "WebGPU has no ray queries";
    caps_.nativeRenderPasses = false;
    caps_.legacyBarriers = false;
    caps_.adapterName = text(info.device);
    if (caps_.adapterName.empty()) {  // browsers hide the device name: the vendor and architecture they give
        caps_.adapterName = text(info.vendor);
        if (const std::string arch = text(info.architecture); !arch.empty()) caps_.adapterName += (caps_.adapterName.empty() ? "" : " ") + arch;
        if (caps_.adapterName.empty()) caps_.adapterName = "unknown adapter";
    }
    caps_.apiVersion = std::string("WebGPU (") + backendName(info.backendType) + (want == "warp" ? ", WARP" : "") + ")";
    caps_.driver = text(info.description);
    caps_.depthClamp = depthClip_;
    caps_.shaderInt64 = false;
    caps_.bufferDeviceAddress = false;
    caps_.timestamps = timestampQueries_;
    caps_.timestampPeriodNs = 1.0f;
    caps_.maxTimestampQueries = kMaxQueriesPerSet - 1;  // createTimestampPool adds a spare one
    caps_.uniformOffsetAlignment = limits_.minUniformBufferOffsetAlignment;
    caps_.storageOffsetAlignment = limits_.minStorageBufferOffsetAlignment;
    caps_.maxStorageBufferRange = limits_.maxStorageBufferBindingSize;
    caps_.maxAnisotropy = 16.0f;
    caps_.textureCompressionBC = wgpuDeviceHasFeature(device_, WGPUFeatureName_TextureCompressionBC);
    caps_.compressedSizesInBlocks = true;
    caps_.msaaSampleCounts = 1u | 4u;  // 1 and 4 samples
    // debug groups and markers (labels of objects are given at creation)
    caps_.debugMarkers = settings.debugMarkers || settings.validation;
    // frame captures: snapshots only (resource sets are records made when drawn, so a captured pass
    // cannot be replayed with the sets it had: docs/design/profiler-frame-debugger.md §5.5)
    caps_.frameCapture = settings.frameCapture;
    caps_.frameCaptureReplay = false;
#ifndef __EMSCRIPTEN__
    // Dawn's blobs say whether a pipeline came from the persistent cache (WebGpuPipelineCache.cpp)
    caps_.pipelineFeedback = !cachePath_.empty();
#endif
    wgpuAdapterInfoFreeMembers(info);

    // ---- internal resources
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.label = sv("dummy");
    bd.size = 256;
    bd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst | WGPUBufferUsage_Vertex | WGPUBufferUsage_Index |
               WGPUBufferUsage_Indirect;
    dummyBuffer_ = wgpuDeviceCreateBuffer(device_, &bd);
    pushSegmentBytes_ = 4u << 20;  // 16384 pushes of 256 bytes per frame
    bd.label = sv("push constants");
    bd.size = pushSegmentBytes_ * 3;
    bd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
    pushRing_ = wgpuDeviceCreateBuffer(device_, &bd);
    pushShadow_.assign(pushSegmentBytes_ * 3, 0);

    logInfo("WebGPU: {} ({}{}; validation {})", caps_.adapterName, caps_.apiVersion, caps_.driver.empty() ? "" : ", " + caps_.driver,
            settings.validation ? "on" : "off");
    setVsync(settings.vsync);
    {
        WGPUSurfaceCapabilities sc = WGPU_SURFACE_CAPABILITIES_INIT;
        wgpuSurfaceGetCapabilities(surface_, adapter_, &sc);
        surfaceFormat_ = sc.formatCount ? sc.formats[0] : WGPUTextureFormat_BGRA8Unorm;
        for (size_t i = 0; i < sc.formatCount; ++i)
            if (sc.formats[i] == WGPUTextureFormat_BGRA8Unorm) surfaceFormat_ = sc.formats[i];
        wgpuSurfaceCapabilitiesFreeMembers(sc);
        sdrFormat_ = surfaceFormat_;
    }
    surfaceDirty_ = true;
    return true;
}

void WebGpuDevice::setHdr(bool on) {
    if (on == hdr_) return;
    hdr_ = on;
    surfaceFormat_ = on ? WGPUTextureFormat_RGBA16Float : sdrFormat_;
    surfaceDirty_ = true;
}

void WebGpuDevice::shutdown() {
#ifdef __EMSCRIPTEN__
    if (browserDevice().owner == this) browserDevice().owner = nullptr;
#endif
    if (!device_) {
        if (surface_) wgpuSurfaceRelease(surface_);
        if (adapter_) wgpuAdapterRelease(adapter_);
        if (instance_) wgpuInstanceRelease(instance_);
        surface_ = nullptr;
        adapter_ = nullptr;
        instance_ = nullptr;
        return;
    }
    flushDeferred();
    finishMaps();
    for (PendingMap* m : pendingMaps_) m->abandoned = true;  // never answered: left to the browser's callback
    pendingMaps_.clear();
#ifndef __EMSCRIPTEN__
    closePipelineCache();  // the last write of Dawn's blobs
#endif
    destroyTranslator();
    for (SetRec::Group& g : emptySet_.groups) wgpuBindGroupRelease(g.group);
    emptySet_.groups.clear();
    if (clearBindGroup_) wgpuBindGroupRelease(clearBindGroup_);
    clearBindGroup_ = nullptr;
    for (auto& [key, layout] : layouts_) wgpuBindGroupLayoutRelease(layout);
    layouts_.clear();
    for (auto& [key, view] : dummyViews_) wgpuTextureViewRelease(view);
    dummyViews_.clear();
    for (WGPUTexture t : dummyTextures_) {
        wgpuTextureDestroy(t);
        wgpuTextureRelease(t);
    }
    dummyTextures_.clear();
    for (WGPUSampler& s : dummySamplers_)
        if (s) wgpuSamplerRelease(s), s = nullptr;
    for (ClearPipeline& c : clearPipelines_) wgpuRenderPipelineRelease(c.pipeline);
    clearPipelines_.clear();
    if (clearShader_) wgpuShaderModuleRelease(clearShader_);
    clearShader_ = nullptr;
    for (auto& segment : staging_) {
        for (StagingChunk& c : segment) {
            wgpuBufferDestroy(c.buffer);
            wgpuBufferRelease(c.buffer);
        }
        segment.clear();
    }
    for (WGPUBuffer b : aliasDummies_) {
        wgpuBufferDestroy(b);
        wgpuBufferRelease(b);
    }
    aliasDummies_.clear();
    for (WGPUBuffer* b : {&dummyBuffer_, &pushRing_})
        if (*b) {
            wgpuBufferDestroy(*b);
            wgpuBufferRelease(*b);
            *b = nullptr;
        }
    if (surface_) wgpuSurfaceUnconfigure(surface_);
    wgpuQueueRelease(queue_);
    wgpuDeviceDestroy(device_);
    wgpuDeviceRelease(device_);
    device_ = nullptr;
    queue_ = nullptr;
    shutdown();  // the instance objects
}

// ================================================================================ buffers

rhi::Buffer WebGpuDevice::createBufferImpl(const rhi::BufferDesc& desc) {
    auto* b = new BufferRec;
    b->size = desc.size;
    b->gpuSize = alignUp(std::max<uint64_t>(desc.size, 16), 16);
    memoryBytes_.fetch_add(b->gpuSize, std::memory_order_relaxed);
    b->memory = desc.memory;
    b->usage = desc.usage;
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.label = sv(desc.name);
    bd.size = b->gpuSize;
    if (desc.memory == rhi::Memory::Readback) {
        // filled by copies (the renderer's readbacks); mapped when the submit that filled it is done
        const rhi::BufferUsage other = desc.usage & ~(rhi::buffer_usage::TransferDst | rhi::buffer_usage::TransferSrc);
        if (other) logWarn("WebGPU: readback buffer '{}' has GPU usages besides copies; only copies into it are read back", desc.name ? desc.name : "");
        b->mapRead = true;
        bd.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
    } else {
        bd.usage = bufferUsage(desc.usage);
    }
    b->buffer = wgpuDeviceCreateBuffer(device_, &bd);
    if (desc.memory != rhi::Memory::GpuOnly) {
#ifdef _WIN32
        if (desc.memory == rhi::Memory::Upload) {
            // the pages the CPU writes are what is sent before a submit (no flush calls needed)
            b->shadow = static_cast<uint8_t*>(VirtualAlloc(nullptr, b->gpuSize, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE));
            b->writeWatch = b->shadow != nullptr;
        }
#endif
        if (!b->shadow) b->shadow = new uint8_t[b->gpuSize]();
        if (desc.memory == rhi::Memory::Upload) uploadBuffers_.push_back(b);
    }
    return handle<rhi::Buffer>(b);
}

void WebGpuDevice::destroyBufferImpl(rhi::Buffer buffer) {
    BufferRec* b = rec<BufferRec>(buffer.value);
    if (!b) return;
    memoryBytes_.fetch_sub(b->gpuSize, std::memory_order_relaxed);
    defer([this, b] {
        abandonMaps(b);
        uploadBuffers_.erase(std::remove(uploadBuffers_.begin(), uploadBuffers_.end(), b), uploadBuffers_.end());
        readbackPending_.erase(std::remove(readbackPending_.begin(), readbackPending_.end(), b), readbackPending_.end());
        wgpuBufferDestroy(b->buffer);
        wgpuBufferRelease(b->buffer);
#ifdef _WIN32
        if (b->writeWatch) VirtualFree(b->shadow, 0, MEM_RELEASE);
        else delete[] b->shadow;
#else
        delete[] b->shadow;
#endif
        delete b;
    });
}

void* WebGpuDevice::mapped(rhi::Buffer buffer) const {
    const BufferRec* b = rec<BufferRec>(buffer.value);
    return b ? b->shadow : nullptr;
}

void WebGpuDevice::flush(rhi::Buffer buffer, uint64_t offset, uint64_t size) {
    // write-watched buffers need nothing; elsewhere the range goes at once
    BufferRec* b = rec<BufferRec>(buffer.value);
    if (!b || b->writeWatch || !b->shadow || b->memory != rhi::Memory::Upload) return;
    b->flushed = true;
    if (size == UINT64_MAX || offset + size > b->gpuSize) size = b->gpuSize - offset;
    const uint64_t begin = offset & ~uint64_t{3}, end = std::min(alignUp(offset + size, 4), b->gpuSize);
    wgpuQueueWriteBuffer(queue_, b->buffer, begin, b->shadow + begin, end - begin);
}

uint64_t WebGpuDevice::bufferSize(rhi::Buffer buffer) const {
    const BufferRec* b = rec<BufferRec>(buffer.value);
    return b ? b->size : 0;
}

void WebGpuDevice::uploadWrittenBuffers() {
#ifdef _WIN32
    static std::vector<void*> pages;
    for (BufferRec* b : uploadBuffers_) {
        if (!b->writeWatch) continue;
        const size_t pageCount = static_cast<size_t>(b->gpuSize / 4096 + 2);
        if (pages.size() < pageCount) pages.resize(pageCount);
        ULONG_PTR count = pageCount;
        ULONG granularity = 4096;
        if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, b->shadow, b->gpuSize, pages.data(), &count, &granularity) != 0 || count == 0) continue;
        // runs of written pages, one write each
        for (ULONG_PTR i = 0; i < count;) {
            uint64_t begin = static_cast<uint64_t>(static_cast<uint8_t*>(pages[i]) - b->shadow);
            ULONG_PTR j = i + 1;
            while (j < count && static_cast<uint8_t*>(pages[j]) == static_cast<uint8_t*>(pages[j - 1]) + granularity) ++j;
            uint64_t end = static_cast<uint64_t>(static_cast<uint8_t*>(pages[j - 1]) - b->shadow) + granularity;
            end = std::min(end, b->gpuSize);
            if (end > begin) wgpuQueueWriteBuffer(queue_, b->buffer, begin, b->shadow + begin, end - begin);
            i = j;
        }
    }
#else
    // no page watch here: a buffer that is never flushed goes as a whole, one that is has sent its writes already
    for (BufferRec* b : uploadBuffers_)
        if (!b->flushed) wgpuQueueWriteBuffer(queue_, b->buffer, 0, b->shadow, b->gpuSize);
#endif
}

// ================================================================================ textures

rhi::Texture WebGpuDevice::createTextureImpl(const rhi::TextureDesc& desc) {
    auto* t = new TextureRec;
    t->desc = desc;
    t->desc.name = nullptr;
    memoryBytes_.fetch_add(rhi::textureBytes(desc), std::memory_order_relaxed);
    t->format = toWgpu(desc.format);
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.label = sv(desc.name);
    td.format = t->format;
    td.mipLevelCount = std::max(desc.mips, 1u);
    td.sampleCount = std::max(desc.samples, 1u);
    td.dimension = desc.type == rhi::TextureType::Tex3D ? WGPUTextureDimension_3D : WGPUTextureDimension_2D;
    td.size = {desc.width, desc.height,
               desc.type == rhi::TextureType::Tex3D ? desc.depth : desc.type == rhi::TextureType::Cube ? std::max(desc.layers, 6u) : desc.layers};
    WGPUTextureUsage u = WGPUTextureUsage_None;
    if (desc.usage & rhi::texture_usage::TransferSrc) u |= WGPUTextureUsage_CopySrc;
    if (desc.usage & rhi::texture_usage::TransferDst) u |= WGPUTextureUsage_CopyDst;
    if (desc.usage & rhi::texture_usage::Sampled) u |= WGPUTextureUsage_TextureBinding;
    if (desc.usage & rhi::texture_usage::Storage) u |= WGPUTextureUsage_StorageBinding;
    if (desc.usage & (rhi::texture_usage::ColorAttachment | rhi::texture_usage::DepthStencilAttachment)) u |= WGPUTextureUsage_RenderAttachment;
    // clears outside render passes are clear passes: textures that may be cleared are attachments too
    if ((desc.usage & rhi::texture_usage::TransferDst) && renderable(t->format, rg11b10Renderable_))
        u |= WGPUTextureUsage_RenderAttachment;
    td.usage = u;
    const WGPUTextureFormat partner = srgbPartner(t->format);
    if (partner != WGPUTextureFormat_Undefined) {
        td.viewFormatCount = 1;
        td.viewFormats = &partner;
    }
    t->texture = wgpuDeviceCreateTexture(device_, &td);
    return handle<rhi::Texture>(t);
}

void WebGpuDevice::destroyTextureImpl(rhi::Texture texture) {
    TextureRec* t = rec<TextureRec>(texture.value);
    if (!t) return;
    if (!t->external) memoryBytes_.fetch_sub(rhi::textureBytes(t->desc), std::memory_order_relaxed);
    defer([t] {
        if (!t->external) wgpuTextureDestroy(t->texture);
        wgpuTextureRelease(t->texture);
        delete t;
    });
}

const rhi::TextureDesc& WebGpuDevice::textureDesc(rhi::Texture texture) const {
    static const rhi::TextureDesc none;
    const TextureRec* t = rec<TextureRec>(texture.value);
    return t ? t->desc : none;
}

rhi::TextureView WebGpuDevice::createViewImpl(rhi::Texture texture, const rhi::ViewDesc& desc) {
    TextureRec* t = rec<TextureRec>(texture.value);
    if (!t) return {};
    auto* v = new ViewRec;
    v->texture = t;
    v->format = desc.format == rhi::Format::Undefined ? t->desc.format : desc.format;
    v->dimension = viewDimension(desc.type);
    const uint32_t mips = std::max(t->desc.mips, 1u);
    const uint32_t layers = t->desc.type == rhi::TextureType::Tex3D ? 1 : t->desc.type == rhi::TextureType::Cube ? std::max(t->desc.layers, 6u) : t->desc.layers;
    v->baseMip = desc.baseMip;
    v->mipCount = desc.mipCount == UINT32_MAX ? mips - desc.baseMip : desc.mipCount;
    v->baseLayer = desc.baseLayer;
    v->layerCount = desc.layerCount == UINT32_MAX ? layers - desc.baseLayer : desc.layerCount;
    WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    vd.format = toWgpu(v->format);
    vd.dimension = v->dimension;
    vd.baseMipLevel = v->baseMip;
    vd.mipLevelCount = v->mipCount;
    vd.baseArrayLayer = v->baseLayer;
    vd.arrayLayerCount = v->dimension == WGPUTextureViewDimension_3D ? 1 : v->layerCount;
    vd.aspect = (desc.aspect == rhi::aspect::Depth && rhi::hasStencil(t->desc.format)) ? WGPUTextureAspect_DepthOnly : WGPUTextureAspect_All;
    v->view = wgpuTextureCreateView(t->texture, &vd);
    return handle<rhi::TextureView>(v);
}

void WebGpuDevice::destroyViewImpl(rhi::TextureView view) {
    ViewRec* v = rec<ViewRec>(view.value);
    if (!v) return;
    defer([v] {
        wgpuTextureViewRelease(v->view);
        if (v->depthOnly) wgpuTextureViewRelease(v->depthOnly);
        delete v;
    });
}

WGPUTextureView WebGpuDevice::nativeView(rhi::TextureView view) const {
    const ViewRec* v = rec<ViewRec>(view.value);
    return v ? v->view : nullptr;
}

WGPUTextureView WebGpuDevice::sampledView(ViewRec& v) {
    // a depth + stencil view sampled as a texture: its depth aspect only
    if (!rhi::hasStencil(v.texture->desc.format)) return v.view;
    if (!v.depthOnly) {
        WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
        vd.format = toWgpu(v.format);
        vd.dimension = v.dimension;
        vd.baseMipLevel = v.baseMip;
        vd.mipLevelCount = v.mipCount;
        vd.baseArrayLayer = v.baseLayer;
        vd.arrayLayerCount = v.layerCount;
        vd.aspect = WGPUTextureAspect_DepthOnly;
        v.depthOnly = wgpuTextureCreateView(v.texture->texture, &vd);
    }
    return v.depthOnly;
}

rhi::Sampler WebGpuDevice::createSampler(const rhi::SamplerDesc& desc) {
    auto* s = new SamplerRec;
    s->desc = desc;
    WGPUSamplerDescriptor d = WGPU_SAMPLER_DESCRIPTOR_INIT;
    d.addressModeU = address(desc.addressU);
    d.addressModeV = address(desc.addressV);
    d.addressModeW = address(desc.addressW);
    d.magFilter = desc.magFilter == rhi::Filter::Linear ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
    d.minFilter = desc.minFilter == rhi::Filter::Linear ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
    d.mipmapFilter = desc.mipmapMode == rhi::MipmapMode::Linear ? WGPUMipmapFilterMode_Linear : WGPUMipmapFilterMode_Nearest;
    d.lodMinClamp = desc.minLod;
    d.lodMaxClamp = std::min(desc.maxLod, 32.0f);
    if (desc.compare) d.compare = compare(desc.compareOp);
    // anisotropy needs linear filtering everywhere in WebGPU
    const bool allLinear = d.magFilter == WGPUFilterMode_Linear && d.minFilter == WGPUFilterMode_Linear && d.mipmapFilter == WGPUMipmapFilterMode_Linear;
    d.maxAnisotropy = static_cast<uint16_t>(allLinear && desc.maxAnisotropy > 1.0f ? std::min(desc.maxAnisotropy, 16.0f) : 1.0f);
    s->sampler = wgpuDeviceCreateSampler(device_, &d);
    s->filtering = d.magFilter == WGPUFilterMode_Linear || d.minFilter == WGPUFilterMode_Linear || d.mipmapFilter == WGPUMipmapFilterMode_Linear;
    return handle<rhi::Sampler>(s);
}

WGPUSampler WebGpuDevice::nearestOf(SamplerRec& s) {
    if (!s.filtering) return s.sampler;
    if (!s.nearest) {
        rhi::SamplerDesc d = s.desc;
        d.magFilter = d.minFilter = rhi::Filter::Nearest;
        d.mipmapMode = rhi::MipmapMode::Nearest;
        d.maxAnisotropy = 0.0f;
        SamplerRec* n = rec<SamplerRec>(createSampler(d).value);
        s.nearest = n->sampler;
        delete n;  // the record only: s owns the sampler now
    }
    return s.nearest;
}

void WebGpuDevice::destroySampler(rhi::Sampler sampler) {
    SamplerRec* s = rec<SamplerRec>(sampler.value);
    if (!s) return;
    defer([s] {
        wgpuSamplerRelease(s->sampler);
        if (s->nearest) wgpuSamplerRelease(s->nearest);
        delete s;
    });
}

bool WebGpuDevice::linearFilter(rhi::Format format) const {
    const WGPUTextureFormat f = toWgpu(format);
    if (isDepthOrStencil(f)) return false;
    if (isFloat32(f)) return float32Filterable_;
    return f != WGPUTextureFormat_R8Uint && f != WGPUTextureFormat_R32Uint && f != WGPUTextureFormat_RGBA16Uint;
}

// ================================================================================ shaders

rhi::ShaderModule WebGpuDevice::createShaderImpl(const rhi::ShaderCode& code, const char* name) {
    // WGSL text: code.wgsl, or in code.spirv's words (zero-padded)
    std::string_view source = code.wgsl;
    if (source.empty() && !code.spirv.empty()) {
        const char* p = reinterpret_cast<const char*>(code.spirv.data());
        size_t n = code.spirv.size_bytes();
        while (n > 0 && p[n - 1] == 0) --n;
        source = std::string_view(p, n);
        if (code.spirv[0] == 0x07230203u) {
            logError("[webgpu] shader {}: SPIR-V given to the WebGPU backend (it needs the WGSL variant)", name ? name : "");
            return {};
        }
    }
    auto* s = new ShaderRec;
    s->name = name ? name : "";
    std::string error;
    if (!fixupWgsl(source, s->wgsl, &error)) {
        logError("[webgpu] shader {}: {}", s->name, error);
        delete s;
        return {};
    }
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = sv(s->wgsl.code);
    WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    md.nextInChain = &wgsl.chain;
    md.label = sv(s->name);
    s->module = wgpuDeviceCreateShaderModule(device_, &md);
    // compilation errors: logged with the shader's name (an invalid module would only fail pipelines later)
    struct Info {
        WebGpuDevice* self;
        ShaderRec* shader;
        bool failed = false;
    } info{this, s};
    WGPUCompilationInfoCallbackInfo cb = WGPU_COMPILATION_INFO_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_WaitAnyOnly;
    cb.callback = [](WGPUCompilationInfoRequestStatus, WGPUCompilationInfo const* ci, void* u, void*) {
        auto* in = static_cast<Info*>(u);
        if (!ci) return;
        for (size_t i = 0; i < ci->messageCount; ++i) {
            const WGPUCompilationMessage& m = ci->messages[i];
            if (m.type != WGPUCompilationMessageType_Error) continue;
            in->failed = true;
            ++in->self->errors_;
            logError("[webgpu] shader {} ({}:{}): {}", in->shader->name, m.lineNum, m.linePos, text(m.message));
        }
    };
    cb.userdata1 = &info;
    if (!kCanWait) {
        // a browser answers later: the errors are logged then (pipelines made with the module fail too)
        cb.mode = WGPUCallbackMode_AllowSpontaneous;
        cb.callback = [](WGPUCompilationInfoRequestStatus, WGPUCompilationInfo const* ci, void* u, void* d) {
            std::unique_ptr<std::string> name(static_cast<std::string*>(u));
            for (size_t i = 0; ci && i < ci->messageCount; ++i) {
                const WGPUCompilationMessage& m = ci->messages[i];
                if (m.type != WGPUCompilationMessageType_Error) continue;
                static_cast<WebGpuDevice*>(d)->countError();
                logError("[webgpu] shader {} ({}:{}): {}", *name, m.lineNum, m.linePos, text(m.message));
            }
        };
        cb.userdata1 = new std::string(s->name);
        cb.userdata2 = this;
        wgpuShaderModuleGetCompilationInfo(s->module, cb);
    } else {
        waitFor(instance_, wgpuShaderModuleGetCompilationInfo(s->module, cb));
    }
    if (info.failed) {
        wgpuShaderModuleRelease(s->module);
        delete s;
        return {};
    }
    return handle<rhi::ShaderModule>(s);
}

void WebGpuDevice::destroyShaderImpl(rhi::ShaderModule module) {
    ShaderRec* s = rec<ShaderRec>(module.value);
    if (!s) return;
    // pipelines are made from it when first drawn: they keep it (ShaderRec::references)
    defer([s] { s->release(); });
}

// ================================================================================ layouts and pipelines

rhi::ResourceSetLayout WebGpuDevice::createSetLayoutImpl(std::span<const rhi::ResourceBinding> bindings) {
    auto* l = new SetLayoutRec;
    l->bindings.assign(bindings.begin(), bindings.end());
    std::sort(l->bindings.begin(), l->bindings.end(), [](const auto& a, const auto& b) { return a.binding < b.binding; });
    for (const rhi::ResourceBinding& b : l->bindings)
        if (b.type == rhi::ResourceType::UniformBufferDynamic || b.type == rhi::ResourceType::StorageBufferDynamic) l->dynamicBindings.push_back(b.binding);
    return handle<rhi::ResourceSetLayout>(l);
}

void WebGpuDevice::destroySetLayoutImpl(rhi::ResourceSetLayout layout) {
    SetLayoutRec* l = rec<SetLayoutRec>(layout.value);
    if (l) defer([l] { delete l; });
}

rhi::PipelineLayout WebGpuDevice::createPipelineLayoutImpl(const rhi::PipelineLayoutDesc& desc) {
    auto* l = new PipelineLayoutRec;
    for (rhi::ResourceSetLayout s : desc.sets) l->sets.push_back(rec<SetLayoutRec>(s.value));
    for (const rhi::PushConstantRange& r : desc.pushConstants) l->pushSize = std::max(l->pushSize, r.offset + r.size);
    return handle<rhi::PipelineLayout>(l);
}

void WebGpuDevice::destroyPipelineLayoutImpl(rhi::PipelineLayout layout) {
    PipelineLayoutRec* l = rec<PipelineLayoutRec>(layout.value);
    if (l) defer([l] { delete l; });
}

namespace {

// Adds a module's resources to a pipeline's groups (the stages that use each one).
void addResources(PipelineRec& p, const ShaderRec* s, WGPUShaderStage stage) {
    if (!s) return;
    for (const WgslResource& r : s->wgsl.resources) {
        if (r.group >= 4) continue;
        if (r.kind == WgslResource::Kind::Push) p.usesPush = true;
        auto& group = p.groups[r.group];
        auto it = std::find_if(group.begin(), group.end(), [&](const PipelineResource& x) { return x.resource.binding == r.binding; });
        if (it == group.end()) group.push_back({r, stage});
        else it->visibility |= stage;
        p.groupCount = std::max(p.groupCount, r.group + 1);
    }
    for (auto& g : p.groups) std::sort(g.begin(), g.end(), [](const auto& a, const auto& b) { return a.resource.binding < b.resource.binding; });
}

}  // namespace

rhi::Pipeline WebGpuDevice::createGraphicsPipelineImpl(const rhi::GraphicsPipelineDesc& desc) {
    auto* p = new PipelineRec;
    p->name = desc.name ? desc.name : "";
    if (const PipelineLayoutRec* l = rec<PipelineLayoutRec>(desc.layout.value)) {
        for (const SetLayoutRec* s : l->sets) p->setLayouts.push_back(s ? *s : SetLayoutRec{});
        p->pushSize = l->pushSize;
    }
    p->vertex = rec<ShaderRec>(desc.vertex.value);
    p->fragment = rec<ShaderRec>(desc.fragment.value);
    p->vertexEntry = desc.vertexEntry ? desc.vertexEntry : "main";
    p->fragmentEntry = desc.fragmentEntry ? desc.fragmentEntry : "main";
    p->desc = desc;
    p->vertexBuffers.assign(desc.vertexBuffers.begin(), desc.vertexBuffers.end());
    p->vertexAttributes.assign(desc.vertexAttributes.begin(), desc.vertexAttributes.end());
    p->colorFormats.assign(desc.colorFormats.begin(), desc.colorFormats.end());
    p->blend.assign(desc.blend.begin(), desc.blend.end());
    p->desc.vertexBuffers = {};
    p->desc.vertexAttributes = {};
    p->desc.colorFormats = {};
    p->desc.blend = {};
    p->desc.name = nullptr;
    p->desc.vertexEntry = p->desc.fragmentEntry = nullptr;
    if (p->name.empty()) p->name = p->vertexEntry + (p->fragment ? " / " + p->fragmentEntry : std::string());
    if (!p->vertex) {
        logError("[webgpu] pipeline {}: no vertex shader", p->name);
        delete p;
        return {};
    }
    addResources(*p, p->vertex, WGPUShaderStage_Vertex);
    addResources(*p, p->fragment, WGPUShaderStage_Fragment);
    ++p->vertex->references;
    if (p->fragment) ++p->fragment->references;
    return handle<rhi::Pipeline>(p);
}

rhi::Pipeline WebGpuDevice::createComputePipelineImpl(const rhi::ComputePipelineDesc& desc) {
    auto* p = new PipelineRec;
    p->compute = true;
    p->name = desc.name ? desc.name : "";
    if (const PipelineLayoutRec* l = rec<PipelineLayoutRec>(desc.layout.value)) {
        for (const SetLayoutRec* s : l->sets) p->setLayouts.push_back(s ? *s : SetLayoutRec{});
        p->pushSize = l->pushSize;
    }
    p->fragment = rec<ShaderRec>(desc.shader.value);
    p->fragmentEntry = desc.entry ? desc.entry : "main";
    if (p->name.empty()) p->name = p->fragmentEntry;  // errors name the pipeline
    if (!p->fragment) {
        delete p;
        return {};
    }
    addResources(*p, p->fragment, WGPUShaderStage_Compute);
    ++p->fragment->references;
    return handle<rhi::Pipeline>(p);
}

void WebGpuDevice::destroyPipelineImpl(rhi::Pipeline pipeline) {
    PipelineRec* p = rec<PipelineRec>(pipeline.value);
    if (!p) return;
    defer([p] {
        for (auto& v : p->variants) {
            if (v.render) wgpuRenderPipelineRelease(v.render);
            if (v.compute) wgpuComputePipelineRelease(v.compute);
        }
        if (p->vertex) p->vertex->release();
        if (p->fragment) p->fragment->release();
        delete p;
    });
}

WGPUBindGroupLayout WebGpuDevice::internLayout(const std::vector<WGPUBindGroupLayoutEntry>& entries) {
    // equal descriptions share one layout object (bind groups are cached per layout)
    std::string key;
    for (const WGPUBindGroupLayoutEntry& e : entries) {
        const uint64_t fields[] = {e.binding,
                                   e.visibility,
                                   static_cast<uint64_t>(e.buffer.type),
                                   e.buffer.hasDynamicOffset,
                                   static_cast<uint64_t>(e.sampler.type),
                                   static_cast<uint64_t>(e.texture.sampleType),
                                   static_cast<uint64_t>(e.texture.viewDimension),
                                   e.texture.multisampled,
                                   static_cast<uint64_t>(e.storageTexture.access),
                                   static_cast<uint64_t>(e.storageTexture.format),
                                   static_cast<uint64_t>(e.storageTexture.viewDimension)};
        key.append(reinterpret_cast<const char*>(fields), sizeof fields);
    }
    for (auto& [k, layout] : layouts_)
        if (k == key) return layout;
    WGPUBindGroupLayoutDescriptor d = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    d.entryCount = entries.size();
    d.entries = entries.data();
    WGPUBindGroupLayout layout = wgpuDeviceCreateBindGroupLayout(device_, &d);
    layouts_.emplace_back(std::move(key), layout);
    return layout;
}

namespace {

bool unfilterable(WGPUTextureFormat f, bool float32Filterable) { return isDepthOrStencil(f) || (isFloat32(f) && !float32Filterable); }

}  // namespace

WGPUBindGroupLayout WebGpuDevice::groupLayout(PipelineRec& p, uint32_t g, const SetRec* set, uint64_t promote) {
    std::vector<WGPUBindGroupLayoutEntry> entries;
    const SetLayoutRec* setLayout = g < p.setLayouts.size() ? &p.setLayouts[g] : nullptr;
    auto boundView = [&](uint32_t rhiBinding) -> const ViewRec* {
        if (!set || rhiBinding >= set->slots.size() || !set->written[rhiBinding]) return nullptr;
        return rec<ViewRec>(set->slots[rhiBinding].view.value);
    };
    auto textureUnfilterable = [&](const WgslResource& r) {
        if (r.kind == WgslResource::Kind::DepthTexture) return true;
        if (r.multisampled) return true;
        const ViewRec* v = boundView(r.rhiBinding);
        return v && unfilterable(toWgpu(v->format), float32Filterable_);
    };
    for (size_t index = 0; index < p.groups[g].size(); ++index) {
        const PipelineResource& pr = p.groups[g][index];
        const WgslResource& r = pr.resource;
        WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        e.binding = r.binding;
        e.visibility = pr.visibility;
        switch (r.kind) {
            case WgslResource::Kind::Push:
                e.buffer.type = WGPUBufferBindingType_Uniform;
                e.buffer.hasDynamicOffset = true;
                break;
            case WgslResource::Kind::UniformBuffer:
            case WgslResource::Kind::StorageBuffer:
            case WgslResource::Kind::ReadOnlyStorageBuffer: {
                e.buffer.type = r.kind == WgslResource::Kind::UniformBuffer   ? WGPUBufferBindingType_Uniform
                                : r.kind == WgslResource::Kind::StorageBuffer ? WGPUBufferBindingType_Storage
                                                                               : WGPUBufferBindingType_ReadOnlyStorage;
                if (index < 64 && (promote >> index) & 1) e.buffer.type = WGPUBufferBindingType_Storage;
                const rhi::ResourceBinding* b = setLayout ? setLayout->find(r.rhiBinding) : nullptr;
                e.buffer.hasDynamicOffset =
                    b && (b->type == rhi::ResourceType::UniformBufferDynamic || b->type == rhi::ResourceType::StorageBufferDynamic);
                break;
            }
            case WgslResource::Kind::Sampler: {
                // the sampler of a combined pair whose texture cannot be filtered: a non-filtering one
                bool filtering = true;
                if (set && r.rhiBinding < set->slots.size() && set->written[r.rhiBinding]) {
                    const SamplerRec* s = rec<SamplerRec>(set->slots[r.rhiBinding].sampler.value);
                    filtering = s ? s->filtering : true;
                }
                if (r.combinedSampler) {
                    for (const PipelineResource& other : p.groups[g])
                        if (!other.resource.combinedSampler && other.resource.rhiBinding == r.rhiBinding &&
                            (other.resource.kind == WgslResource::Kind::Texture || other.resource.kind == WgslResource::Kind::DepthTexture) &&
                            textureUnfilterable(other.resource))
                            filtering = false;
                }
                e.sampler.type = filtering ? WGPUSamplerBindingType_Filtering : WGPUSamplerBindingType_NonFiltering;
                break;
            }
            case WgslResource::Kind::ComparisonSampler: e.sampler.type = WGPUSamplerBindingType_Comparison; break;
            case WgslResource::Kind::Texture:
                e.texture.viewDimension = r.dimension;
                e.texture.multisampled = r.multisampled;
                e.texture.sampleType = r.sampleType != WGPUTextureSampleType_Float ? r.sampleType
                                       : textureUnfilterable(r)                    ? WGPUTextureSampleType_UnfilterableFloat
                                                                                   : WGPUTextureSampleType_Float;
                break;
            case WgslResource::Kind::DepthTexture:
                e.texture.viewDimension = r.dimension;
                e.texture.multisampled = r.multisampled;
                e.texture.sampleType = WGPUTextureSampleType_Depth;
                break;
            case WgslResource::Kind::StorageTexture:
                e.storageTexture.access = r.access;
                e.storageTexture.format = r.storageFormat;
                e.storageTexture.viewDimension = r.dimension;
                break;
        }
        entries.push_back(e);
    }
    return internLayout(entries);
}

WGPUTextureView WebGpuDevice::dummyView(const WGPUBindGroupLayoutEntry& e) {
    const bool storage = e.storageTexture.format != WGPUTextureFormat_Undefined;
    const WGPUTextureViewDimension dim = storage ? e.storageTexture.viewDimension : e.texture.viewDimension;
    WGPUTextureFormat format = storage ? e.storageTexture.format : WGPUTextureFormat_RGBA8Unorm;
    if (!storage) {
        switch (e.texture.sampleType) {
            case WGPUTextureSampleType_Depth: format = WGPUTextureFormat_Depth32Float; break;
            case WGPUTextureSampleType_UnfilterableFloat: format = WGPUTextureFormat_R32Float; break;
            case WGPUTextureSampleType_Uint: format = e.texture.multisampled ? WGPUTextureFormat_RGBA16Uint : WGPUTextureFormat_R32Uint; break;  // (R32 has no samples)
            case WGPUTextureSampleType_Sint: format = e.texture.multisampled ? WGPUTextureFormat_RGBA16Sint : WGPUTextureFormat_R32Sint; break;
            default: break;
        }
    }
    const uint32_t samples = e.texture.multisampled ? 4 : 1;
    const std::string key = std::to_string(dim) + "/" + std::to_string(format) + "/" + std::to_string(samples) + (storage ? "s" : "t");
    for (auto& [k, v] : dummyViews_)
        if (k == key) return v;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.label = sv("dummy");
    td.format = format;
    td.sampleCount = samples;
    td.dimension = dim == WGPUTextureViewDimension_3D ? WGPUTextureDimension_3D : WGPUTextureDimension_2D;
    td.size = {1, 1, (dim == WGPUTextureViewDimension_Cube || dim == WGPUTextureViewDimension_CubeArray) ? 6u : 1u};
    td.usage = storage ? WGPUTextureUsage_StorageBinding : (WGPUTextureUsage_TextureBinding | (samples > 1 ? WGPUTextureUsage_RenderAttachment : 0));
    WGPUTexture t = wgpuDeviceCreateTexture(device_, &td);
    dummyTextures_.push_back(t);
    WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    vd.dimension = dim;
    WGPUTextureView v = wgpuTextureCreateView(t, &vd);
    dummyViews_.emplace_back(key, v);
    return v;
}

WGPUSampler WebGpuDevice::dummySampler(WGPUSamplerBindingType type) {
    const size_t i = type == WGPUSamplerBindingType_Comparison ? 2 : type == WGPUSamplerBindingType_NonFiltering ? 1 : 0;
    if (!dummySamplers_[i]) {
        WGPUSamplerDescriptor d = WGPU_SAMPLER_DESCRIPTOR_INIT;
        if (i == 0) d.magFilter = d.minFilter = WGPUFilterMode_Linear;
        if (i == 2) d.compare = WGPUCompareFunction_LessEqual;
        dummySamplers_[i] = wgpuDeviceCreateSampler(device_, &d);
    }
    return dummySamplers_[i];
}

WGPUBuffer WebGpuDevice::aliasDummy(size_t index) {
    while (aliasDummies_.size() <= index) {
        WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
        bd.label = sv("alias dummy");
        bd.size = 65536;
        bd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
        aliasDummies_.push_back(wgpuDeviceCreateBuffer(device_, &bd));
    }
    return aliasDummies_[index];
}

WGPUBindGroup WebGpuDevice::bindGroup(SetRec* set, PipelineRec& p, uint32_t g, WGPUBindGroupLayout layout, uint64_t promote) {
    SetRec* s = set ? set : &emptySet_;
    const bool push = p.usesPush && g == kPushGroup;
    for (const SetRec::Group& c : s->groups)
        if (c.layout == layout && (!push || c.pushGeneration == pushGeneration_)) return c.group;
    // the layout's entries again (same order as groupLayout)
    std::vector<WGPUBindGroupEntry> entries;
    for (const PipelineResource& pr : p.groups[g]) {
        const WgslResource& r = pr.resource;
        WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
        e.binding = r.binding;
        const bool written = r.rhiBinding < s->slots.size() && s->written[r.rhiBinding];
        const rhi::ResourceWrite* w = written ? &s->slots[r.rhiBinding] : nullptr;
        switch (r.kind) {
            case WgslResource::Kind::Push:
                e.buffer = pushRing_;
                e.offset = 0;
                e.size = alignUp(std::max(p.pushSize, 16u), 16);
                break;
            case WgslResource::Kind::UniformBuffer:
            case WgslResource::Kind::StorageBuffer:
            case WgslResource::Kind::ReadOnlyStorageBuffer: {
                const BufferRec* b = w ? rec<BufferRec>(w->buffer.value) : nullptr;
                if (!b) {
                    e.buffer = dummyBuffer_;
                    e.size = 256;
                    break;
                }
                e.buffer = b->buffer;
                e.offset = w->offset;
                e.size = w->range == UINT64_MAX ? b->gpuSize - w->offset : alignUp(w->range, 4);
                if (r.kind == WgslResource::Kind::UniformBuffer) e.size = std::min<uint64_t>(e.size, limits_.maxUniformBufferBindingSize);
                e.size = std::min(e.size, b->gpuSize - w->offset);
                break;
            }
            case WgslResource::Kind::Sampler:
            case WgslResource::Kind::ComparisonSampler: {
                SamplerRec* sr = w ? rec<SamplerRec>(w->sampler.value) : nullptr;
                WGPUSamplerBindingType type = WGPUSamplerBindingType_Filtering;
                if (r.kind == WgslResource::Kind::ComparisonSampler) type = WGPUSamplerBindingType_Comparison;
                if (!sr) {
                    e.sampler = dummySampler(type);
                    break;
                }
                e.sampler = sr->sampler;
                break;
            }
            case WgslResource::Kind::Texture:
            case WgslResource::Kind::DepthTexture:
            case WgslResource::Kind::StorageTexture: {
                ViewRec* v = w ? rec<ViewRec>(w->view.value) : nullptr;
                if (v) {
                    e.textureView = r.kind == WgslResource::Kind::StorageTexture ? v->view : sampledView(*v);
                } else {
                    WGPUBindGroupLayoutEntry le = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
                    if (r.kind == WgslResource::Kind::StorageTexture) {
                        le.storageTexture.format = r.storageFormat;
                        le.storageTexture.viewDimension = r.dimension;
                    } else {
                        le.texture.viewDimension = r.dimension;
                        le.texture.multisampled = r.multisampled;
                        le.texture.sampleType = r.kind == WgslResource::Kind::DepthTexture ? WGPUTextureSampleType_Depth
                                                : r.multisampled && r.sampleType == WGPUTextureSampleType_Float ? WGPUTextureSampleType_UnfilterableFloat
                                                                                                                : r.sampleType;
                    }
                    e.textureView = dummyView(le);
                }
                break;
            }
        }
        entries.push_back(e);
    }
    // overlapping writable storage bindings of one buffer: the later ones get a buffer of their own
    {
        size_t dummies = 0;
        for (size_t i = 0; i < entries.size(); ++i) {
            const WgslResource& r = p.groups[g][i].resource;
            const bool writable = r.kind == WgslResource::Kind::StorageBuffer ||
                                  (r.kind == WgslResource::Kind::ReadOnlyStorageBuffer && i < 64 && ((promote >> i) & 1));
            if (!writable || !entries[i].buffer) continue;
            for (size_t j = 0; j < i; ++j) {
                const WgslResource& o = p.groups[g][j].resource;
                const bool otherWritable = o.kind == WgslResource::Kind::StorageBuffer ||
                                           (o.kind == WgslResource::Kind::ReadOnlyStorageBuffer && j < 64 && ((promote >> j) & 1));
                if (!otherWritable || entries[j].buffer != entries[i].buffer) continue;
                const bool overlap = entries[i].offset < entries[j].offset + entries[j].size && entries[j].offset < entries[i].offset + entries[i].size;
                if (!overlap) continue;
                entries[i].buffer = aliasDummy(dummies++);
                entries[i].offset = 0;
                entries[i].size = std::min<uint64_t>(entries[i].size, 65536);
                break;
            }
        }
    }
    // samplers paired with textures that cannot be filtered: their non-filtering copy (see groupLayout)
    for (size_t i = 0; i < entries.size(); ++i) {
        const WgslResource& r = p.groups[g][i].resource;
        if (r.kind != WgslResource::Kind::Sampler || !r.combinedSampler) continue;
        const bool written = r.rhiBinding < s->slots.size() && s->written[r.rhiBinding];
        SamplerRec* sr = written ? rec<SamplerRec>(s->slots[r.rhiBinding].sampler.value) : nullptr;
        const ViewRec* v = written ? rec<ViewRec>(s->slots[r.rhiBinding].view.value) : nullptr;
        bool texUnfilterable = false;
        for (const PipelineResource& other : p.groups[g])
            if (!other.resource.combinedSampler && other.resource.rhiBinding == r.rhiBinding)
                texUnfilterable = other.resource.kind == WgslResource::Kind::DepthTexture || other.resource.multisampled ||
                                  (v && unfilterable(toWgpu(v->format), float32Filterable_));
        if (texUnfilterable) entries[i].sampler = sr ? nearestOf(*sr) : dummySampler(WGPUSamplerBindingType_NonFiltering);
        else if (!sr) entries[i].sampler = dummySampler(WGPUSamplerBindingType_Filtering);
    }
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = layout;
    d.entryCount = entries.size();
    d.entries = entries.data();
    WGPUBindGroup group = wgpuDeviceCreateBindGroup(device_, &d);
    // a replaced push generation: drop the old one
    for (auto it = s->groups.begin(); it != s->groups.end(); ++it)
        if (it->layout == layout) {
            wgpuBindGroupRelease(it->group);
            s->groups.erase(it);
            break;
        }
    s->groups.push_back({layout, pushGeneration_, group});
    return group;
}

WGPUShaderModule WebGpuDevice::writableModule(ShaderRec* s, const PipelineRec& p, const std::array<uint64_t, 4>& promote) {
    if (!s) return nullptr;
    std::string key, code = s->wgsl.code;
    for (uint32_t g = 0; g < 4; ++g)
        for (size_t i = 0; i < p.groups[g].size() && i < 64; ++i) {
            if (!((promote[g] >> i) & 1)) continue;
            const WgslResource& r = p.groups[g][i].resource;
            const std::string decl = "@binding(" + std::to_string(r.binding) + ") @group(" + std::to_string(r.group) + ") var<storage, read>";
            const size_t at = code.find(decl);
            if (at == std::string::npos) continue;  // not in this module
            code.replace(at, decl.size(), "@binding(" + std::to_string(r.binding) + ") @group(" + std::to_string(r.group) + ") var<storage, read_write>");
            key += std::to_string(r.group) + "/" + std::to_string(r.binding) + ";";
        }
    if (key.empty()) return s->module;
    for (auto& [k, m] : s->writableVariants)
        if (k == key) return m;
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = sv(code);
    WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    md.nextInChain = &wgsl.chain;
    md.label = sv(s->name);
    WGPUShaderModule m = wgpuDeviceCreateShaderModule(device_, &md);
    s->writableVariants.emplace_back(key, m);
    return m;
}

WebGpuDevice::PipelineTiming WebGpuDevice::startPipelineTiming() const {
    PipelineTiming t;
    t.start = std::chrono::steady_clock::now();
#ifndef __EMSCRIPTEN__
    t.hits = blobHits_.load(std::memory_order_relaxed);
    t.stores = blobStores_.load(std::memory_order_relaxed);
#endif
    return t;
}

void WebGpuDevice::finishPipelineTiming(const char* name, const PipelineTiming& t, std::source_location where) {
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t.start).count();
#ifndef __EMSCRIPTEN__
    noteLatePipeline(name, ms, blobOutcome(t.hits, t.stores), where);
#else
    noteLatePipeline(name, ms, -1, where);
#endif
}

WGPUPipelineLayout WebGpuDevice::nativeLayout(const PipelineRec& p, const std::array<WGPUBindGroupLayout, 4>& layouts) {
    // groups without resources: empty layouts (WebGPU wants a layout for every group up to the last)
    std::array<WGPUBindGroupLayout, 4> all = layouts;
    for (uint32_t g = 0; g < p.groupCount; ++g)
        if (!all[g]) all[g] = internLayout({});
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = p.groupCount;
    pld.bindGroupLayouts = all.data();
    return wgpuDeviceCreatePipelineLayout(device_, &pld);
}

void WebGpuDevice::describe(PipelineRec& p, WGPUPipelineLayout layout, const std::array<uint64_t, 4>& promote, NativeDesc& out) {
    if (p.compute) {
        WGPUComputePipelineDescriptor& cd = out.compute;
        cd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
        cd.label = sv(p.name);
        cd.layout = layout;
        cd.compute.module = writableModule(p.fragment, p, promote);
        cd.compute.entryPoint = sv(p.fragmentEntry);
        return;
    }
    // vertex buffers: slot = the RHI binding
    uint32_t slots = 0;
    for (const rhi::VertexBufferLayout& b : p.vertexBuffers) slots = std::max(slots, b.binding + 1);
    out.attributes.assign(slots, {});
    for (const rhi::VertexAttribute& a : p.vertexAttributes)
        if (a.binding < slots) out.attributes[a.binding].push_back({nullptr, vertexFormat(a.format), a.offset, a.location});
    out.buffers.assign(slots, WGPU_VERTEX_BUFFER_LAYOUT_INIT);
    for (const rhi::VertexBufferLayout& b : p.vertexBuffers) {
        WGPUVertexBufferLayout& l = out.buffers[b.binding];
        l.stepMode = b.rate == rhi::VertexRate::Instance ? WGPUVertexStepMode_Instance : WGPUVertexStepMode_Vertex;
        l.arrayStride = b.stride;
        l.attributeCount = out.attributes[b.binding].size();
        l.attributes = out.attributes[b.binding].data();
    }
    const rhi::GraphicsPipelineDesc& d = p.desc;
    WGPURenderPipelineDescriptor& rd = out.render;
    rd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    rd.label = sv(p.name);
    rd.layout = layout;
    rd.vertex.module = writableModule(p.vertex, p, promote);
    rd.vertex.entryPoint = sv(p.vertexEntry);
    rd.vertex.bufferCount = out.buffers.size();
    rd.vertex.buffers = out.buffers.data();
    switch (d.topology) {
        case rhi::Topology::PointList: rd.primitive.topology = WGPUPrimitiveTopology_PointList; break;
        case rhi::Topology::LineList: rd.primitive.topology = WGPUPrimitiveTopology_LineList; break;
        case rhi::Topology::LineStrip: rd.primitive.topology = WGPUPrimitiveTopology_LineStrip; break;
        case rhi::Topology::TriangleStrip: rd.primitive.topology = WGPUPrimitiveTopology_TriangleStrip; break;
        default: rd.primitive.topology = WGPUPrimitiveTopology_TriangleList; break;
    }
    rd.primitive.frontFace = d.frontFace == rhi::FrontFace::Clockwise ? WGPUFrontFace_CW : WGPUFrontFace_CCW;
    rd.primitive.cullMode = d.cull == rhi::CullMode::Front ? WGPUCullMode_Front : d.cull == rhi::CullMode::Back ? WGPUCullMode_Back : WGPUCullMode_None;
    rd.primitive.unclippedDepth = d.depthClamp && depthClip_;
    out.ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    if (d.depthFormat != rhi::Format::Undefined) {
        out.ds.format = toWgpu(d.depthFormat);
        out.ds.depthWriteEnabled = d.depthWrite ? WGPUOptionalBool_True : WGPUOptionalBool_False;
        out.ds.depthCompare = d.depthTest ? compare(d.depthCompare) : WGPUCompareFunction_Always;
        if (d.depthBias) {
            out.ds.depthBias = static_cast<int32_t>(d.depthBiasConstant);
            out.ds.depthBiasSlopeScale = d.depthBiasSlope;
            out.ds.depthBiasClamp = d.depthBiasClamp;
        }
        rd.depthStencil = &out.ds;
    }
    rd.multisample.count = std::max(d.samples, 1u);
    out.targets.assign(p.colorFormats.size(), WGPU_COLOR_TARGET_STATE_INIT);
    out.blends.assign(p.colorFormats.size(), WGPUBlendState{});
    for (size_t i = 0; i < p.colorFormats.size(); ++i) {
        out.targets[i].format = toWgpu(p.colorFormats[i]);
        const rhi::BlendState b = i < p.blend.size() ? p.blend[i] : rhi::BlendState{};
        out.targets[i].writeMask = b.writeMask;
        if (b.enable) {
            out.blends[i].color = {blendOp(b.colorOp), blendFactor(b.srcColor), blendFactor(b.dstColor)};
            out.blends[i].alpha = {blendOp(b.alphaOp), blendFactor(b.srcAlpha), blendFactor(b.dstAlpha)};
            out.targets[i].blend = &out.blends[i];
        }
    }
    out.fs = WGPU_FRAGMENT_STATE_INIT;
    if (p.fragment) {
        out.fs.module = writableModule(p.fragment, p, promote);
        out.fs.entryPoint = sv(p.fragmentEntry);
        out.fs.targetCount = out.targets.size();
        out.fs.targets = out.targets.data();
        rd.fragment = &out.fs;
    }
}

const PipelineRec::Variant* WebGpuDevice::variant(PipelineRec& p, const std::array<WGPUBindGroupLayout, 4>& layouts,
                                                  const std::array<uint64_t, 4>& promote) {
    for (const PipelineRec::Variant& v : p.variants)
        if (v.layouts == layouts) return &v;
    PipelineRec::Variant v;
    v.layouts = layouts;
    WGPUPipelineLayout layout = nativeLayout(p, layouts);
    wgpuDevicePushErrorScope(device_, WGPUErrorFilter_Validation);
    {
        NativeDesc nd;
        describe(p, layout, promote, nd);
        const PipelineTiming timing = startPipelineTiming();
        if (p.compute) v.compute = wgpuDeviceCreateComputePipeline(device_, &nd.compute);
        else v.render = wgpuDeviceCreateRenderPipeline(device_, &nd.render);
        finishPipelineTiming(p.name.c_str(), timing);
    }
    struct Scope {
        std::string message;
        bool error = false;
    } scope;
    WGPUPopErrorScopeCallbackInfo cb = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_WaitAnyOnly;
    cb.callback = [](WGPUPopErrorScopeStatus, WGPUErrorType type, WGPUStringView message, void* u, void*) {
        auto* s = static_cast<Scope*>(u);
        if (type != WGPUErrorType_NoError) {
            s->error = true;
            s->message = text(message);
        }
    };
    cb.userdata1 = &scope;
    if (!kCanWait) {
        // a browser answers later: the error is logged then (the pipeline is invalid, its draws fail validation)
        cb.mode = WGPUCallbackMode_AllowSpontaneous;
        cb.callback = [](WGPUPopErrorScopeStatus, WGPUErrorType type, WGPUStringView message, void* u, void* d) {
            std::unique_ptr<std::string> name(static_cast<std::string*>(u));
            if (type == WGPUErrorType_NoError) return;
            static_cast<WebGpuDevice*>(d)->countError();
            logError("[webgpu] pipeline {}: {}", *name, text(message));
        };
        cb.userdata1 = new std::string(p.name);
        cb.userdata2 = this;
        wgpuDevicePopErrorScope(device_, cb);
    } else {
        waitFor(instance_, wgpuDevicePopErrorScope(device_, cb));
    }
    wgpuPipelineLayoutRelease(layout);
    if (scope.error) {
        ++errors_;
        logError("[webgpu] pipeline {}: {}", p.name, scope.message);
    }
    p.variants.push_back(v);
    const size_t made = p.variants.size() - 1;
    // The warm-up frame (inside rhi::AsyncPipelines) draws with what is bound in that one frame; later frames
    // usually bind ordinary resources (a history buffer instead of the first frame's dummy, ...). Making the
    // variant of the predicted layouts now as well keeps it out of the game (docs/design/pipeline-cache.md §5).
    if (inAsyncScope()) {
        const std::array<WGPUBindGroupLayout, 4> predicted = predictedLayouts(p);
        if (predicted != layouts) variant(p, predicted);  // (that call's own check stops here: its layouts are the predicted ones)
    }
    return &p.variants[made];
}

std::array<WGPUBindGroupLayout, 4> WebGpuDevice::predictedLayouts(PipelineRec& p) {
    std::array<WGPUBindGroupLayout, 4> layouts{};
    for (uint32_t g = 0; g < p.groupCount; ++g)
        if (!p.groups[g].empty()) layouts[g] = groupLayout(p, g, nullptr, 0);
    return layouts;
}

// ================================================================================ resource sets

rhi::ResourceSetPool WebGpuDevice::createSetPoolImpl(uint32_t maxSets, std::span<const rhi::PoolSize>, bool freeable) {
    auto* p = new PoolRec;
    p->maxSets = maxSets;
    p->freeable = freeable;
    return handle<rhi::ResourceSetPool>(p);
}

namespace {
void releaseGroups(SetRec* s) {
    for (SetRec::Group& g : s->groups) wgpuBindGroupRelease(g.group);
    s->groups.clear();
}
}  // namespace

void WebGpuDevice::destroySetPoolImpl(rhi::ResourceSetPool pool) {
    PoolRec* p = rec<PoolRec>(pool.value);
    if (!p) return;
    defer([p] {
        for (SetRec* s : p->sets) {
            releaseGroups(s);
            delete s;
        }
        delete p;
    });
}

void WebGpuDevice::resetSetPoolImpl(rhi::ResourceSetPool pool) {
    PoolRec* p = rec<PoolRec>(pool.value);
    if (!p) return;
    for (SetRec* s : p->sets) {
        releaseGroups(s);
        delete s;
    }
    p->sets.clear();
}

rhi::ResourceSet WebGpuDevice::allocateSetImpl(rhi::ResourceSetPool pool, rhi::ResourceSetLayout layout) {
    PoolRec* p = rec<PoolRec>(pool.value);
    SetLayoutRec* l = rec<SetLayoutRec>(layout.value);
    if (!p || !l || p->sets.size() >= p->maxSets) return {};
    auto* s = new SetRec;
    s->layout = l;
    s->pool = p;
    uint32_t maxBinding = 0;
    for (const rhi::ResourceBinding& b : l->bindings) maxBinding = std::max(maxBinding, b.binding + 1);
    s->slots.resize(maxBinding);
    s->written.assign(maxBinding, false);
    // immutable samplers are written already
    for (const rhi::ResourceBinding& b : l->bindings)
        if (b.immutableSampler) {
            s->slots[b.binding].sampler = b.immutableSampler;
            s->slots[b.binding].type = b.type;
        }
    p->sets.push_back(s);
    return handle<rhi::ResourceSet>(s);
}

void WebGpuDevice::freeSetImpl(rhi::ResourceSetPool pool, rhi::ResourceSet set) {
    PoolRec* p = rec<PoolRec>(pool.value);
    SetRec* s = rec<SetRec>(set.value);
    if (!p || !s) return;
    p->sets.erase(std::remove(p->sets.begin(), p->sets.end(), s), p->sets.end());
    releaseGroups(s);
    delete s;
}

void WebGpuDevice::updateSetImpl(rhi::ResourceSet set, std::span<const rhi::ResourceWrite> writes) {
    SetRec* s = rec<SetRec>(set.value);
    if (!s) return;
    for (const rhi::ResourceWrite& w : writes) {
        if (w.binding >= s->slots.size()) continue;  // arrays (arrayElement) are not used by the renderer
        rhi::ResourceWrite& slot = s->slots[w.binding];
        const rhi::Sampler immutable = slot.sampler;
        slot = w;
        const rhi::ResourceBinding* b = s->layout->find(w.binding);
        if (b && b->immutableSampler) slot.sampler = immutable;
        s->written[w.binding] = true;
    }
    ++s->version;
    releaseGroups(s);  // bind groups already encoded keep what they reference
}

// ================================================================================ timing

rhi::QueryPool WebGpuDevice::createTimestampPool(uint32_t count) {
    if (!timestampQueries_ || count == 0 || count > caps_.maxTimestampQueries) return {};
    auto* q = new QueryPoolRec;
    q->count = count;
    WGPUQuerySetDescriptor qd = WGPU_QUERY_SET_DESCRIPTOR_INIT;
    qd.type = WGPUQueryType_Timestamp;
    qd.count = count + 1;  // + a spare one for the missing side of a pass's timestampWrites in a browser (never read)
    q->set = wgpuDeviceCreateQuerySet(device_, &qd);
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.size = alignUp(uint64_t{count} * 8, 256);
    bd.usage = WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc;
    q->resolve = wgpuDeviceCreateBuffer(device_, &bd);
    bd.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
    for (QueryPoolRec::Readback& r : q->readbacks) r.buffer = wgpuDeviceCreateBuffer(device_, &bd);
    q->values.assign(count, 0);
    q->written.assign(count, false);
    queryPools_.push_back(q);
    return handle<rhi::QueryPool>(q);
}

void WebGpuDevice::destroyQueryPool(rhi::QueryPool pool) {
    QueryPoolRec* q = rec<QueryPoolRec>(pool.value);
    if (!q) return;
    defer([this, q] {
        abandonMaps(q);
        queryPools_.erase(std::remove(queryPools_.begin(), queryPools_.end(), q), queryPools_.end());
        wgpuQuerySetDestroy(q->set);
        wgpuQuerySetRelease(q->set);
        wgpuBufferDestroy(q->resolve);
        wgpuBufferRelease(q->resolve);
        for (QueryPoolRec::Readback& r : q->readbacks) {
            wgpuBufferDestroy(r.buffer);
            wgpuBufferRelease(r.buffer);
        }
        delete q;
    });
}

bool WebGpuDevice::timestamps(rhi::QueryPool pool, uint32_t first, uint32_t count, uint64_t* out) {
    QueryPoolRec* q = rec<QueryPoolRec>(pool.value);
    if (!q || !q->ready || first + count > q->count) return false;
    std::copy(q->values.begin() + first, q->values.begin() + first + count, out);
    return true;
}

// ================================================================================ work

void WebGpuDevice::defer(std::function<void()> fn) { pendingDeletions_.push_back(std::move(fn)); }

void WebGpuDevice::waitIdle() {
    if (!queue_) return;
    if (kCanWait) {  // (a browser: what follows needs no wait, WebGPU keeps what the GPU still uses alive)
        WGPUQueueWorkDoneCallbackInfo cb = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
        cb.mode = WGPUCallbackMode_WaitAnyOnly;
        cb.callback = [](WGPUQueueWorkDoneStatus, WGPUStringView, void*, void*) {};
        waitFor(instance_, wgpuQueueOnSubmittedWorkDone(queue_, cb));
    }
    finishSubmit(submits_);
    for (FrameData& f : frames_) f.submitted = false;
}

void WebGpuDevice::flushDeferred() {
    waitIdle();
    std::vector<std::function<void()>> run;
    for (FrameData& f : frames_) {
        run.swap(f.deletions);
        for (auto& fn : run) fn();
        run.clear();
    }
    // deletions may defer more (e.g. a pool freeing its sets): run until none are left
    while (!pendingDeletions_.empty()) {
        run.swap(pendingDeletions_);
        for (auto& fn : run) fn();
        run.clear();
    }
}

std::pair<WGPUBuffer, uint64_t> WebGpuDevice::stage(uint32_t segment, const void* data, uint64_t bytes) {
    constexpr uint64_t kChunk = 4u << 20;
    const uint64_t size = alignUp(std::max<uint64_t>(bytes, 4), 256);
    auto& chunks = staging_[segment];
    StagingChunk* chunk = nullptr;
    for (StagingChunk& c : chunks)
        if (c.size - c.used >= size) {
            chunk = &c;
            break;
        }
    if (!chunk) {
        StagingChunk c;
        c.size = std::max(kChunk, size);
        WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
        bd.label = sv("staging");
        bd.size = c.size;
        bd.usage = WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst | WGPUBufferUsage_Indirect;  // also copies of indirect arguments
        c.buffer = wgpuDeviceCreateBuffer(device_, &bd);
        chunks.push_back(c);
        chunk = &chunks.back();
    }
    const uint64_t offset = chunk->used;
    if (data) wgpuQueueWriteBuffer(queue_, chunk->buffer, offset, data, alignUp(bytes, 4));
    chunk->used += size;
    return {chunk->buffer, offset};
}

uint64_t WebGpuDevice::pushSlot(uint32_t segment, const void* data, uint32_t bytes) {
    uint64_t& used = pushUsed_[segment];
    if (used + 256 > pushSegmentBytes_) {
        static bool warned = false;
        if (!warned) logError("[webgpu] more than {} push constant blocks in one frame: the ring wraps", pushSegmentBytes_ / 256);
        warned = true;
        used = 0;
    }
    const uint64_t offset = segment * pushSegmentBytes_ + used;
    std::memcpy(pushShadow_.data() + offset, data, std::min<uint32_t>(bytes, 256));
    used += 256;
    return offset;
}

uint64_t WebGpuDevice::submit(WGPUCommandBuffer commands) {
    uploadWrittenBuffers();
    wgpuQueueSubmit(queue_, 1, &commands);
    wgpuCommandBufferRelease(commands);
    return ++submits_;
}

void WebGpuDevice::waitSubmit(WGPUFuture future) { waitFor(instance_, future); }

void WebGpuDevice::finishSubmit(uint64_t submit) {
    finishedSubmits_ = std::max(finishedSubmits_, submit);
    // readbacks: copy what the GPU wrote into the buffers' CPU copies
    for (auto it = readbackPending_.begin(); it != readbackPending_.end();) {
        BufferRec* b = *it;
        if (b->pendingSubmit > submit) {
            ++it;
            continue;
        }
        if (!kCanWait) {
            b->mapping = true;
            mapLater(b->buffer, b->gpuSize, b, &b->mapping, [b](const uint8_t* p) { std::memcpy(b->shadow, p, b->gpuSize); }, false);
        } else {
            WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
            cb.mode = WGPUCallbackMode_WaitAnyOnly;
            cb.callback = [](WGPUMapAsyncStatus, WGPUStringView, void*, void*) {};
            waitFor(instance_, wgpuBufferMapAsync(b->buffer, WGPUMapMode_Read, 0, b->gpuSize, cb));
            if (const void* p = wgpuBufferGetConstMappedRange(b->buffer, 0, b->gpuSize)) std::memcpy(b->shadow, p, b->gpuSize);
            wgpuBufferUnmap(b->buffer);
        }
        b->pendingSubmit = 0;
        it = readbackPending_.erase(it);
    }
    // texture rows copied with a 256-byte row pitch: into the buffers' CPU copies at their own pitch
    for (auto it = scatters_.begin(); it != scatters_.end();) {
        if (it->submit > submit) {
            ++it;
            continue;
        }
        const Scatter s = *it;
        auto spread = [s](const uint8_t* src) {
            if (!src || !s.target->shadow) return;
            for (uint32_t row = 0; row < s.rows; ++row) {
                const uint64_t dst = s.targetOffset + uint64_t{row} * s.targetPitch;
                if (dst + s.rowBytes <= s.target->gpuSize) std::memcpy(s.target->shadow + dst, src + uint64_t{row} * s.stagingPitch, s.rowBytes);
            }
        };
        if (!kCanWait) {
            mapLater(s.staging, s.stagingSize, s.target, nullptr, spread, true);
        } else {
            WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
            cb.mode = WGPUCallbackMode_WaitAnyOnly;
            cb.callback = [](WGPUMapAsyncStatus, WGPUStringView, void*, void*) {};
            waitFor(instance_, wgpuBufferMapAsync(s.staging, WGPUMapMode_Read, 0, s.stagingSize, cb));
            spread(static_cast<const uint8_t*>(wgpuBufferGetConstMappedRange(s.staging, 0, s.stagingSize)));
            wgpuBufferUnmap(s.staging);
            wgpuBufferDestroy(s.staging);
            wgpuBufferRelease(s.staging);
        }
        it = scatters_.erase(it);
    }
    for (QueryPoolRec* q : queryPools_)
        for (QueryPoolRec::Readback& r : q->readbacks) {
            if (!r.pendingSubmit || r.pendingSubmit > submit) continue;
            const uint64_t bytes = alignUp(uint64_t{q->count} * 8, 256);
            auto read = [q, written = r.written](const uint8_t* data) {
                if (!data) return;
                std::vector<uint64_t> values(q->count);
                std::memcpy(values.data(), data, values.size() * 8);
                for (uint32_t i = 0; i < q->count; ++i)
                    if (written[i]) q->values[i] = values[i];
                q->ready = true;
            };
            if (!kCanWait) {
                r.mapping = true;
                mapLater(r.buffer, bytes, q, &r.mapping, read, false);
            } else {
                WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
                cb.mode = WGPUCallbackMode_WaitAnyOnly;
                cb.callback = [](WGPUMapAsyncStatus, WGPUStringView, void*, void*) {};
                waitFor(instance_, wgpuBufferMapAsync(r.buffer, WGPUMapMode_Read, 0, bytes, cb));
                read(static_cast<const uint8_t*>(wgpuBufferGetConstMappedRange(r.buffer, 0, bytes)));
                wgpuBufferUnmap(r.buffer);
            }
            r.pendingSubmit = 0;
        }
}

void WebGpuDevice::mapLater(WGPUBuffer buffer, uint64_t bytes, const void* owner, bool* busy, std::function<void(const uint8_t*)> copy, bool owned) {
    auto* m = new PendingMap{buffer, bytes, owner, busy, std::move(copy), owned};
    if (!owned) wgpuBufferAddRef(buffer);  // (alive until the answer, whatever happens to its record)
    pendingMaps_.push_back(m);
    WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_AllowSpontaneous;
    cb.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* u, void*) {
        auto* m = static_cast<PendingMap*>(u);
        m->answered = true;
        m->ok = status == WGPUMapAsyncStatus_Success;
    };
    cb.userdata1 = m;
    wgpuBufferMapAsync(buffer, WGPUMapMode_Read, 0, bytes, cb);
}

void WebGpuDevice::finishMaps() {
    for (auto it = pendingMaps_.begin(); it != pendingMaps_.end();) {
        PendingMap* m = *it;
        if (!m->answered) {
            ++it;
            continue;
        }
        if (m->ok) {
            if (!m->abandoned)
                if (const void* p = wgpuBufferGetConstMappedRange(m->buffer, 0, m->bytes)) m->copy(static_cast<const uint8_t*>(p));
            wgpuBufferUnmap(m->buffer);
        }
        if (!m->abandoned && m->busy) *m->busy = false;
        if (m->owned) wgpuBufferDestroy(m->buffer);
        wgpuBufferRelease(m->buffer);
        delete m;
        it = pendingMaps_.erase(it);
    }
}

void WebGpuDevice::abandonMaps(const void* owner) {
    for (PendingMap* m : pendingMaps_)
        if (m->owner == owner) m->abandoned = true;
}

void WebGpuDevice::immediate(const std::function<void(rhi::CommandList&)>& record) {
    rhi::CommandList list;
    record(list);
    for (StagingChunk& c : staging_[2]) c.used = 0;
    pushUsed_[2] = 0;
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(device_, nullptr);
    translate(list, encoder, 2);
    WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, nullptr);
    wgpuCommandEncoderRelease(encoder);
    const uint64_t n = submit(commands);
    if (kCanWait) {  // (a browser: readbacks are answered later, see finishMaps)
        WGPUQueueWorkDoneCallbackInfo cb = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
        cb.mode = WGPUCallbackMode_WaitAnyOnly;
        cb.callback = [](WGPUQueueWorkDoneStatus, WGPUStringView, void*, void*) {};
        waitFor(instance_, wgpuQueueOnSubmittedWorkDone(queue_, cb));
    }
    finishSubmit(n);
}

// ================================================================================ frames

void WebGpuDevice::setVsync(bool on) {
    WGPUPresentMode mode = WGPUPresentMode_Fifo;  // always available, = vsync
    if (!on) {
        WGPUSurfaceCapabilities sc = WGPU_SURFACE_CAPABILITIES_INIT;
        wgpuSurfaceGetCapabilities(surface_, adapter_, &sc);
        for (size_t i = 0; i < sc.presentModeCount; ++i)
            if (sc.presentModes[i] == WGPUPresentMode_Mailbox || sc.presentModes[i] == WGPUPresentMode_Immediate) mode = sc.presentModes[i];
        wgpuSurfaceCapabilitiesFreeMembers(sc);
    }
    if (mode == presentMode_ && !surfaceDirty_) return;
    presentMode_ = mode;
    surfaceDirty_ = true;
}

double WebGpuDevice::waitForFrame() {
    FrameData& f = frames_[frameIndex_];
    if (!kCanWait || !f.submitted) return 0;
    ME_PROFILE_WAIT("Wait for GPU");  // the frame that used this slot (kFramesInFlight ago)
    const auto t0 = std::chrono::steady_clock::now();
    waitSubmit(f.done);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    finishSubmit(f.submit);
    f.submitted = false;
    return ms;
}

bool WebGpuDevice::beginFrame(rhi::CommandList*& commands, uint32_t& frameIndex) {
    using Clock = std::chrono::steady_clock;
    FrameData& f = frames_[frameIndex_];
    frameTimes_ = {};
    if (f.submitted) {
        if (kCanWait) {  // (a browser paces frames itself: requestAnimationFrame)
            ME_PROFILE_WAIT("Wait for GPU");  // the frame that used this slot (kFramesInFlight ago)
            const auto t0 = Clock::now();
            waitSubmit(f.done);
            frameTimes_.waitGpuMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        }
        finishSubmit(f.submit);
        f.submitted = false;
    }
    if (!kCanWait) finishMaps();  // the readbacks the browser has answered since the last frame
    std::vector<std::function<void()>> run;
    run.swap(f.deletions);
    for (auto& fn : run) fn();
    // what was deferred since the last beginFrame() waits for this frame: its UI was built before it began and may
    // draw a texture released meanwhile (a preview whose window was just closed)
    f.deletions.swap(pendingDeletions_);
    for (StagingChunk& c : staging_[frameIndex_]) c.used = 0;
    pushUsed_[frameIndex_] = 0;
    // the swapchain: made again after a resize
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    if (w <= 0 || h <= 0) return false;
    if (surfaceDirty_ || static_cast<uint32_t>(w) != surfaceWidth_ || static_cast<uint32_t>(h) != surfaceHeight_) {
        WGPUSurfaceConfiguration sc = WGPU_SURFACE_CONFIGURATION_INIT;
        sc.device = device_;
        sc.format = surfaceFormat_;
        sc.usage = WGPUTextureUsage_RenderAttachment;
        sc.width = static_cast<uint32_t>(w);
        sc.height = static_cast<uint32_t>(h);
        sc.presentMode = presentMode_;
        sc.alphaMode = WGPUCompositeAlphaMode_Auto;
#ifdef __EMSCRIPTEN__
        WGPUSurfaceColorManagement color = WGPU_SURFACE_COLOR_MANAGEMENT_INIT;
        color.colorSpace = WGPUPredefinedColorSpace_SRGB;
        color.toneMappingMode = hdr_ ? WGPUToneMappingMode_Extended : WGPUToneMappingMode_Standard;
        if (hdr_ || colorManaged_) sc.nextInChain = &color.chain;  // (a page without HDR is configured as ever)
        colorManaged_ = hdr_;
#endif
        wgpuSurfaceConfigure(surface_, &sc);
        surfaceWidth_ = sc.width;
        surfaceHeight_ = sc.height;
        surfaceDirty_ = false;
    }
#ifndef __EMSCRIPTEN__
    if (!acquireFrameTexture()) return false;
#endif
    f.commands.reset();
    commands = &f.commands;
    frameIndex = frameIndex_;
    inFrame_ = true;
    return true;
}

bool WebGpuDevice::acquireFrameTexture() {
    WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
    {
        ME_PROFILE_WAIT("Acquire swapchain image");
        const auto t0 = std::chrono::steady_clock::now();
        wgpuSurfaceGetCurrentTexture(surface_, &st);
        frameTimes_.acquireMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
    if (st.status != WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal && st.status != WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
        if (st.texture) wgpuTextureRelease(st.texture);
        surfaceDirty_ = true;
        return false;
    }
    if (st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) surfaceDirty_ = true;
    frameTexture_ = st.texture;
    return true;
}

void WebGpuDevice::endFrame(const std::function<void(WGPURenderPassEncoder)>& ui) {
    FrameData& f = frames_[frameIndex_];
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(device_, nullptr);
    const auto t0 = std::chrono::steady_clock::now();
    {
        ME_PROFILE_SCOPE("Translate commands (WebGPU)");
        translate(f.commands, encoder, frameIndex_);
    }
    lastTranslateMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    frameTimes_.translateMs = lastTranslateMs_;
#ifdef __EMSCRIPTEN__
    // In a browser the canvas texture lives only until the task that took it ends, and every wait of the
    // backend (immediate(), readbacks: wgpuInstanceWaitAny through Asyncify) ends the task. Recording may
    // wait (targets made in the frame clear themselves with immediate()), so the texture is taken here,
    // after recording and translating, and submitted without waiting; taken in beginFrame, a wait in the
    // frame destroyed it and the whole frame's submit (e.g. the sky's tables, made once) was rejected.
    acquireFrameTexture();  // without it: the frame's work without the UI (the canvas keeps its image)
#endif
    // the UI on the swapchain image
    WGPUTextureView target = frameTexture_ ? wgpuTextureCreateView(frameTexture_, nullptr) : nullptr;
    if (target) {
        WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        color.view = target;
        color.loadOp = WGPULoadOp_Clear;
        color.storeOp = WGPUStoreOp_Store;
        color.clearValue = {0.06, 0.06, 0.07, 1.0};
        WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rp.colorAttachmentCount = 1;
        rp.colorAttachments = &color;
        WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &rp);
        if (ui) ui(pass);
        wgpuRenderPassEncoderEnd(pass);
        wgpuRenderPassEncoderRelease(pass);
    }
    WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, nullptr);
    wgpuCommandEncoderRelease(encoder);
    const auto submitStart = std::chrono::steady_clock::now();
    submitTimes_[frameIndex_ % kFramesInFlight] = std::chrono::duration_cast<std::chrono::nanoseconds>(submitStart.time_since_epoch()).count();
    f.submit = submit(commands);
    frameTimes_.submitMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - submitStart).count();
    if (kCanWait) {
        WGPUQueueWorkDoneCallbackInfo cb = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
        cb.mode = WGPUCallbackMode_WaitAnyOnly;
        cb.callback = [](WGPUQueueWorkDoneStatus, WGPUStringView, void*, void*) {};
        f.done = wgpuQueueOnSubmittedWorkDone(queue_, cb);
    }
    f.submitted = true;
#ifndef __EMSCRIPTEN__
    {
        ME_PROFILE_WAIT("Present");  // with vsync: may wait for the display
        const auto presentStart = std::chrono::steady_clock::now();
        wgpuSurfacePresent(surface_);  // the browser presents the canvas when the frame's callback returns
        frameTimes_.presentMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - presentStart).count();
    }
#endif
    if (target) wgpuTextureViewRelease(target);
    if (frameTexture_) wgpuTextureRelease(frameTexture_);
    frameTexture_ = nullptr;
    ++frameNumber_;
    frameIndex_ = (frameIndex_ + 1) % kFramesInFlight;
    inFrame_ = false;
    beginPipelineFrame();  // the frame's pipeline counters (performance statistics, profiler)
#ifndef __EMSCRIPTEN__
    maybeSavePipelineCache();
#endif
}

// ================================================================================ internal pipelines

WGPURenderPipeline WebGpuDevice::clearPipeline(WGPUTextureFormat format, uint32_t samples) {
    for (const ClearPipeline& c : clearPipelines_)
        if (c.format == format && c.samples == samples) return c.pipeline;
    if (!clearShader_) {
        // a triangle over the viewport at the depth in the push block (the scissor limits it)
        static const char* kCode = R"(
@group(0) @binding(999) var<uniform> clearDepth : vec4<f32>;
@vertex fn vsClear(@builtin(vertex_index) i : u32) -> @builtin(position) vec4<f32> {
    let p = vec2<f32>(f32((i << 1u) & 2u), f32(i & 2u)) * 2.0 - 1.0;
    return vec4<f32>(p, clearDepth.x, 1.0);
}
)";
        WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
        wgsl.code = sv(kCode);
        WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
        md.nextInChain = &wgsl.chain;
        md.label = sv("clear depth");
        clearShader_ = wgpuDeviceCreateShaderModule(device_, &md);
    }
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = kPushBinding;
    e.visibility = WGPUShaderStage_Vertex;
    e.buffer.type = WGPUBufferBindingType_Uniform;
    e.buffer.hasDynamicOffset = true;
    WGPUBindGroupLayout bgl = internLayout({e});
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1;
    pld.bindGroupLayouts = &bgl;
    WGPUPipelineLayout layout = wgpuDeviceCreatePipelineLayout(device_, &pld);
    WGPURenderPipelineDescriptor rd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    rd.label = sv("clear depth");
    rd.layout = layout;
    rd.vertex.module = clearShader_;
    rd.vertex.entryPoint = sv("vsClear");
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = format;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Always;
    rd.depthStencil = &ds;
    rd.multisample.count = samples;
    WGPURenderPipeline pipeline = wgpuDeviceCreateRenderPipeline(device_, &rd);
    wgpuPipelineLayoutRelease(layout);
    clearPipelines_.push_back({format, samples, pipeline});
    return pipeline;
}

}  // namespace me::webgpu

namespace me::render {

BrowserDeviceState prepareBrowserDevice(bool allowCpu, std::string* error) {
#ifdef __EMSCRIPTEN__
    webgpu::BrowserDevice& b = webgpu::browserDevice();
    if (!b.started) {
        b.started = true;
        b.allowCpu = allowCpu;
        b.instance = wgpuCreateInstance(nullptr);
        if (!b.instance) {
            b.state = BrowserDeviceState::Failed;
            b.error = "this browser has no WebGPU (navigator.gpu)";
        } else {
            webgpu::requestBrowserDevice();
        }
    }
    if (b.state == BrowserDeviceState::Failed && error) *error = b.error;
#ifdef __EMSCRIPTEN_PTHREADS__
    if (!emscripten_is_main_runtime_thread()) {
        static bool asked = false;
        if (!std::exchange(asked, true)) {
            webgpu::meAwaitPicture();
            const pthread_t self = pthread_self();
            onPage([self] { webgpu::meSendPicture(self); });
        }
        if (b.state == BrowserDeviceState::Ready && !webgpu::meHavePicture()) return BrowserDeviceState::Pending;
    }
#endif
    return b.state;
#else
    (void)allowCpu;
    (void)error;
    return BrowserDeviceState::Ready;  // a native device is made by WebGpuDevice::init itself
#endif
}

}  // namespace me::render
