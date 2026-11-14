// Runtime object of package me.terrain: the Terrain and TerrainVolume components. Terrains need
// no systems: the renderer draws them, physics makes their colliders, queries read the store.
#include "me/packages/Package.h"
#include "me/terrain/TerrainComponents.h"
#ifdef ME_TERRAIN_RENDERING
#include "../render/TerrainRendering.h"
#endif

namespace me {
namespace {

class TerrainPackage final : public Package {
public:
#ifdef ME_TERRAIN_RENDERING
    TerrainPackage() { render::registerTerrainRendering(); }  // the renderer draws terrains while the package is on
    ~TerrainPackage() override { render::unregisterTerrainRendering(); }
#endif
    void registerComponents(ComponentRegistry& registry) override { registerTerrainComponents(registry); }
};

}  // namespace

std::unique_ptr<Package> createTerrainPackage() { return std::make_unique<TerrainPackage>(); }

}  // namespace me
