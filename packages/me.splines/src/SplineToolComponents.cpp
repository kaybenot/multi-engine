#include "me/splines/SplineToolComponents.h"

#include "me/assets/AssetDatabase.h"
#include "me/world/ComponentRegistry.h"

namespace me {

void registerSplineToolComponents(ComponentRegistry& registry) {
    registry.add<SplineObjects>(kSplineObjectsName, {
                                                        ME_FIELD_ENTITY(SplineObjects, spline, Reliable),
                                                        ME_FIELD_ASSET(SplineObjects, mesh, Reliable, ME_ASSET_TYPE(Model)),
                                                        ME_FIELD_ASSET(SplineObjects, material, Reliable, ME_ASSET_TYPE(Material) | ME_ASSET_TYPE(ShaderGraph)),
                                                        ME_FIELD(SplineObjects, spacing, Float, Reliable),
                                                        ME_FIELD(SplineObjects, start, Float, Reliable),
                                                        ME_FIELD(SplineObjects, end, Float, Reliable),
                                                        ME_FIELD(SplineObjects, offset, Vec3, Reliable),
                                                        ME_FIELD(SplineObjects, rotation, Vec3, Reliable),
                                                        ME_FIELD(SplineObjects, align, UInt, Reliable),
                                                        ME_FIELD(SplineObjects, scaleMin, Float, Reliable),
                                                        ME_FIELD(SplineObjects, scaleMax, Float, Reliable),
                                                        ME_FIELD(SplineObjects, randomAlong, Float, Reliable),
                                                        ME_FIELD(SplineObjects, randomAside, Float, Reliable),
                                                        ME_FIELD(SplineObjects, randomYaw, Float, Reliable),
                                                        ME_FIELD(SplineObjects, seed, UInt, Reliable),
                                                        ME_FIELD(SplineObjects, collision, UInt, Reliable),
                                                        ME_FIELD(SplineObjects, collisionSize, Vec3, Reliable),
                                                        ME_FIELD(SplineObjects, collisionCenter, Vec3, Reliable),
                                                        ME_FIELD(SplineObjects, flags, UInt, Reliable),
                                                        ME_FIELD(SplineObjects, layers, UInt, Reliable),
                                                    });
    registry.add<SplineMesh>(kSplineMeshName, {
                                                  ME_FIELD_ENTITY(SplineMesh, spline, Reliable),
                                                  ME_FIELD_ASSET(SplineMesh, mesh, Reliable, ME_ASSET_TYPE(Model)),
                                                  ME_FIELD_ASSET(SplineMesh, material, Reliable, ME_ASSET_TYPE(Material) | ME_ASSET_TYPE(ShaderGraph)),
                                                  ME_FIELD(SplineMesh, axis, UInt, Reliable),
                                                  ME_FIELD(SplineMesh, length, Float, Reliable),
                                                  ME_FIELD(SplineMesh, start, Float, Reliable),
                                                  ME_FIELD(SplineMesh, end, Float, Reliable),
                                                  ME_FIELD(SplineMesh, offset, Vec3, Reliable),
                                                  ME_FIELD(SplineMesh, scale, Float, Reliable),
                                                  ME_FIELD(SplineMesh, collision, UInt, Reliable),
                                                  ME_FIELD(SplineMesh, collisionSize, Vec3, Reliable),
                                                  ME_FIELD(SplineMesh, collisionCenter, Vec3, Reliable),
                                                  ME_FIELD(SplineMesh, flags, UInt, Reliable),
                                                  ME_FIELD(SplineMesh, layers, UInt, Reliable),
                                              });
    registry.add<SplineFollow>(kSplineFollowName, {
                                                      ME_FIELD_ENTITY(SplineFollow, spline, Reliable),
                                                      ME_FIELD(SplineFollow, speed, Float, Reliable),
                                                      ME_FIELD(SplineFollow, duration, Float, Reliable),
                                                      ME_FIELD(SplineFollow, progress, Curve, Reliable),
                                                      ME_FIELD(SplineFollow, time, Float, None),  // (it changes every tick)
                                                      ME_FIELD(SplineFollow, mode, UInt, Reliable),
                                                      ME_FIELD(SplineFollow, align, UInt, Reliable),
                                                      ME_FIELD(SplineFollow, run, UInt, Reliable),
                                                      ME_FIELD(SplineFollow, paused, UInt, Reliable),
                                                      ME_FIELD(SplineFollow, offset, Vec3, Reliable),
                                                      ME_FIELD_ENTITY(SplineFollow, lookAt, Reliable),
                                                  });
    // static ones: the server bumps into them too
    registry.setServerStatic(kSplineObjectsName);
    registry.setServerStatic(kSplineMeshName);
    registry.setCategory(kSplineObjectsName, "Splines");
    registry.setCategory(kSplineMeshName, "Splines");
    registry.setCategory(kSplineFollowName, "Splines");
}

}  // namespace me
