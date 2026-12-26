// Runtime object of package me.physics: registers the physics components and gives every
// server and client world a JoltPhysicsWorld configured from Project Settings > Physics.
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/core/VirtualFiles.h"
#include "me/maps/Preload.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/physics/JoltPhysics.h"
#include "me/physics/PhysicsComponents.h"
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
                                              ME_FIELD(Collider, background, UInt, Reliable),
                                              ME_FIELD(Collider, seamless, UInt, Reliable),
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
    // Static level geometry with a Collider is loaded by the server too (it collides with it).
    registry.setServerStatic(kColliderName);
    // where the editor lists them (Add Component, the Component menu); editor metadata only
    registry.setCategory(kColliderName, "Physics");
    registry.setCategory(kRigidBodyName, "Physics");
    registry.setCategory(kPhysicsSurfaceName, "Physics");
    registry.setCategory(kCharacterControllerName, "Physics");
    registry.setCategory(kJointName, "Physics");
    registerVehicleComponents(registry);
}

namespace {

// Preloaded prefabs (me/maps/Preload.h): the collision shapes of the models their colliders name.
class CollisionPreparer final : public AssetPreparer {
public:
    CollisionPreparer() { addAssetPreparer(this); }
    ~CollisionPreparer() override { removeAssetPreparer(this); }
    bool prepare(const AssetInfo& asset, bool /*client*/) override {
        if (asset.type != AssetType::Prefab) return true;
        const auto [it, fresh] = shapes_.try_emplace(asset.id);
        if (fresh) {
            vfs::IStream in(asset.path);
            collect(nlohmann::json::parse(in, nullptr, false), it->second);
            for (const Shape& s : it->second) preloadCollision(s.mesh, s.hull);
        }
        // (read, or found missing: what the asset manager does not load any more)
        const bool done = std::all_of(it->second.begin(), it->second.end(), [](const Shape& s) { return collisionSettled(s.mesh, s.hull); });
        if (done) shapes_.erase(it);
        return done;
    }

private:
    struct Shape {
        uint64_t mesh = 0;
        bool hull = false;
    };
    static void collect(const nlohmann::json& j, std::vector<Shape>& out) {
        if (j.is_object()) {
            if (const auto c = j.find(kColliderName); c != j.end() && c->is_object()) {
                const auto shape = static_cast<ColliderShape>(c->value("shape", 0u));
                const auto mesh = c->find("mesh");
                if ((shape == ColliderShape::Mesh || shape == ColliderShape::ConvexHull) && mesh != c->end() && mesh->is_string())
                    if (const AssetId id = AssetDatabase::idFromString(mesh->get<std::string>())) {
                        // a moving body collides with the hull of its model
                        const auto body = j.find(kRigidBodyName);
                        const bool moves = body != j.end() && body->is_object() && body->value("motion", static_cast<uint32_t>(BodyMotion::Dynamic)) == static_cast<uint32_t>(BodyMotion::Dynamic);
                        out.push_back({id, shape == ColliderShape::ConvexHull || moves});
                    }
            }
        }
        if (j.is_object() || j.is_array())
            for (const nlohmann::json& v : j) collect(v, out);
    }
    std::unordered_map<AssetId, std::vector<Shape>> shapes_;  // prefabs on their way
};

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
    CollisionPreparer preparer_;
};

}  // namespace

std::unique_ptr<Package> createPhysicsPackage() { return std::make_unique<PhysicsPackage>(); }

}  // namespace me
