#include "me/vegetation/VegetationComponents.h"

#include "me/assets/AssetDatabase.h"
#include "me/world/ComponentRegistry.h"

namespace me {

void registerVegetationComponents(ComponentRegistry& registry) {
    // Like the terrain it stands on: every client draws it, the server keeps it (collision, queries).
    registry.add<Vegetation>(kVegetationName, {
                                                  ME_FIELD_ASSET(Vegetation, set, Reliable, ME_ASSET_TYPE(Vegetation)),
                                                  ME_FIELD_ASSET(Vegetation, map, Reliable, ME_ASSET_TYPE(VegetationMap)),
                                                  ME_FIELD(Vegetation, seed, UInt, Reliable),
                                                  ME_FIELD(Vegetation, amount, Float, Reliable),
                                                  ME_FIELD(Vegetation, distance, Float, Reliable),
                                                  ME_FIELD(Vegetation, collision, UInt, Reliable),
                                              });
    registry.setAlwaysRelevant(kVegetationName);
    registry.setServerStatic(kVegetationName);
    registry.setCategory(kVegetationName, "Terrain");
}

}  // namespace me
