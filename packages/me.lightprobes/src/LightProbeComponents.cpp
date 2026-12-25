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
                                                              ME_FIELD(LightProbeVolume, scope, UInt, Reliable),
                                                          });
    registry.add<LightProbeField>(kLightProbeFieldName, {
                                                            ME_FIELD(LightProbeField, spacing, Float, Reliable),
                                                            ME_FIELD(LightProbeField, range, Float, Reliable),
                                                            ME_FIELD(LightProbeField, height, Float, Reliable),
                                                            ME_FIELD(LightProbeField, reach, Float, Reliable),
                                                            ME_FIELD(LightProbeField, quality, UInt, Reliable),
                                                            ME_FIELD(LightProbeField, samples, UInt, Reliable),
                                                            ME_FIELD(LightProbeField, bounces, UInt, Reliable),
                                                            ME_FIELD(LightProbeField, suns, UInt, Reliable),
                                                            ME_FIELD(LightProbeField, gpuTime, Float, Reliable),
                                                            ME_FIELD(LightProbeField, intensity, Float, Reliable),
                                                            ME_FIELD(LightProbeField, priority, Int, Reliable),
                                                        });
    registry.add<LightProbe>(kLightProbeName, {ME_FIELD(LightProbe, range, Float, None)});  // the bake alone needs them
    registry.setAlwaysRelevant(kLightProbeVolumeName);  // the light of a building is seen from far away
    registry.setCategory(kLightProbeVolumeName, "Rendering");
    registry.setAlwaysRelevant(kLightProbeFieldName);
    registry.setCategory(kLightProbeFieldName, "Rendering");
    registry.setCategory(kLightProbeName, "Rendering");
}

}  // namespace me
