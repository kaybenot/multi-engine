#pragma once
// Physics module (Jolt Physics, https://github.com/jrouwe/JoltPhysics): the PhysicsWorld
// implementation and the module that installs it into every server and client.
// Nothing outside this module sees Jolt types.
#include <memory>

#include "me/packages/Package.h"
#include "me/physics/PhysicsWorld.h"
#include "me/physics/PhysicsSettings.h"
#include "me/physics/SplineCurve.h"
#include "me/runtime/ProjectSettings.h"
#include "me/world/ComponentRegistry.h"

namespace me {

class SoftBodies;

// Collider, RigidBody, PhysicsSurface, CharacterController, Joint (and their replication rules).
void registerPhysicsComponents(ComponentRegistry& registry);
// Vehicle, VehicleWheel, VehicleState (called by the one above).
void registerVehicleComponents(ComponentRegistry& registry);

class JoltPhysicsWorld final : public PhysicsWorld {
public:
    explicit JoltPhysicsWorld(Role role, const PhysicsSettings& settings = {});
    ~JoltPhysicsWorld() override;
    JoltPhysicsWorld(const JoltPhysicsWorld&) = delete;
    JoltPhysicsWorld& operator=(const JoltPhysicsWorld&) = delete;

    Role role() const override;
    void sync(World& world, float dt, const PoseSource* pose = nullptr, EntityId predicted = kInvalidEntity) override;
    void step(World& world, float dt) override;
    bool hasCharacter(EntityId e) const override;
    CharacterState moveCharacter(EntityId e, const CharacterController& params, const MoveIntent& intent, float dt) override;
    CharacterState characterState(EntityId e) const override;
    void setCharacterState(EntityId e, const CharacterState& state) override;
    void writeCharacter(World& world, EntityId e, const CharacterState& state, Vec3 move) override;
    bool raycast(Vec3 origin, Vec3 direction, float maxDistance, RaycastHit& hit, EntityId ignore = kInvalidEntity,
                 uint32_t layerMask = ~0u) const override;
    size_t overlapSphere(Vec3 center, float radius, EntityId* out, size_t capacity, EntityId ignore = kInvalidEntity,
                         uint32_t layerMask = ~0u) const override;
    size_t overlapBox(Vec3 center, Vec3 halfExtents, Quat rotation, EntityId* out, size_t capacity, EntityId ignore = kInvalidEntity,
                      uint32_t layerMask = ~0u) const override;
    bool sphereCast(Vec3 origin, float radius, Vec3 direction, float maxDistance, RaycastHit& hit, EntityId ignore = kInvalidEntity,
                    uint32_t layerMask = ~0u) const override;
    size_t raycastAll(Vec3 origin, Vec3 direction, float maxDistance, RaycastHit* out, size_t capacity, EntityId ignore = kInvalidEntity,
                      uint32_t layerMask = ~0u) const override;
    size_t castCollider(const Collider& shape, Vec3 position, Quat rotation, Vec3 direction, float maxDistance, RaycastHit* out, size_t capacity,
                        EntityId ignore = kInvalidEntity, uint32_t layerMask = ~0u) const override;
    size_t overlapCollider(const Collider& shape, Vec3 position, Quat rotation, EntityId* out, size_t capacity, EntityId ignore = kInvalidEntity,
                           uint32_t layerMask = ~0u) const override;
    void addImpulse(EntityId e, Vec3 impulse) override;
    void push(EntityId e, BodyPush kind, Vec3 value, const Vec3* point = nullptr) override;
    void explode(Vec3 center, float radius, float impulse, float lift = 0.0f, EntityId ignore = kInvalidEntity, uint32_t layerMask = ~0u) override;
    void setSleeping(EntityId e, bool sleeping) override;
    bool bodyState(EntityId e, BodyState& out) const override;
    bool hasVehicle(EntityId e) const override;
    int simulationSteps(float dt) const override;
    void setVehicleControls(EntityId e, std::span<const VehicleControls> steps) override;
    bool vehicleSnapshot(EntityId e, VehicleSnapshot& out) const override;
    void setVehicleSnapshot(EntityId e, const VehicleSnapshot& state) override;
    void predictVehicles(std::span<const EntityId> vehicles) override;
    void beginVehicleSteps(World& world) override;
    void stepVehicles(float dt) override;
    void endVehicleSteps() override;
    void showVehicles(World& world, float dt, const PoseSource& pose, float alpha) override;
    size_t bodyCount() const override;
    size_t characterCount() const override;
    // Cloth, ropes, jelly (me/physics/SoftBodies.h), made at the first call: package me.softbody drives them.
    SoftBodies& softBodies();
    size_t vehicleCount() const;  // vehicles that are simulated here
    size_t jointCount() const;  // joints that are simulated now (both bodies exist, not broken)
    // The curve of an entity's Spline in a world of this physics (kept until it changes); null: none. Any thread.
    std::shared_ptr<const SplineCurve> splineCurve(const World& world, EntityId spline);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::unique_ptr<Package> createPhysicsPackage();

// The loaders of collision shapes (me/assets/AssetManager.h): the package registers them when it starts and
// takes them away when it ends; a physics world registers them at first use when nobody did (tests).
void registerPhysicsAssetLoaders();
void unregisterPhysicsAssetLoaders();

}  // namespace me
