#include "Streamline.h"

#include <cstring>
#include <format>
#include <type_traits>

#ifdef _WIN32
#include <windows.h>
#endif

#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/packages/Package.h"
#include "me/packages/VendorFiles.h"

namespace me::render::dlss {
namespace {

[[maybe_unused]] void message(sl::LogType type, const char* text) {
    std::string line = text ? text : "";
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    if (type == sl::LogType::eError) logError("Streamline: {}", line);
    else if (type == sl::LogType::eWarn) logWarn("Streamline: {}", line);
}

#ifdef _WIN32
std::string programName() {
    wchar_t path[1024] = {};
    GetModuleFileNameW(nullptr, path, 1023);
    return std::filesystem::path(path).stem().string();
}

// NVIDIA asks for an id of the game (a GUID): made from the program's name, so every game has its own that stays.
std::string projectId() {
    const std::string name = programName();
    const uint64_t a = fnv1a64("Multi Engine DLSS " + name), b = fnv1a64(name + " DLSS Multi Engine");
    return std::format("{:08x}-{:04x}-4{:03x}-a{:03x}-{:012x}", uint32_t(a >> 32), uint32_t(a >> 16) & 0xffff, uint32_t(a) & 0xfff, uint32_t(b >> 48) & 0xfff,
                       b & 0xffffffffffffull);
}
#endif

}  // namespace

const std::vector<std::string>& files() {
    static const std::vector<std::string> list = {"sl.interposer.dll", "sl.common.dll", "sl.dlss.dll",       "sl.dlss_g.dll",   "sl.reflex.dll",
                                                  "sl.pcl.dll",        "nvngx_dlss.dll", "nvngx_dlssg.dll", "NvLowLatencyVk.dll"};
    return list;
}

Streamline& Streamline::instance() {
    static Streamline one;
    return one;
}

std::string Streamline::start() {
#ifdef _WIN32
    const std::filesystem::path folder = findVendorFiles(kPackage, kSdkVersion, files());
    if (folder.empty()) {
        why_ = "NVIDIA's DLSS files are not installed";
        return {};
    }
    const std::filesystem::path library = folder / files().front();
    if (running_) return library.string();
    // only with NVIDIA's driver: on other cards Vulkan stays as it is
    std::string error;
    if (!native::open("nvapi64.dll", &error)) {
        why_ = "DLSS needs an NVIDIA GeForce RTX graphics card";
        return {};
    }
    void* dll = native::open(library, &error);
    if (!dll) {
        why_ = "NVIDIA's DLSS library could not be loaded: " + error;
        logWarn("{}", why_);
        return {};
    }
    bool all = true;
    const auto load = [&](auto*& f, const char* name) {
        f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(native::symbol(dll, name));
        all = all && f;
    };
    load(slInit, "slInit");
    load(slShutdown, "slShutdown");
    load(slIsFeatureSupported, "slIsFeatureSupported");
    load(slSetFeatureLoaded, "slSetFeatureLoaded");
    load(slEvaluateFeature, "slEvaluateFeature");
    load(slFreeResources, "slFreeResources");
    load(slSetTagForFrame, "slSetTagForFrame");
    load(slSetConstants, "slSetConstants");
    load(slGetFeatureFunction, "slGetFeatureFunction");
    load(slGetNewFrameToken, "slGetNewFrameToken");
    if (!all) {
        why_ = "NVIDIA's DLSS library is another version";
        logWarn("{}", why_);
        return {};
    }
    const std::wstring plugins = folder.wstring();
    const wchar_t* paths[] = {plugins.c_str()};
    const sl::Feature features[] = {sl::kFeatureDLSS, sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};
    const std::string id = projectId();
    sl::Preferences preferences;
    preferences.pathsToPlugins = paths;
    preferences.numPathsToPlugins = 1;
    preferences.logMessageCallback = &message;
    // (no eAllowOTA: a game runs the versions it was tested with, and nothing is downloaded behind the player's back)
    preferences.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseFrameBasedResourceTagging;
    preferences.featuresToLoad = features;
    preferences.numFeaturesToLoad = static_cast<uint32_t>(std::size(features));
    preferences.engine = sl::EngineType::eCustom;
    preferences.engineVersion = "1.0";
    preferences.projectId = id.c_str();
    preferences.renderAPI = sl::RenderAPI::eVulkan;
    if (const sl::Result r = slInit(preferences, sl::kSDKVersion); r != sl::Result::eOk) {
        why_ = std::string("DLSS could not start: ") + resultText(r);
        logWarn("{}", why_);
        return {};
    }
    running_ = true;
    why_.clear();
    return library.string();
#else
    why_ = "DLSS runs on Windows only";
    return {};
#endif
}

void Streamline::deviceCreated(VulkanContext& context) {
    if (!running_) return;
    logInfo("NVIDIA Streamline {} on {}", kSdkVersion, context.gpuName());
}

void Streamline::stop() {
    if (!running_) return;
    slShutdown();
    running_ = false;
    why_ = "DLSS works after the next start";
}

bool Streamline::supported(VulkanContext& context, sl::Feature feature, std::string* reason) {
    if (!running_) {
        if (reason) {
            const bool installed = !findVendorFiles(kPackage, kSdkVersion, files()).empty();
            *reason = installed && why_ == "NVIDIA's DLSS files are not installed" ? "DLSS works after the next start" : why_;
        }
        return false;
    }
    sl::AdapterInfo adapter;
    adapter.vkPhysicalDevice = context.physicalDevice();
    const sl::Result r = slIsFeatureSupported(feature, adapter);
    if (r != sl::Result::eOk && reason) {
        const bool fg = feature == sl::kFeatureDLSS_G;
        *reason = r == sl::Result::eErrorNoSupportedAdapterFound || r == sl::Result::eErrorAdapterNotSupported
                      ? (fg ? "DLSS Frame Generation needs a GeForce RTX 40 series card or newer" : "DLSS needs an NVIDIA GeForce RTX graphics card")
                      : resultText(r);
    }
    return r == sl::Result::eOk;
}

sl::FrameToken* Streamline::token(uint64_t frame) {
    if (!running_) return nullptr;
    sl::FrameToken* t = nullptr;
    const uint32_t index = static_cast<uint32_t>(frame);
    return slGetNewFrameToken(t, &index) == sl::Result::eOk ? t : nullptr;
}

void Streamline::setConstants(const TemporalFrame& f, const sl::ViewportHandle& viewport) {
    sl::FrameToken* t = token(f.frame);
    if (!t) return;
    sl::Constants c;
    c.cameraViewToClip = matrix(f.projection);
    c.clipToCameraView = matrix(inverse(f.projection));
    const Mat4 toPrevious = f.previousViewProjection * inverse(f.projection * f.worldToView);
    c.clipToPrevClip = matrix(toPrevious);
    c.prevClipToClip = matrix(inverse(toPrevious));
    c.jitterOffset = {f.jitterX, f.jitterY};
    c.mvecScale = {-1.0f, -1.0f};  // ours: now - before in uv; theirs: the way back
    c.cameraPinholeOffset = {0.0f, 0.0f};
    c.cameraPos = {f.cameraPosition.x, f.cameraPosition.y, f.cameraPosition.z};
    c.cameraUp = {f.cameraUp.x, f.cameraUp.y, f.cameraUp.z};
    c.cameraRight = {f.cameraRight.x, f.cameraRight.y, f.cameraRight.z};
    c.cameraFwd = {f.cameraForward.x, f.cameraForward.y, f.cameraForward.z};
    c.cameraNear = f.nearClip;
    c.cameraFar = f.farClip;
    c.cameraFOV = f.verticalFov;
    c.cameraAspectRatio = f.aspect;
    c.depthInverted = sl::eTrue;
    c.cameraMotionIncluded = sl::eTrue;
    c.motionVectors3D = sl::eFalse;
    c.reset = f.reset ? sl::eTrue : sl::eFalse;
    report("the camera", slSetConstants(c, *t, viewport));
}

sl::Resource resource(const VulkanContext& context, const FrameImage& image, VkImageLayout layout) {
    const rhi::TextureDesc& d = context.textureDesc(image.texture);
    sl::Resource r(sl::ResourceType::eTex2d, reinterpret_cast<void*>(context.nativeImage(image.texture)), nullptr,
                   reinterpret_cast<void*>(context.nativeView(image.view)), static_cast<uint32_t>(layout));
    r.width = d.width;
    r.height = d.height;
    r.nativeFormat = static_cast<uint32_t>(d.format);
    r.mipLevels = d.mips;
    r.arrayLayers = d.layers;
    r.flags = 0;
    r.usage = VK_IMAGE_USAGE_SAMPLED_BIT | (layout == VK_IMAGE_LAYOUT_GENERAL ? VK_IMAGE_USAGE_STORAGE_BIT : 0);
    return r;
}

sl::float4x4 matrix(const Mat4& m) {
    sl::float4x4 out;
    // a column of ours is a row of theirs: the transposed matrix, the same bytes
    static_assert(sizeof(out) == sizeof(m));
    std::memcpy(static_cast<void*>(&out), &m, sizeof(m));
    return out;
}

void report(const char* what, sl::Result result) {
    static std::string said;
    if (result == sl::Result::eOk) return;
    std::string text = std::string(what) + ": " + resultText(result);
    if (text == said) return;
    logError("DLSS: {}", text);
    said = std::move(text);
}

const char* resultText(sl::Result result) {
    switch (result) {
        case sl::Result::eOk: return "ok";
        case sl::Result::eErrorDriverOutOfDate: return "DLSS needs a newer NVIDIA driver";
        case sl::Result::eErrorOSOutOfDate: return "DLSS needs a newer version of Windows";
        case sl::Result::eErrorOSDisabledHWS: return "turn on hardware-accelerated GPU scheduling in Windows' graphics settings";
        case sl::Result::eErrorNoSupportedAdapterFound:
        case sl::Result::eErrorAdapterNotSupported: return "it does not run on this graphics card";
        case sl::Result::eErrorNoPlugins: return "a file of it is missing";
        case sl::Result::eErrorFeatureMissing:
        case sl::Result::eErrorFeatureNotSupported:
        case sl::Result::eErrorFeatureFailedToLoad: return "the feature could not be loaded";
        case sl::Result::eErrorMissingInputParameter:
        case sl::Result::eErrorInvalidParameter: return "invalid parameter";
        case sl::Result::eErrorVulkanAPI: return "the graphics driver refused";
        case sl::Result::eErrorNGXFailed: return "NVIDIA's library failed";
        default: return "error";
    }
}

}  // namespace me::render::dlss
