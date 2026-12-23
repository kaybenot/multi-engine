// Runtime object of package me.physics: registers the physics components and gives every
// server and client world a JoltPhysicsWorld configured from Project Settings > Physics.
#include "me/assets/AssetDatabase.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/physics/JoltPhysics.h"
#include "me/physics/PhysicsSettings.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

#include "VehicleNet.h"

namespace me {

void registerPhysicsComponents(ComponentRegistry& registry) {
    // Shapes, bodies' parameters and character parameters go to clients once (prediction needs them: the player's
    // character and vehicle, and what they run into); simulation state stays on the server.
    registry.add<Collider>(kColliderName, {
                                              ME_FIELD(Collider, shape, UInt, Reliable),
                                              ME_FIELD(Collider, size, Vec3, Reliable),
                                              ME_FIELD(Collider, radius, Float, Reliable),
                                              ME_FIELD(Collider, height, Float, Reliable),
                                              ME_FIELD(Collider, center, Vec3, Reliable),
                                              ME_FIELD_ASSET(Collider, mesh, Reliable, ME_ASSET_TYPE(Model)),
                                              ME_FIELD(Collider, trigger, UInt, Reliable),
                                              ME_FIELD(Collider, layer, UInt, Reliable),
                                              ME_FIELD_ENTITY(Collider, ignore, Reliable),
                                              ME_FIELD(Collider, internal, UInt, Reliable),
                                              ME_FIELD_Q(Collider, rotation, Quat, Reliable, 16, 0.0f, 0.0f),
                                              ME_FIELD(Collider, topRadius, Float, Reliable),
                                              ME_FIELD_ENTITY(Collider, body, Reliable),
                                          });
    registry.add<RigidBody>(kRigidBodyName, {
                                                ME_FIELD(RigidBody, motion, UInt, Reliable),
                                                ME_FIELD(RigidBody, mass, Float, Reliable),
                                                ME_FIELD(RigidBody, friction, Float, Reliable),
                                                ME_FIELD(RigidBody, restitution, Float, Reliable),
                                                ME_FIELD(RigidBody, linearDamping, Float, Reliable),
                                                ME_FIELD(RigidBody, angularDamping, Float, Reliable),
                                                ME_FIELD(RigidBody, gravityScale, Float, Reliable),
                                                ME_FIELD(RigidBody, lockRotation, UInt, Reliable),
                                                ME_FIELD(RigidBody, velocity, Vec3, None),
                                                ME_FIELD(RigidBody, minInertia, Float, Reliable),
                                                ME_FIELD(RigidBody, angularVelocity, Vec3, None),
                                                ME_FIELD(RigidBody, lockAxes, UInt, Reliable),
                                                ME_FIELD(RigidBody, continuous, UInt, Reliable),
                                                ME_FIELD(RigidBody, centerOfMass, Vec3, Reliable),
                                                ME_FIELD(RigidBody, inertiaScale, Float, Reliable),
                                                ME_FIELD(RigidBody, maxSpeed, Float, Reliable),
                                                ME_FIELD(RigidBody, maxAngularSpeed, Float, Reliable),
                                                ME_FIELD(RigidBody, allowSleep, UInt, Reliable),
                                                ME_FIELD(RigidBody, gyroscopic, UInt, Reliable),
                                                ME_FIELD(RigidBody, smoothContacts, UInt, Reliable),
                                                ME_FIELD(RigidBody, iterations, UInt, Reliable),
                                                ME_FIELD(RigidBody, positionIterations, UInt, Reliable),
                                                ME_FIELD(RigidBody, reportContacts, UInt, Reliable),
                                            });
    // What carries or lets through a character is predicted, and so is what a player's vehicle drives on.
    registry.add<PhysicsSurface>(kPhysicsSurfaceName, {
                                                          ME_FIELD(PhysicsSurface, friction, Float, Reliable),
                                                          ME_FIELD(PhysicsSurface, restitution, Float, Reliable),
                                                          ME_FIELD(PhysicsSurface, frictionCombine, UInt, Reliable),
                                                          ME_FIELD(PhysicsSurface, restitutionCombine, UInt, Reliable),
                                                          ME_FIELD(PhysicsSurface, velocity, Vec3, Reliable),
                                                          ME_FIELD(PhysicsSurface, spin, Vec3, Reliable),
                                                          ME_FIELD(PhysicsSurface, oneWay, Vec3, Reliable),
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
                                          ME_FIELD(CharacterController, layer, UInt, Reliable),
                                      });
    // Joints are simulated on the server only; clients see the bodies move through their Transforms.
    registry.add<Joint>(kJointName, {
                                        ME_FIELD(Joint, type, UInt, None),
                                        ME_FIELD_ENTITY(Joint, connected, None),
                                        ME_FIELD(Joint, anchor, Vec3, None),
                                        ME_FIELD(Joint, axis, Vec3, None),
                                        ME_FIELD(Joint, connectedAnchor, Vec3, None),
                                        ME_FIELD(Joint, limits, UInt, None),
                                        ME_FIELD(Joint, limitMin, Float, None),
                                        ME_FIELD(Joint, limitMax, Float, None),
                                        ME_FIELD(Joint, spring, Float, None),
                                        ME_FIELD(Joint, damping, Float, None),
                                        ME_FIELD(Joint, motor, UInt, None),
                                        ME_FIELD(Joint, motorTarget, Float, None),
                                        ME_FIELD(Joint, motorStrength, Float, None),
                                        ME_FIELD(Joint, friction, Float, None),
                                        ME_FIELD(Joint, breakForce, Float, None),
                                        ME_FIELD(Joint, breakTorque, Float, None),
                                        ME_FIELD(Joint, collideConnected, UInt, None),
                                        ME_FIELD(Joint, broken, UInt, None),
                                        ME_FIELD(Joint, position, Float, None),
                                        ME_FIELD_ENTITY(Joint, body, None),
                                        ME_FIELD(Joint, normal, Vec3, None),
                                        ME_FIELD(Joint, coneAngle, Float, None),
                                        ME_FIELD(Joint, coneAngle2, Float, None),
                                        ME_FIELD(Joint, ratio, Float, None),
                                        ME_FIELD(Joint, pulleyPoint, Vec3, None),
                                        ME_FIELD(Joint, connectedPulleyPoint, Vec3, None),
                                        ME_FIELD(Joint, linearMin, Vec3, None),
                                        ME_FIELD(Joint, linearMax, Vec3, None),
                                        ME_FIELD(Joint, angularMin, Vec3, None),
                                        ME_FIELD(Joint, angularMax, Vec3, None),
                                        ME_FIELD(Joint, freeAxes, UInt, None),
                                        ME_FIELD(Joint, motorRotation, Quat, None),
                                        ME_FIELD(Joint, motorAngularVelocity, Vec3, None),
                                        ME_FIELD(Joint, motorPosition, Vec3, None),
                                        ME_FIELD(Joint, motorVelocity, Vec3, None),
                                        ME_FIELD(Joint, motorTorque, Float, None),
                                        ME_FIELD(Joint, motorAxes, UInt, None),
                                        ME_FIELD(Joint, motorFrequency, Float, None),
                                        ME_FIELD(Joint, motorDamping, Float, None),
                                        ME_FIELD(Joint, hasReference, UInt, None),
                                        ME_FIELD(Joint, reference, Quat, None),
                                        ME_FIELD(Joint, iterations, UInt, None),
                                        ME_FIELD_ENTITY(Joint, spline, None),
                                        ME_FIELD(Joint, pathTurn, UInt, None),
                                        ME_FIELD(Joint, motorSpeed, Float, None),
                                        ME_FIELD(Joint, disabled, UInt, None),
                                        ME_FIELD(Joint, priority, UInt, None),
                                        ME_FIELD(Joint, positionIterations, UInt, None),
                                        ME_FIELD(Joint, force, Float, None),
                                        ME_FIELD(Joint, torque, Float, None),
                                    });
    // The curve goes to clients once (they draw rails along it, Splines.Place): what rides on it moves like any other body.
    registry.add<Spline>(kSplineName, {
                                          ME_FIELD(Spline, count, UInt, Reliable),
                                          ME_FIELD(Spline, closed, UInt, Reliable),
                                          ME_FIELD(Spline, carryUp, UInt, Reliable),
                                          ME_FIELD_ENTITY(Spline, next, Reliable),
                                          ME_FIELD(Spline, points, Raw, Reliable),
                                      });
    // Static level geometry with a Collider is loaded by the server too (it collides with it).
    registry.setServerStatic(kColliderName);
    registry.setServerStatic(kSplineName);
    // where the editor lists them (Add Component, the Component menu); editor metadata only
    registry.setCategory(kColliderName, "Physics");
    registry.setCategory(kRigidBodyName, "Physics");
    registry.setCategory(kPhysicsSurfaceName, "Physics");
    registry.setCategory(kCharacterControllerName, "Physics");
    registry.setCategory(kJointName, "Physics");
    registry.setCategory(kSplineName, "Physics");
    registerVehicleComponents(registry);
}

namespace {

class PhysicsPackage final : public Package, public NetcodeHooks {
public:
    PhysicsPackage() { registerPhysicsAssetLoaders(); }
    ~PhysicsPackage() override { unregisterPhysicsAssetLoaders(); }
    void configure(const ProjectSettings& settings) override { settings_ = settings.get<PhysicsSettings>(); }
    void registerComponents(ComponentRegistry& registry) override { registerPhysicsComponents(registry); }
    void onInstanceCreated(MapInstance& instance) override {
        instance.setPhysics(std::make_unique<JoltPhysicsWorld>(PhysicsWorld::Role::Server, settings_));
        instance.addSystem(std::make_unique<VehicleServer>(instance));
    }
    void onClientCreated(ClientHost& client) override {
        client.setPhysics(std::make_unique<JoltPhysicsWorld>(PhysicsWorld::Role::Client, settings_));
        client.addSystem(std::make_unique<VehicleClient>(client));
    }

private:
    PhysicsSettings settings_;
};

}  // namespace

std::unique_ptr<Package> createPhysicsPackage() { return std::make_unique<PhysicsPackage>(); }

}  // namespace me
