#include "me/water/WaterComponents.h"

#include "me/world/ComponentRegistry.h"

namespace me {

void registerWaterComponents(ComponentRegistry& registry) {
    // Waves and looks go to every client: the server floats things on the waves they draw.
    registry.add<WaterSurface>(kWaterSurfaceName, {
                                                      ME_FIELD(WaterSurface, type, UInt, Reliable),
                                                      ME_FIELD(WaterSurface, size, Vec3, Reliable),
                                                      ME_FIELD(WaterSurface, windSpeed, Float, Reliable),
                                                      ME_FIELD(WaterSurface, windDirection, Float, Reliable),
                                                      ME_FIELD(WaterSurface, amplitude, Float, Reliable),
                                                      ME_FIELD(WaterSurface, choppiness, Float, Reliable),
                                                      ME_FIELD(WaterSurface, currentSpeed, Float, Reliable),
                                                      ME_FIELD(WaterSurface, seed, UInt, Reliable),
                                                      ME_FIELD(WaterSurface, scatteringColor, UInt, Reliable),
                                                      ME_FIELD(WaterSurface, absorptionDistance, Float, Reliable),
                                                      ME_FIELD(WaterSurface, smoothness, Float, Reliable),
                                                      ME_FIELD(WaterSurface, refraction, Float, Reliable),
                                                      ME_FIELD(WaterSurface, foam, Float, Reliable),
                                                      ME_FIELD(WaterSurface, shoreFoam, Float, Reliable),
                                                      ME_FIELD(WaterSurface, caustics, Float, Reliable),
                                                  });
    registry.add<Buoyancy>(kBuoyancyName, {
                                              ME_FIELD(Buoyancy, volume, Float, None),
                                              ME_FIELD(Buoyancy, height, Float, None),
                                              ME_FIELD(Buoyancy, offset, Vec3, None),
                                              ME_FIELD(Buoyancy, drag, Float, None),
                                          });
    registry.setAlwaysRelevant(kWaterSurfaceName);  // an ocean is seen from everywhere
    registry.setServerStatic(kWaterSurfaceName);    // a Static ocean: the server still floats things on it
    // where the editor lists them (Add Component, the Component menu); editor metadata only
    registry.setCategory(kWaterSurfaceName, "Water");
    registry.setCategory(kBuoyancyName, "Water");
}

}  // namespace me
