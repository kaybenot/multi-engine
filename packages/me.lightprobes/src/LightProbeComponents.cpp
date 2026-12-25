#include "me/lightprobes/LightProbeComponents.h"

#include "me/world/ComponentRegistry.h"

namespace me {

void registerLightProbeComponents(ComponentRegistry& registry) {
    registry.add<LightProbeVolume>(kLightProbeVolumeName, {
                                                              ME_FIELD(LightProbeVolume, data, Asset, Reliable),
                                                              ME_FIELD(LightProbeVolume, size, Vec3, Reliable),
                                                              ME_FIELD(LightProbeVolume, center, Vec3, Reliable),
                                                              ME_FIELD(LightProbeVolume, spacing, Float, Reliable),
                                                              ME_FIELD(LightProbeVolume, widest, Float, Reliable),
                                                              ME_FIELD(LightProbeVolume, placement, UInt, Reliable),
                                                              ME_FIELD(LightProbeVolume, intensity, Float, Reliable),
                                                              ME_FIELD(LightProbeVolume, blendDistance, Float, Reliable),
                                                              ME_FIELD(LightProbeVolume, priority, Int, Reliable),
                                                              ME_FIELD(LightProbeVolume, followDay, UInt, Reliable),
                                                              ME_FIELD(LightProbeVolume, loadDistance, Float, Reliable),
                                                          });
    registry.add<LightProbe>(kLightProbeName, {ME_FIELD(LightProbe, range, Float, None)});  // the bake alone needs them
    registry.setAlwaysRelevant(kLightProbeVolumeName);  // the light of a building is seen from far away
    registry.setCategory(kLightProbeVolumeName, "Rendering");
    registry.setCategory(kLightProbeName, "Rendering");
}

}  // namespace me
