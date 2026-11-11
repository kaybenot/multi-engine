#include "me/rendering/RenderComponents.h"
#include "me/assets/AssetDatabase.h"

namespace me {

void registerRenderComponents(ComponentRegistry& registry) {
    registry.add<Model>(kModelName, {
                                        ME_FIELD_ASSET(Model, mesh, Reliable, ME_ASSET_TYPE(Model)),
                                        ME_FIELD(Model, tint, UInt, Reliable),
                                        ME_FIELD(Model, flags, UInt, Reliable),
                                        ME_FIELD_ASSET(Model, material, Reliable, ME_ASSET_TYPE(Material) | ME_ASSET_TYPE(ShaderGraph)),
                                        ME_FIELD(Model, layers, UInt, Reliable),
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
    // Client-side only (ClientOnly entities, or created by client code): nothing is replicated.
    registry.add<Camera>(kCameraName, {
                                          ME_FIELD(Camera, projection, UInt, None),
                                          ME_FIELD(Camera, fieldOfView, Float, None),
                                          ME_FIELD(Camera, orthographicSize, Float, None),
                                          ME_FIELD(Camera, nearClip, Float, None),
                                          ME_FIELD(Camera, farClip, Float, None),
                                          ME_FIELD(Camera, priority, Int, None),
                                          ME_FIELD(Camera, clearColor, UInt, None),
                                      });
    // The sun and the ambient light light the whole world: every client gets them.
    registry.setAlwaysRelevant(kDirectionalLightName);
    registry.setAlwaysRelevant(kAmbientLightName);
}

}  // namespace me
