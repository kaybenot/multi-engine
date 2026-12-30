// Runtime object of package me.rendering: the rendering components exist in every process
// (servers keep and replicate them; clients and the editor draw them).
#include "me/packages/Package.h"
#include "me/rendering/BlendShapes.h"
#include "me/rendering/PlacedDecals.h"
#include "me/rendering/QualityOptions.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/RenderingAssets.h"
#include "me/rendering/RenderingSettings.h"
#include "me/runtime/ProjectSettings.h"
#include "me/runtime/WorldHost.h"

namespace me {

namespace {

class RenderingPackage final : public Package, public WorldHooks {
public:
    RenderingPackage() { registerRenderingAssetLoaders(); }
    ~RenderingPackage() override { unregisterRenderingAssetLoaders(); }
    void configure(const ProjectSettings& settings) override {
        const RenderingSettings& rendering = settings.get<RenderingSettings>();
        PlacedDecals::instance().setLimit(rendering.maxPlacedDecals);
        setProjectQuality(rendering.qualityLevels, rendering.defaultQuality);
    }
    void onClientWorldDestroyed(WorldHost& client) override {
        PlacedDecals::instance().forget(&client.hostWorld());
        BlendShapeWeights::instance().forget(&client.hostWorld());
    }
    void registerComponents(ComponentRegistry& registry) override { registerRenderComponents(registry); }
};

}  // namespace

std::unique_ptr<Package> createRenderingPackage() { return std::make_unique<RenderingPackage>(); }

}  // namespace me
