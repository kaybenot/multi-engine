// Runtime object of package me.upscaling.xess: while it exists, XeSS can be chosen as the upscaler and as the frame generator. What it needs of the
// Vulkan device is asked for when the library loads: the device is made before the packages of an editor's project are
// (docs/design/upscaling.md).
#include "XessFrameGenerator.h"
#include "XessUpscaler.h"
#include "me/core/Log.h"
#include "me/packages/Package.h"
#include "me/render/VulkanAddon.h"

namespace me {
namespace render::xess {
namespace {

XessUpscaler& upscaler() {
    static XessUpscaler one;
    return one;
}

XessFrameGenerator& frameGenerator() {
    static XessFrameGenerator one;
    return one;
}

class XessAddon final : public VulkanAddon {
public:
    XessAddon() { registerVulkanAddon(this); }
    ~XessAddon() override { unregisterVulkanAddon(this); }
    const char* id() const override { return kPackage; }
    void instanceExtensions(std::vector<std::string>& out) override {
        const Library& lib = library();
        uint32_t count = 0, version = 0;
        const char* const* names = nullptr;
        if (!lib || lib.xessVKGetRequiredInstanceExtensions(&count, &names, &version) < 0) return;
        out.insert(out.end(), names, names + count);
    }
    void requestDevice(VulkanDeviceRequest& request) override {
        XessFrameGenerator::requestDevice(request);
        const Library& lib = library();
        uint32_t count = 0;
        const char* const* names = nullptr;
        if (!lib || lib.xessVKGetRequiredDeviceExtensions(request.instance, request.gpu, &count, &names) < 0) return;
        for (uint32_t i = 0; i < count; ++i)
            if (!request.enable(names[i])) return;
        void* features = request.features;
        if (const xess_result_t r = lib.xessVKGetRequiredDeviceFeatures(request.instance, request.gpu, &features); r < 0)
            logInfo("XeSS: {}", resultText(r));
    }
    void deviceDestroyed(VulkanContext&) override {
        upscaler().forgetDevice();
        frameGenerator().forgetDevice();
    }
};
XessAddon g_addon;

}  // namespace
}  // namespace render::xess

namespace {

class XessPackage final : public Package {
public:
    XessPackage() {
        render::Upscalers::instance().add(&render::xess::upscaler());
        render::FrameGeneration::instance().add(&render::xess::frameGenerator());
    }
    ~XessPackage() override {
        render::FrameGeneration::instance().remove(&render::xess::frameGenerator());
        render::Upscalers::instance().remove(&render::xess::upscaler());
    }
};

}  // namespace

std::unique_ptr<Package> createXessPackage() { return std::make_unique<XessPackage>(); }

}  // namespace me
