// Runtime object of package me.terrain: the Terrain and TerrainVolume components. Terrains need
// no systems (only a TerrainWorld has one, which makes them): the renderer draws them, physics makes their colliders, queries read the store.
#include "me/packages/Package.h"
#include "me/runtime/ProjectSettings.h"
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
#ifdef ME_TERRAIN_RENDERING
        render::registerTerrainRendering();  // the renderer draws terrains while the package is on
#endif
    }
    ~TerrainPackage() override {
#ifdef ME_TERRAIN_RENDERING
        render::unregisterTerrainRendering();
#endif
        TerrainStore::unregisterLoaders();
    }
    void configure(const ProjectSettings& settings) override { TerrainStore::instance().configure(settings.get<TerrainSettings>()); }
    void registerComponents(ComponentRegistry& registry) override { registerTerrainComponents(registry); }
    void onServerWorldCreated(WorldHost& host) override { host.addHostSystem(std::make_unique<TerrainWorldSystem>(host)); }
    void onClientWorldCreated(WorldHost& host) override { host.addHostSystem(std::make_unique<TerrainWorldSystem>(host)); }
};

}  // namespace

std::unique_ptr<Package> createTerrainPackage() { return std::make_unique<TerrainPackage>(); }

}  // namespace me
