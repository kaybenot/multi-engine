#include "me/world/Builtins.h"

namespace me {

void registerBuiltins(ComponentRegistry& registry) {
    registry.add<Transform>(kTransformName,
                            {
                                ME_FIELD_Q(Transform, position, Vec3, Unreliable, 24, -kWorldExtent, kWorldExtent),
                                ME_FIELD_ANGLE(Transform, yaw, Float, Unreliable, 12),
                                ME_FIELD_ANGLE(Transform, pitch, Float, Reliable, 12),
                                ME_FIELD_ANGLE(Transform, roll, Float, Reliable, 12),
                                ME_FIELD(Transform, scale, Vec3, Reliable),
                            });
    registry.add<Name>(kNameName, {ME_FIELD(Name, text, String, None)});
}

}  // namespace me
