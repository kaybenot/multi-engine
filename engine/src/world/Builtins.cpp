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

    // Physics. Shapes and character parameters go to clients (prediction needs them);
    // simulation state and material parameters stay on the server.
    registry.add<Collider>(kColliderName, {
                                              ME_FIELD(Collider, shape, UInt, Reliable),
                                              ME_FIELD(Collider, size, Vec3, Reliable),
                                              ME_FIELD(Collider, radius, Float, Reliable),
                                              ME_FIELD(Collider, height, Float, Reliable),
                                              ME_FIELD(Collider, center, Vec3, Reliable),
                                          });
    registry.add<RigidBody>(kRigidBodyName, {
                                                ME_FIELD(RigidBody, motion, UInt, Reliable),
                                                ME_FIELD(RigidBody, mass, Float, None),
                                                ME_FIELD(RigidBody, friction, Float, None),
                                                ME_FIELD(RigidBody, restitution, Float, None),
                                                ME_FIELD(RigidBody, linearDamping, Float, None),
                                                ME_FIELD(RigidBody, angularDamping, Float, None),
                                                ME_FIELD(RigidBody, gravityScale, Float, None),
                                                ME_FIELD(RigidBody, lockRotation, UInt, None),
                                                ME_FIELD(RigidBody, velocity, Vec3, None),
                                            });
    registry.add<CharacterController>(kCharacterControllerName,
                                      {
                                          ME_FIELD(CharacterController, radius, Float, Reliable),
                                          ME_FIELD(CharacterController, height, Float, Reliable),
                                          ME_FIELD(CharacterController, moveSpeed, Float, Reliable),
                                          ME_FIELD(CharacterController, jumpSpeed, Float, Reliable),
                                          ME_FIELD(CharacterController, maxSlope, Float, Reliable),
                                          ME_FIELD(CharacterController, stepHeight, Float, Reliable),
                                          ME_FIELD(CharacterController, gravityScale, Float, Reliable),
                                          ME_FIELD(CharacterController, airControl, Float, Reliable),
                                          ME_FIELD(CharacterController, move, Vec3, None),
                                          ME_FIELD(CharacterController, velocity, Vec3, None),
                                          ME_FIELD(CharacterController, grounded, UInt, None),
                                      });
    // A marker with no fields is not "replicated" by itself; AlwaysRelevant is read by the
    // server's interest management and never sent.
    registry.add<AlwaysRelevant>(kAlwaysRelevantName, {});
}

}  // namespace me
