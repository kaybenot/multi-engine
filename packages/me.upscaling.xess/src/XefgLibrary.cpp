#include "XefgLibrary.h"

#ifdef _WIN32
#include "XessLibrary.h"
#include "me/core/Log.h"
#include "me/packages/Package.h"
#include "me/packages/VendorFiles.h"

namespace me::render::xess {

const FgLibrary& fgLibrary(std::string* why) {
    static FgLibrary lib;
    static std::string problem;
    static bool tried = false;
    if (!tried) {
        const std::filesystem::path folder = findVendorFiles(kPackage, kSdkVersion, files());
        if (folder.empty()) {
            problem = "Intel's XeSS files are not installed";  // (asked again: they may be downloaded meanwhile)
        } else {
            tried = true;
            void* latency = native::open(folder / "libxell.dll", &problem);  // first: frame generation looks for it
            void* frames = latency ? native::open(folder / "libxess_fg.dll", &problem) : nullptr;
            void* d3d = frames ? native::open("d3d12.dll", &problem) : nullptr;
            void* dxgi = d3d ? native::open("dxgi.dll", &problem) : nullptr;
            if (dxgi) {
                bool all = true;
                const auto load = [&all](void* from, auto& function, const char* name) {
                    function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(native::symbol(from, name));
                    all = all && function;
                };
#define ME_XEFG_LOAD(from, name) load(from, lib.name, #name)
                ME_XEFG_LOAD(frames, xefgSwapChainD3D12CreateContext);
                ME_XEFG_LOAD(frames, xefgSwapChainD3D12InitFromSwapChainDesc);
                ME_XEFG_LOAD(frames, xefgSwapChainD3D12GetSwapChainPtr);
                ME_XEFG_LOAD(frames, xefgSwapChainD3D12TagFrameResource);
                ME_XEFG_LOAD(frames, xefgSwapChainTagFrameConstants);
                ME_XEFG_LOAD(frames, xefgSwapChainGetProperties);
                ME_XEFG_LOAD(frames, xefgSwapChainGetLastPresentStatus);
                ME_XEFG_LOAD(frames, xefgSwapChainSetEnabled);
                ME_XEFG_LOAD(frames, xefgSwapChainSetPresentId);
                ME_XEFG_LOAD(frames, xefgSwapChainSetNumInterpolatedFrames);
                ME_XEFG_LOAD(frames, xefgSwapChainSetLatencyReduction);
                ME_XEFG_LOAD(frames, xefgSwapChainSetLoggingCallback);
                ME_XEFG_LOAD(frames, xefgSwapChainDestroy);
                ME_XEFG_LOAD(latency, xellD3D12CreateContext);
                ME_XEFG_LOAD(latency, xellDestroyContext);
                ME_XEFG_LOAD(latency, xellSetSleepMode);
                ME_XEFG_LOAD(latency, xellSleep);
                ME_XEFG_LOAD(latency, xellAddMarkerData);
#undef ME_XEFG_LOAD
                load(d3d, lib.createDevice, "D3D12CreateDevice");
                load(dxgi, lib.createFactory, "CreateDXGIFactory2");
                lib.loaded = all;
            }
            if (!lib.loaded) {
                problem = "Intel's frame generation library could not be loaded: " + (problem.empty() ? std::string("it is another version") : problem);
                logWarn("{}", problem);
            }
        }
    }
    if (why && !lib) *why = problem;
    return lib;
}

std::string fgResultText(FgResult result) {
    switch (result) {
        case FgResult::Ok: return "ok";
        case FgResult::UnsupportedDevice: return "XeSS Frame Generation does not run on this graphics card";
        case FgResult::UnsupportedDriver: return "XeSS Frame Generation needs a newer graphics driver";
        case FgResult::OutOfMemory: return "out of graphics memory";
        case FgResult::LatencyReduction: return "Xe Low Latency does not run on this computer";
    }
    return "error " + std::to_string(static_cast<int32_t>(result));
}

}  // namespace me::render::xess
#endif
