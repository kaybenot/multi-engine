// webgpu_tests: the WebGPU backend (package me.graphics.webgpu) and the choice of the graphics API.
//
//   webgpu_tests [--adapters] [--wgsl <dir>] [--no-window]
//
// 1. Adapters: every native API Dawn has on this computer (D3D12, D3D11, Vulkan, WARP), with the
//    features and limits the renderer needs.
// 2. The WGSL fixes (WgslFixup.h) on small modules: bindings, push constants, the clip-space flip.
// 3. Every engine shader (<shader dir>/*.wgsl) through the fixes into Dawn's compiler, on D3D12; with
//    --wgsl <dir> the .wgsl files there too (what shadergraph_tests / vfx_graph_tests compiled).
//    Rendering itself is tested by render_tests --rhi=webgpu (with a window).
// 4. The fallback chain of AppWindow (Vulkan -> WebGPU D3D12 -> D3D11 -> Vulkan through Dawn) with Vulkan
//    hidden from SDL, --rhi strict, --tier=full without Vulkan (small windows open; --no-window skips it).
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <webgpu/webgpu.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dxgi1_4.h>
#endif

#include <SDL3/SDL.h>

#include "WgslFixup.h"
#include "me/render/AppWindow.h"
#include "me/render/WebGpuBackend.h"
#include "me/rendering/RenderingSettings.h"

namespace {

int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                    \
    } while (0)

std::string text(WGPUStringView s) {
    if (!s.data) return {};
    return s.length == WGPU_STRLEN ? std::string(s.data) : std::string(s.data, s.length);
}

const char* backendName(WGPUBackendType t) {
    switch (t) {
        case WGPUBackendType_D3D12: return "D3D12";
        case WGPUBackendType_D3D11: return "D3D11";
        case WGPUBackendType_Vulkan: return "Vulkan";
        case WGPUBackendType_Metal: return "Metal";
        default: return "?";
    }
}

// dawn::native::DawnInstanceDescriptor and RequestAdapterOptionsLUID with their layouts in C (as in
// WebGpuDevice.cpp): where Dawn finds d3dcompiler_47.dll / vulkan-1.dll, and WARP by its LUID.
struct SearchPath {
    const char* data;
    size_t size;
};
struct DawnInstanceDescriptorC {
    WGPUChainedStruct chain;
    const SearchPath* paths;
    size_t pathCount;
    void* platform;
    int backendValidationLevel;
    bool beginCaptureOnStartup;
    WGPULoggingCallbackInfo logging;
};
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

WGPUInstance createInstance() {
    const WGPUInstanceFeatureName features[] = {WGPUInstanceFeatureName_TimedWaitAny};
    static char system[MAX_PATH] = {};
    const UINT n = GetSystemDirectoryA(system, MAX_PATH);
    if (n && n + 1 < MAX_PATH) system[n] = '\\', system[n + 1] = 0;
    static SearchPath path{system, std::strlen(system)};
    static DawnInstanceDescriptorC dawn{};
    dawn.chain.sType = WGPUSType_DawnInstanceDescriptor;
    dawn.paths = &path;
    dawn.pathCount = 1;
    dawn.backendValidationLevel = 2;  // disabled
    WGPUInstanceDescriptor d = WGPU_INSTANCE_DESCRIPTOR_INIT;
    d.nextInChain = &dawn.chain;
    d.requiredFeatureCount = 1;
    d.requiredFeatures = features;
    return wgpuCreateInstance(&d);
}

void waitFor(WGPUInstance instance, WGPUFuture future) {
    WGPUFutureWaitInfo w{future, false};
    wgpuInstanceWaitAny(instance, 1, &w, UINT64_MAX);
}

