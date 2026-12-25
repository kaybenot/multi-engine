// Runtime object of package me.lightprobes: the components, and in builds with graphics the volumes given to the renderer.
#include "me/lightprobes/LightProbeComponents.h"
#include "me/packages/Package.h"
#ifdef ME_LIGHTPROBES_RENDERING
#include "../render/LightProbeRendering.h"
#endif

namespace me {
namespace {

class LightProbePackage final : public Package {
public:
#ifdef ME_LIGHTPROBES_RENDERING
    LightProbePackage() { render::registerLightProbeRendering(); }
    ~LightProbePackage() override { render::unregisterLightProbeRendering(); }
#endif
    void registerComponents(ComponentRegistry& registry) override { registerLightProbeComponents(registry); }
};

}  // namespace

std::unique_ptr<Package> createLightProbePackage() { return std::make_unique<LightProbePackage>(); }

}  // namespace me
