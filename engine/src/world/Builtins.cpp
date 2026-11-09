#include "me/world/Builtins.h"

namespace me {

void registerBuiltins(ComponentRegistry& registry) {
    constexpr float kPi = 3.14159265f;
    registry.add<Transform>(kTransformName,
                            {
                                ME_FIELD_Q(Transform, position, Vec3, Unreliable, 24, -kWorldExtent, kWorldExtent),
                                ME_FIELD_Q(Transform, yaw, Float, Unreliable, 12, -kPi, kPi),
                                ME_FIELD_Q(Transform, pitch, Float, Reliable, 12, -kPi, kPi),
                                ME_FIELD_Q(Transform, roll, Float, Reliable, 12, -kPi, kPi),
                                ME_FIELD(Transform, scale, Vec3, Reliable),
                            });
    registry.add<Model>(kModelName, {
                                        ME_FIELD(Model, mesh, Asset, Reliable),
                                        ME_FIELD(Model, tint, UInt, Reliable),
                                        ME_FIELD(Model, flags, UInt, Reliable),
                                    });
    registry.add<Name>(kNameName, {ME_FIELD(Name, text, String, None)});
    registry.add<ServerOnly>(kServerOnlyName, {});

    // A marker with no fields is not "replicated" by itself; AlwaysRelevant is read by the
    // server's interest management and never sent.
    registry.add<AlwaysRelevant>(kAlwaysRelevantName, {});
}

}  // namespace me
