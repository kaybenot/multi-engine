// Runtime object of package me.upscaling.fsr: while it exists, FSR can be chosen as the upscaler and as the frame generator.
// What FSR needs of the Vulkan device is asked for when the library loads: the device is made before the packages of an
// editor's project are (docs/design/upscaling.md).
#include "FsrFrameGenerator.h"
#include "FsrUpscaler.h"
#include "me/packages/Package.h"
#include "me/render/VulkanAddon.h"

namespace me {
namespace render::fsr {
namespace {

FsrUpscaler& upscaler() {
    static FsrUpscaler one;
    return one;
}
FsrFrameGenerator& generator() {
    static FsrFrameGenerator one;
    return one;
}

class FsrAddon final : public VulkanAddon {
public:
    FsrAddon() { registerVulkanAddon(this); }
    ~FsrAddon() override { unregisterVulkanAddon(this); }
    const char* id() const override { return kPackage; }
    void requestDevice(VulkanDeviceRequest& request) override {
        if (!installed()) return;
        request.extraQueues = true;  // the frame generation's own presenting
        FsrFrameGenerator::requestDevice(request);
        // its shaders use derivatives in compute
        if (request.enable(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME)) {
            derivatives_ = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR};
            VkPhysicalDeviceFeatures2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &derivatives_};
            if (const auto features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(vulkanInstanceProcAddr()(request.instance, "vkGetPhysicalDeviceFeatures2")))
                features(request.gpu, &all);
            derivatives_.pNext = request.features->pNext;
            request.features->pNext = &derivatives_;
        }
        if (request.vendorId != 0x1002) return;
        request.enable(VK_AMD_BUFFER_MARKER_EXTENSION_NAME);
        if (request.enable(VK_AMD_DEVICE_COHERENT_MEMORY_EXTENSION_NAME)) {
            coherent_ = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COHERENT_MEMORY_FEATURES_AMD};
            coherent_.deviceCoherentMemory = VK_TRUE;
            coherent_.pNext = request.features->pNext;
            request.features->pNext = &coherent_;
        }
    }
    void deviceDestroyed(VulkanContext&) override {
        upscaler().forgetDevice();
        generator().forgetDevice();
    }

private:
    VkPhysicalDeviceCoherentMemoryFeaturesAMD coherent_{};
    VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR derivatives_{};
};
FsrAddon g_addon;

}  // namespace
}  // namespace render::fsr

namespace {

class FsrPackage final : public Package {
public:
    FsrPackage() {
        render::Upscalers::instance().add(&render::fsr::upscaler());
        render::FrameGeneration::instance().add(&render::fsr::generator());
    }
    ~FsrPackage() override {
        render::Upscalers::instance().remove(&render::fsr::upscaler());
        render::FrameGeneration::instance().remove(&render::fsr::generator());
    }
};

}  // namespace

std::unique_ptr<Package> createFsrPackage() { return std::make_unique<FsrPackage>(); }

}  // namespace me
