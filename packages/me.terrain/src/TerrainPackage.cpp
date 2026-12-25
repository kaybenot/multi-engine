// Runtime object of package me.terrain: the Terrain and TerrainVolume components. Terrains need
// no systems (only a TerrainWorld and changed ground have one): the renderer draws them, physics makes their colliders, queries read the store.
#include "TerrainBake.h"
#include "me/packages/Package.h"
#include "me/runtime/ProjectSettings.h"
#include "me/terrain/TerrainChanges.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainStore.h"
#include "me/terrain/TerrainWorldSystem.h"
#ifdef ME_TERRAIN_RENDERING
#include "../render/TerrainRendering.h"
#endif

namespace me {
namespace {

class TerrainPackage final : public Package, public WorldHooks {
public:
    TerrainPackage() {
        TerrainStore::registerLoaders();
        addBakeGeometrySource(&terrainBakeGeometry);
#ifdef ME_TERRAIN_RENDERING
        render::registerTerrainRendering();  // the renderer draws terrains while the package is on
#endif
    }
    ~TerrainPackage() override {
#ifdef ME_TERRAIN_RENDERING
        render::unregisterTerrainRendering();
#endif
        removeBakeGeometrySource(&terrainBakeGeometry);
        TerrainStore::unregisterLoaders();
    }
    void configure(const ProjectSettings& settings) override { TerrainStore::instance().configure(settings.get<TerrainSettings>()); }
    void registerComponents(ComponentRegistry& registry) override { registerTerrainComponents(registry); }
    void onServerWorldCreated(WorldHost& host) override { addSystems(host); }
    void onClientWorldCreated(WorldHost& host) override { addSystems(host); }

private:
    static void addSystems(WorldHost& host) {
        host.addHostSystem(std::make_unique<TerrainWorldSystem>(host));
        host.addHostSystem(std::make_unique<TerrainChanges>(host));  // (after it: what it made has its changes in the same tick)
    }
};

}  // namespace

std::unique_ptr<Package> createTerrainPackage() { return std::make_unique<TerrainPackage>(); }

}  // namespace me