WGPUAdapter requestAdapter(WGPUInstance instance, WGPUBackendType backend, bool warp) {
    WGPURequestAdapterOptions o = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    o.backendType = backend;
    o.powerPreference = WGPUPowerPreference_HighPerformance;
    AdapterLuidC luid{};
    if (warp) {
        if (!warpLuid(luid.luid)) return nullptr;
        luid.chain.sType = WGPUSType_RequestAdapterOptionsLUID;
        o.nextInChain = &luid.chain;
    }
    WGPUAdapter result = nullptr;
    WGPURequestAdapterCallbackInfo cb = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_WaitAnyOnly;
    cb.callback = [](WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView, void* u, void*) {
        if (status == WGPURequestAdapterStatus_Success) *static_cast<WGPUAdapter*>(u) = adapter;
    };
    cb.userdata1 = &result;
    waitFor(instance, wgpuInstanceRequestAdapter(instance, &o, cb));
    return result;
}

void testAdapters(WGPUInstance instance) {
    std::printf("adapters\n");
    struct Try {
        const char* name;
        WGPUBackendType backend;
        bool warp;
    };
    const Try tries[] = {{"d3d12", WGPUBackendType_D3D12, false},
                         {"d3d11", WGPUBackendType_D3D11, false},
                         {"vulkan", WGPUBackendType_Vulkan, false},
                         {"warp", WGPUBackendType_D3D12, true},
                         {"warp11", WGPUBackendType_D3D11, true}};
    int found = 0;
    for (const Try& t : tries) {
        WGPUAdapter adapter = requestAdapter(instance, t.backend, t.warp);
        if (!adapter) {
            std::printf("  %-6s: none\n", t.name);
            continue;
        }
        ++found;
        WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
        wgpuAdapterGetInfo(adapter, &info);
        WGPULimits limits = WGPU_LIMITS_INIT;
        wgpuAdapterGetLimits(adapter, &limits);
        std::printf("  %-6s: %s (%s), storage buffers / stage %u, bind groups %u, timestamps %s\n", t.name, text(info.device).c_str(),
                    backendName(info.backendType), limits.maxStorageBuffersPerShaderStage, limits.maxBindGroups,
                    wgpuAdapterHasFeature(adapter, WGPUFeatureName_TimestampQuery) ? "yes" : "no");
        // the renderer's needs: 4 bind groups, 16 storage buffers in a stage (VFX), 8 color attachments
        CHECK(limits.maxBindGroups >= 4);
        CHECK(limits.maxStorageBuffersPerShaderStage >= 16);
        wgpuAdapterInfoFreeMembers(info);
        wgpuAdapterRelease(adapter);
    }
    CHECK(found > 0);
}

// ---- the fixes on small modules

