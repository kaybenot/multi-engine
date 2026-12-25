// Runtime object of package me.lightmaps: the component in every process, the renderer's part where there is one.
#include "me/lightmaps/LightmapComponents.h"
#include "me/packages/Package.h"
#ifdef ME_LIGHTMAPS_RENDERING
#include "../render/LightmapRendering.h"
#endif

namespace me {
namespace {

class LightmapsPackage final : public Package {
public:
#ifdef ME_LIGHTMAPS_RENDERING
    LightmapsPackage() { render::registerLightmapRendering(); }
    ~LightmapsPackage() override { render::unregisterLightmapRendering(); }
#endif
    void registerComponents(ComponentRegistry& registry) override { registerLightmapComponents(registry); }
};

}  // namespace

std::unique_ptr<Package> createLightmapsPackage() { return std::make_unique<LightmapsPackage>(); }

}  // namespace me
