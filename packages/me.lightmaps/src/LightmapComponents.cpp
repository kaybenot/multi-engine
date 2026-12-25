#include "me/lightmaps/LightmapComponents.h"

#include "me/world/ComponentRegistry.h"

namespace me {

void registerLightmapComponents(ComponentRegistry& registry) {
    registry.add<Lightmaps>(kLightmapsName, {
                                                ME_FIELD_ASSET(Lightmaps, data, Reliable, 0),
                                                ME_FIELD_ASSET(Lightmaps, next, Reliable, 0),
                                                ME_FIELD(Lightmaps, blend, Float, Reliable),
                                                ME_FIELD(Lightmaps, strength, Float, Reliable),
                                                ME_FIELD(Lightmaps, memoryMB, Float, Reliable),
                                                ME_FIELD(Lightmaps, fade, Float, Reliable),
                                            });
    registry.setAlwaysRelevant(kLightmapsName);
    registry.setCategory(kLightmapsName, "Rendering");
}

}  // namespace me
