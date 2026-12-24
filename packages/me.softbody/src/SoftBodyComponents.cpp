#include "me/softbody/SoftBodyComponents.h"

#include "me/assets/AssetDatabase.h"
#include "me/world/ComponentRegistry.h"

namespace me {

void registerSoftBodyComponents(ComponentRegistry& registry) {
    // everything goes to every client: they simulate what they show
    registry.add<SoftBody>(kSoftBodyName, {
                                              ME_FIELD_ASSET(SoftBody, paint, Reliable, ME_ASSET_TYPE(SoftBody)),
                                              ME_FIELD(SoftBody, form, UInt, Reliable),
                                              ME_FIELD(SoftBody, simulate, UInt, Reliable),
                                              ME_FIELD(SoftBody, width, Float, Reliable),
                                              ME_FIELD(SoftBody, height, Float, Reliable),
                                              ME_FIELD(SoftBody, columns, UInt, Reliable),
                                              ME_FIELD(SoftBody, rows, UInt, Reliable),
                                              ME_FIELD(SoftBody, length, Float, Reliable),
                                              ME_FIELD(SoftBody, radius, Float, Reliable),
                                              ME_FIELD(SoftBody, segments, UInt, Reliable),
                                              ME_FIELD(SoftBody, sides, UInt, Reliable),
                                              ME_FIELD(SoftBody, pins, UInt, Reliable),
                                              ME_FIELD(SoftBody, attachedPins, UInt, Reliable),
                                              ME_FIELD_ENTITY(SoftBody, attached, Reliable),
                                              ME_FIELD(SoftBody, attachedOffset, Vec3, Reliable),
                                              ME_FIELD(SoftBody, mass, Float, Reliable),
                                              ME_FIELD(SoftBody, stretch, Float, Reliable),
                                              ME_FIELD(SoftBody, shear, Float, Reliable),
                                              ME_FIELD(SoftBody, bend, Float, Reliable),
                                              ME_FIELD(SoftBody, maxStretch, Float, Reliable),
                                              ME_FIELD(SoftBody, firmness, Float, Reliable),
                                              ME_FIELD(SoftBody, pressure, Float, Reliable),
                                              ME_FIELD(SoftBody, wobble, Float, Reliable),
                                              ME_FIELD(SoftBody, damping, Float, Reliable),
                                              ME_FIELD(SoftBody, friction, Float, Reliable),
                                              ME_FIELD(SoftBody, restitution, Float, Reliable),
                                              ME_FIELD(SoftBody, gravityScale, Float, Reliable),
                                              ME_FIELD(SoftBody, thickness, Float, Reliable),
                                              ME_FIELD(SoftBody, airDrag, Float, Reliable),
                                              ME_FIELD(SoftBody, iterations, UInt, Reliable),
                                              ME_FIELD(SoftBody, layer, UInt, Reliable),
                                              ME_FIELD(SoftBody, flags, UInt, Reliable),
                                              ME_FIELD(SoftBody, teleportDistance, Float, Reliable),
                                          });
    registry.add<Wind>(kWindName, {
                                      ME_FIELD(Wind, speed, Float, Reliable),
                                      ME_FIELD(Wind, turbulence, Float, Reliable),
                                      ME_FIELD(Wind, gustSize, Float, Reliable),
                                      ME_FIELD(Wind, radius, Float, Reliable),
                                  });
    registry.setAlwaysRelevant(kWindName);  // it blows everywhere
    // Static ones: the server still simulates its own, and wind blows on them
    registry.setServerStatic(kSoftBodyName);
    registry.setServerStatic(kWindName);
    registry.setCategory(kSoftBodyName, "Physics");
    registry.setCategory(kWindName, "Physics");
}

}  // namespace me
