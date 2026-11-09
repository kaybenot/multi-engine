// The physics module: registers the physics components and gives every server and client
// world a JoltPhysicsWorld configured from the project's Physics settings.
#include "me/physics/JoltPhysics.h"
#include "me/replication/ClientHost.h"
#include "me/replication/ServerHost.h"

namespace me {

void registerPhysicsComponents(ComponentRegistry& registry) {
    // Shapes and character parameters go to clients (prediction needs them); simulation state
    // and material parameters stay on the server.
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
}

namespace {

class PhysicsModule final : public RuntimeModule {
public:
    void configure(const ProjectSettings& settings) override { settings_ = settings.physics; }
    void registerComponents(ComponentRegistry& registry) override { registerPhysicsComponents(registry); }
    void onServerCreated(ServerHost& server) override {
        server.setPhysics(std::make_unique<JoltPhysicsWorld>(PhysicsWorld::Role::Server, settings_));
    }
    void onClientCreated(ClientHost& client) override {
        client.setPhysics(std::make_unique<JoltPhysicsWorld>(PhysicsWorld::Role::Client, settings_));
    }

private:
    PhysicsSettings settings_;
};

}  // namespace

std::unique_ptr<RuntimeModule> createPhysicsModule() { return std::make_unique<PhysicsModule>(); }

}  // namespace me