void testFixups() {
    std::printf("WGSL fixes\n");
    using me::webgpu::WgslModule;
    using me::webgpu::WgslResource;
    const char* code = R"(requires immediate_address_space;
struct P { a : vec4<f32>, };
var<immediate> push_0 : P;
@binding(0) @group(0) var<uniform> frame_0 : P;
@binding(1) @group(0) var tex0_texture_0 : texture_2d<f32>;
@binding(2) @group(0) var tex0_sampler_0 : sampler;
@binding(2) @group(0) var tex1_texture_0 : texture_depth_2d;
@binding(3) @group(0) var tex1_sampler_0 : sampler_comparison;
@binding(5) @group(1) var<storage, read_write> data_0 : array<u32>;
@binding(6) @group(1) var outImage_0 : texture_storage_2d<rgba16float, write>;
struct V { @builtin(position) position_0 : vec4<f32>, @location(0) @interpolate(flat) id_0 : u32, };
struct Inner { @interpolate(flat) id_1 : u32, };
@vertex
fn vsMain(@builtin(vertex_index) i : u32) -> V
{
    var o : V;
    o.position_0 = vec4<f32>(push_0.a.xy, 0.0f, 1.0f);
    o.id_0 = i;
    return o;
}
)";
    WgslModule m;
    std::string error;
    CHECK(me::webgpu::fixupWgsl(code, m, &error));
    auto find = [&](const char* name) -> const WgslResource* {
        for (const WgslResource& r : m.resources)
            if (r.name == name) return &r;
        return nullptr;
    };
    const WgslResource* push = find("push_0");
    CHECK(push && push->kind == WgslResource::Kind::Push && push->binding == me::webgpu::kPushBinding);
    CHECK(m.code.find("requires") == std::string::npos);
    CHECK(m.code.find("@group(0) @binding(999) var<uniform> push_0") != std::string::npos);
    // RHI binding b -> 2b; the sampler of a combined one -> 2b + 1
    const WgslResource* frame = find("frame_0");
    const WgslResource* tex0 = find("tex0_texture_0");
    const WgslResource* smp0 = find("tex0_sampler_0");
    const WgslResource* tex1 = find("tex1_texture_0");
    const WgslResource* smp1 = find("tex1_sampler_0");
    CHECK(frame && frame->binding == 0 && frame->kind == WgslResource::Kind::UniformBuffer);
    CHECK(tex0 && tex0->binding == 2 && tex0->rhiBinding == 1);
    CHECK(smp0 && smp0->binding == 3 && smp0->rhiBinding == 1 && smp0->combinedSampler);
    CHECK(tex1 && tex1->binding == 4 && tex1->kind == WgslResource::Kind::DepthTexture);
    CHECK(smp1 && smp1->binding == 5 && smp1->kind == WgslResource::Kind::ComparisonSampler);
    const WgslResource* data = find("data_0");
    CHECK(data && data->group == 1 && data->binding == 10 && data->kind == WgslResource::Kind::StorageBuffer);
    const WgslResource* out = find("outImage_0");
    CHECK(out && out->kind == WgslResource::Kind::StorageTexture && out->storageFormat == WGPUTextureFormat_RGBA16Float);
    // the clip-space flip, @interpolate kept on stage outputs only
    CHECK(m.code.find("_meOut.position_0.y = -_meOut.position_0.y") != std::string::npos);
    CHECK(m.code.find("@location(0) @interpolate(flat) id_0") != std::string::npos);
    CHECK(m.code.find("@interpolate(flat) id_1") == std::string::npos);
    CHECK(m.vertex && !m.fragment && !m.compute);
}

// ---- every engine shader into Dawn's compiler

WGPUDevice createDevice(WGPUInstance instance, WGPUAdapter adapter) {
    WGPULimits limits = WGPU_LIMITS_INIT;
    wgpuAdapterGetLimits(adapter, &limits);
    limits.maxImmediateSize = WGPU_LIMIT_U32_UNDEFINED;  // push constants are uniform blocks (WgslFixup.h)
    // D3D: shaders through FXC (d3dcompiler_47.dll, part of Windows), not DXC (not installed on players' computers)
    static const char* disabled[] = {"use_dxc"};
    WGPUDawnTogglesDescriptor toggles = WGPU_DAWN_TOGGLES_DESCRIPTOR_INIT;
    toggles.disabledToggleCount = 1;
    toggles.disabledToggles = disabled;
    WGPUDeviceDescriptor dd = WGPU_DEVICE_DESCRIPTOR_INIT;
    dd.nextInChain = &toggles.chain;
    dd.requiredLimits = &limits;
    WGPUFeatureName features[] = {WGPUFeatureName_Float32Filterable};
    if (wgpuAdapterHasFeature(adapter, features[0])) {
        dd.requiredFeatureCount = 1;
        dd.requiredFeatures = features;
    }
    WGPUDevice device = nullptr;
    WGPURequestDeviceCallbackInfo cb = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_WaitAnyOnly;
    cb.callback = [](WGPURequestDeviceStatus status, WGPUDevice d, WGPUStringView message, void* u, void*) {
        if (status == WGPURequestDeviceStatus_Success) *static_cast<WGPUDevice*>(u) = d;
        else std::printf("  device: %s\n", text(message).c_str());
    };
    cb.userdata1 = &device;
    waitFor(instance, wgpuAdapterRequestDevice(adapter, &dd, cb));
    return device;
}

