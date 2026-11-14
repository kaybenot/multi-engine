#include "me/world/Builtins.h"

namespace me {

void registerBuiltins(ComponentRegistry& registry) {
    registry.add<Transform>(kTransformName,
                            {
                                ME_FIELD_Q(Transform, position, Vec3, Unreliable, 24, -kWorldExtent, kWorldExtent),
                                ME_FIELD(Transform, rotation, Quat, Unreliable),  // 32 bits
                                ME_FIELD(Transform, scale, Vec3, Reliable),
                            });
    registry.add<Name>(kNameName, {ME_FIELD(Name, text, String, None)});
}

}  // namespace me
