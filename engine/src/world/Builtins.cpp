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
                                        ME_FIELD(Model, material, Asset, Reliable),
                                    });
    registry.add<DirectionalLight>(kDirectionalLightName, {
                                                              ME_FIELD(DirectionalLight, color, UInt, Reliable),
                                                              ME_FIELD(DirectionalLight, intensity, Float, Reliable),
                                                              ME_FIELD(DirectionalLight, castShadows, UInt, Reliable),
                                                              ME_FIELD(DirectionalLight, shadowStrength, Float, Reliable),
                                                          });
    registry.add<PointLight>(kPointLightName, {
                                                  ME_FIELD(PointLight, color, UInt, Reliable),
                                                  ME_FIELD(PointLight, intensity, Float, Reliable),
                                                  ME_FIELD(PointLight, range, Float, Reliable),
                                                  ME_FIELD(PointLight, castShadows, UInt, Reliable),
                                                  ME_FIELD(PointLight, shadowStrength, Float, Reliable),
                                              });
    registry.add<SpotLight>(kSpotLightName, {
                                                ME_FIELD(SpotLight, color, UInt, Reliable),
                                                ME_FIELD(SpotLight, intensity, Float, Reliable),
                                                ME_FIELD(SpotLight, range, Float, Reliable),
                                                ME_FIELD(SpotLight, innerAngle, Float, Reliable),
                                                ME_FIELD(SpotLight, outerAngle, Float, Reliable),
                                                ME_FIELD(SpotLight, castShadows, UInt, Reliable),
                                                ME_FIELD(SpotLight, shadowStrength, Float, Reliable),
                                            });
    registry.add<AreaLight>(kAreaLightName, {
                                                ME_FIELD(AreaLight, color, UInt, Reliable),
                                                ME_FIELD(AreaLight, intensity, Float, Reliable),
                                                ME_FIELD(AreaLight, range, Float, Reliable),
                                                ME_FIELD(AreaLight, width, Float, Reliable),
                                                ME_FIELD(AreaLight, height, Float, Reliable),
                                                ME_FIELD(AreaLight, shape, UInt, Reliable),
                                                ME_FIELD(AreaLight, twoSided, UInt, Reliable),
                                                ME_FIELD(AreaLight, castShadows, UInt, Reliable),
                                                ME_FIELD(AreaLight, shadowStrength, Float, Reliable),
                                            });
    registry.add<AmbientLight>(kAmbientLightName, {
                                                      ME_FIELD(AmbientLight, skyColor, UInt, Reliable),
                                                      ME_FIELD(AmbientLight, equatorColor, UInt, Reliable),
                                                      ME_FIELD(AmbientLight, groundColor, UInt, Reliable),
                                                      ME_FIELD(AmbientLight, intensity, Float, Reliable),
                                                  });
    registry.add<Name>(kNameName, {ME_FIELD(Name, text, String, None)});
    registry.add<ServerOnly>(kServerOnlyName, {});

    // A marker with no fields is not "replicated" by itself; AlwaysRelevant is read by the
    // server's interest management and never sent.
    registry.add<AlwaysRelevant>(kAlwaysRelevantName, {});
}

}  // namespace me