void testShaderDirectory(WGPUInstance instance, const std::string& dir) {
    std::printf("WGSL in %s through Dawn\n", dir.c_str());
    WGPUAdapter adapter = requestAdapter(instance, WGPUBackendType_D3D12, false);
    CHECK(adapter != nullptr);
    if (!adapter) return;
    WGPUDevice device = createDevice(instance, adapter);
    CHECK(device != nullptr);
    if (!device) return;
    int modules = 0, failed = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (entry.path().extension() != ".wgsl") continue;
        std::ifstream in(entry.path(), std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        me::webgpu::WgslModule m;
        std::string error;
        const std::string name = entry.path().filename().string();
        if (!me::webgpu::fixupWgsl(ss.str(), m, &error)) {
            std::printf("  %s: %s\n", name.c_str(), error.c_str());
            ++failed;
            continue;
        }
        ++modules;
        WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
        wgsl.code = {m.code.data(), m.code.size()};
        WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
        md.nextInChain = &wgsl.chain;
        WGPUShaderModule module = wgpuDeviceCreateShaderModule(device, &md);
        struct Result {
            std::string name;
            bool error = false;
        } result{name};
        WGPUCompilationInfoCallbackInfo cb = WGPU_COMPILATION_INFO_CALLBACK_INFO_INIT;
        cb.mode = WGPUCallbackMode_WaitAnyOnly;
        cb.callback = [](WGPUCompilationInfoRequestStatus, WGPUCompilationInfo const* info, void* u, void*) {
            auto* r = static_cast<Result*>(u);
            for (size_t i = 0; info && i < info->messageCount; ++i)
                if (info->messages[i].type == WGPUCompilationMessageType_Error) {
                    if (!r->error) std::printf("  %s:%llu: %s\n", r->name.c_str(), static_cast<unsigned long long>(info->messages[i].lineNum),
                                               text(info->messages[i].message).c_str());
                    r->error = true;
                }
        };
        cb.userdata1 = &result;
        waitFor(instance, wgpuShaderModuleGetCompilationInfo(module, cb));
        if (result.error) ++failed;
        wgpuShaderModuleRelease(module);
    }
    std::printf("  %d modules, %d failed\n", modules, failed);
    CHECK(modules > 0);
    CHECK(failed == 0);
    wgpuDeviceRelease(device);
    wgpuAdapterRelease(adapter);
}

// The fallback chain of AppWindow (docs/design/rhi.md §7) on a computer without Vulkan, simulated by
// pointing SDL at a Vulkan library that does not exist (SDL_HINT_VULKAN_LIBRARY): SDL then cannot make a
// Vulkan window, which is what happens without vulkan-1.dll. A real window opens for a moment.
bool openWindow(me::render::AppWindow& app, me::render::ContextSettings context, std::string* error) {
    me::render::AppWindowSettings settings;
    settings.title = "webgpu_tests";
    settings.width = 320;
    settings.height = 200;
    settings.context = context;
    settings.errorDialogs = false;
    settings.shaderDirectory = ME_SHADER_DIR;
    return app.init(settings, error);
}

// SDL_Quit (each AppWindow shutdown) clears hints, so every window that should find no Vulkan sets it again.
void noVulkan() { SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, "me-no-vulkan-here.dll"); }

