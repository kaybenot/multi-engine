// Runtime object of package me.vegetation: the Vegetation component, and the end of what a game placed in a world. Plants
// need no systems: the renderer and physics ask the store for those near them.
#include "me/packages/Package.h"
#include "me/runtime/ProjectSettings.h"
#include "me/runtime/WorldHost.h"
#include "me/terrain/TerrainWorldSystem.h"
#include "me/vegetation/PlacedPlants.h"
#include "me/vegetation/VegetationComponents.h"
#include "me/vegetation/VegetationStore.h"
#include "VegetationBake.h"
#include "VegetationColliders.h"
#ifdef ME_VEGETATION_RENDERING
#include "../render/VegetationRendering.h"
#endif

namespace me {
namespace {

class VegetationPackage final : public Package, public WorldHooks {
public:
    VegetationPackage() {
        VegetationStore::registerLoaders();
        registerVegetationColliders();  // package me.physics makes bodies of them
        addBakeGeometrySource(&vegetationBakeGeometry);
        addTerrainWorldPart(kVegetationName);  // generated terrains are covered like the entity they come from
#ifdef ME_VEGETATION_RENDERING
        render::registerVegetationRendering();  // the renderer draws plants while the package is on
#endif
    }
    ~VegetationPackage() override {
#ifdef ME_VEGETATION_RENDERING
        render::unregisterVegetationRendering();
#endif
        removeBakeGeometrySource(&vegetationBakeGeometry);
        removeTerrainWorldPart(kVegetationName);
        unregisterVegetationColliders();
        VegetationStore::unregisterLoaders();
    }
    void configure(const ProjectSettings& settings) override { VegetationStore::instance().configure(settings.get<VegetationSettings>()); }
    void onServerWorldDestroyed(WorldHost& host) override { PlacedPlants::instance().forget(host.hostWorld()); }
    void onClientWorldDestroyed(WorldHost& host) override { PlacedPlants::instance().forget(host.hostWorld()); }
    void registerComponents(ComponentRegistry& registry) override { registerVegetationComponents(registry); }
};

}  // namespace

std::unique_ptr<Package> createVegetationPackage() { return std::make_unique<VegetationPackage>(); }

}  // namespace me
