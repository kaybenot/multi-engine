// Runtime object of package me.upscaling.dlss: while it exists, DLSS can be chosen as the upscaler and as the frame
// generator. Streamline stands between the program and Vulkan, so it starts before the window does, when the library is
// loaded early enough (docs/design/upscaling.md).
#include "DlssFrameGenerator.h"
#include "DlssUpscaler.h"
#include "me/packages/Package.h"
#include "me/render/VulkanAddon.h"

namespace me {
namespace render::dlss {
namespace {

DlssUpscaler& upscaler() {
    static DlssUpscaler one;
    return one;
}
DlssFrameGenerator& generator() {
    static DlssFrameGenerator one;
    return one;
}

class DlssAddon final : public VulkanAddon {
public:
    DlssAddon() { registerVulkanAddon(this); }
    ~DlssAddon() override { unregisterVulkanAddon(this); }
    const char* id() const override { return kPackage; }
    // (Streamline adds the extensions, features and queues it needs in the Vulkan functions it hooks)
    std::string vulkanLibrary() override { return Streamline::instance().start(); }
    void requestDevice(VulkanDeviceRequest& request) override {
        if (!Streamline::instance().running()) return;
        // what Streamline uses but does not ask for itself: VK_NV_low_latency2, which it adds, needs the first
        request.enable(VK_KHR_PRESENT_ID_EXTENSION_NAME);
        for (auto* s = static_cast<VkBaseOutStructure*>(request.features->pNext); s; s = s->pNext)
            if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES) reinterpret_cast<VkPhysicalDeviceVulkan13Features*>(s)->privateData = VK_TRUE;
    }
    void deviceCreated(VulkanContext& context) override {
        Streamline::instance().deviceCreated(context);
        generator().deviceCreated(context);
    }
    void deviceDestroyed(VulkanContext&) override {
        upscaler().forgetDevice();
        generator().forgetDevice();
        Streamline::instance().stop();
    }
};
DlssAddon g_addon;

}  // namespace
}  // namespace render::dlss

namespace {

class DlssPackage final : public Package {
public:
    DlssPackage() {
        render::Upscalers::instance().add(&render::dlss::upscaler());
        render::FrameGeneration::instance().add(&render::dlss::generator());
    }
    ~DlssPackage() override {
        render::Upscalers::instance().remove(&render::dlss::upscaler());
        render::FrameGeneration::instance().remove(&render::dlss::generator());
    }
};

}  // namespace

std::unique_ptr<Package> createDlssPackage() { return std::make_unique<DlssPackage>(); }

}  // namespace me