void testFallback() {
    std::printf("fallback chain\n");
    me::render::registerWebGpuBackend();
    using me::rhi::Backend;
    using me::rhi::BackendChoice;
    {  // with Vulkan: Auto draws with Vulkan, without a fallback reason
        me::render::AppWindow app;
        std::string error;
        const bool ok = openWindow(app, {}, &error);
        CHECK(ok);
        if (ok) {
            CHECK(app.device().caps().backend == Backend::Vulkan);
            CHECK(me::graphicsInfo().backendReason.find("fallback") == std::string::npos);
            CHECK(me::graphicsInfo().webgpuAvailable);
            std::printf("  auto: %s, %s\n", app.device().caps().apiVersion.c_str(), me::graphicsInfo().backendReason.c_str());
        } else {
            std::printf("  auto: %s\n", error.c_str());
        }
    }
    {  // without Vulkan: Auto goes on to WebGPU (D3D12 first) and says why
        noVulkan();
        me::render::AppWindow app;
        std::string error;
        const bool ok = openWindow(app, {}, &error);
        CHECK(ok);
        if (ok) {
            const me::rhi::Caps& caps = app.device().caps();
            CHECK(caps.backend == Backend::WebGPU);
            CHECK(caps.tier == me::rhi::Tier::Compat);
            CHECK(caps.apiVersion.find("D3D12") != std::string::npos);
            const std::string& reason = me::graphicsInfo().backendReason;
            CHECK(reason.find("fallback") != std::string::npos && reason.find("Vulkan") != std::string::npos);
            std::printf("  no Vulkan, auto: %s on %s (%s)\n", caps.apiVersion.c_str(), caps.adapterName.c_str(), reason.c_str());
            // one frame through the chosen backend
            app.beginUi();
            app.endFrame({});
        } else {
            std::printf("  no Vulkan, auto: %s\n", error.c_str());
        }
    }
    {  // --rhi=vulkan is strict: it fails and says why, WebGPU is not tried
        noVulkan();
        me::render::AppWindow app;
        me::render::ContextSettings context;
        std::string flagError;
        CHECK(me::render::parseGraphicsFlag("--rhi=vulkan", context, &flagError) && flagError.empty());
        CHECK(!context.backendFallback);
        std::string error;
        CHECK(!openWindow(app, context, &error));
        CHECK(error.find("Vulkan:") != std::string::npos);
        CHECK(error.find("WebGPU:") == std::string::npos);
        CHECK(error.find("Vulkan 1.1") != std::string::npos);  // what the game needs
    }
    {  // --tier=full without Vulkan: WebGPU cannot give Full, so nothing runs, and the message says both
        noVulkan();
        me::render::AppWindow app;
        me::render::ContextSettings context;
        context.tier = me::rhi::TierChoice::Full;
        std::string error;
        CHECK(!openWindow(app, context, &error));
        CHECK(error.find("Vulkan:") != std::string::npos && error.find("WebGPU:") != std::string::npos);
    }
    {  // WebGPU first (a setting, so with the fallback): WebGPU, nothing failed before it
        noVulkan();
        me::render::AppWindow app;
        me::render::ContextSettings context;
        context.backend = BackendChoice::WebGPU;
        context.choiceSource = "test";
        std::string error;
        const bool ok = openWindow(app, context, &error);
        CHECK(ok);
        if (ok) {
            CHECK(app.device().caps().backend == Backend::WebGPU);
            CHECK(me::graphicsInfo().backendReason == "test");
        }
    }
    {  // a WebGPU adapter by name: D3D11
        me::render::AppWindow app;
        me::render::ContextSettings context;
        std::string flagError;
        CHECK(me::render::parseGraphicsFlag("--rhi=webgpu-d3d11", context, &flagError) && flagError.empty());
        CHECK(context.webgpuAdapter == "d3d11" && !context.backendFallback);
        std::string error;
        const bool ok = openWindow(app, context, &error);
        CHECK(ok);
        if (ok) CHECK(app.device().caps().apiVersion.find("D3D11") != std::string::npos);
    }
    {  // flags
        me::render::ContextSettings context;
        std::string flagError;
        CHECK(me::render::parseGraphicsFlag("--rhi=metal", context, &flagError) && !flagError.empty());
        CHECK(context.backend == BackendChoice::Auto && context.backendFallback);
        CHECK(!me::render::parseGraphicsFlag("--connect", context, &flagError));
    }
}

}  // namespace

int main(int argc, char** argv) {
    bool adaptersOnly = false;
    bool noWindow = false;  // --no-window: skip the tests that open a window (the fallback chain)
    std::vector<std::string> dirs = {ME_SHADER_DIR};
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--adapters") == 0) adaptersOnly = true;
        else if (std::strcmp(argv[i], "--no-window") == 0) noWindow = true;
        else if (std::strcmp(argv[i], "--wgsl") == 0 && i + 1 < argc) dirs.push_back(argv[++i]);
    }
    WGPUInstance instance = createInstance();
    CHECK(instance != nullptr);
    if (instance) {
        testAdapters(instance);
        if (!adaptersOnly) {
            testFixups();
            if (!noWindow) testFallback();
            for (const std::string& dir : dirs) testShaderDirectory(instance, dir);
        }
        wgpuInstanceRelease(instance);
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
