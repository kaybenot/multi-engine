#pragma once
// Physics of one World, as the rest of the engine sees it. The implementation comes from a
// package (packages/me.physics, on top of Jolt Physics); with the physics package switched off a
// server / client simply has no PhysicsWorld (WorldHost::hostPhysics() returns nullptr).
//
// The interface, the components and the collision file formats (CollisionMesh.h, HeightFieldCollision.h)
// are in the core so that hosts and packages (water, terrain, navigation, sound) use physics without
// depending on the package that implements it.
//
// ECS stays the source of truth: entities describe what they are with components (Collider,
// RigidBody, CharacterController) and Transform; sync() creates, updates and removes bodies
// to match, step() simulates and writes the results back into the components.
//
// Two roles:
//  - Server: everything is simulated. Characters are moved per input command with
//    moveCharacter().
//  - Client: nothing is simulated. Bodies are static / kinematic proxies placed where the
//    client sees them; only the client's own character is simulated, to predict its movement
//    against the same collision shapes the server has.
#include <functional>
#include <span>
#include <vector>

#include "me/core/Types.h"
#include "me/physics/PhysicsComponents.h"
#include "me/physics/VehicleComponents.h"
#include "me/world/Builtins.h"

namespace me {

class World;

struct RaycastHit {
    EntityId entity = kInvalidEntity;  // whose body it is
    WorldPosition point;
    Vec3 normal;
    float distance = 0.0f;
    EntityId part = kInvalidEntity;  // whose collider it is: another entity's when the body has several shapes (Collider.body)
};

// Movement a step takes from something other than the player's stick: the root motion of an action (package
// me.actions: a dash, a launch, a knockback), the same on the server and in the owner's prediction. Empty (flags 0):
// the character walks as usual. Every value is for one step and in world space.
struct MoveDrive {
    enum : uint8_t {
        Horizontal = 1,  // velocity.x / z replace walking (no MoveSpeed limit); the stick adds wish * control
        Vertical = 2,    // velocity.y replaces falling: no gravity this step
        Impulse = 4,     // impulse changes the velocity before gravity (set: replaces it, else: adds to it)
        NoJump = 8,      // the jump button does nothing this step
    };
    uint8_t flags = 0;
    bool impulseSet = false;
    Vec3 velocity;             // m/s (Horizontal: x, z; Vertical: y)
    Vec3 impulse;              // m/s
    float gravityScale = 1.0f;  // times CharacterController.gravityScale (when not Vertical)
    float control = 0.0f;       // 0..1: how much of the player's walking is added to a Horizontal drive
    bool active() const { return flags != 0 || gravityScale != 1.0f; }
};

// What a character wants to do during one movement step.
struct MoveIntent {
    float x = 0.0f;  // wanted direction on the ground (world space), length 0..1
    float z = 0.0f;
    bool jump = false;
    bool hasFacing = false;  // face `facing` (yaw, radians) instead of the walking direction (strafing, lock-on)
    float facing = 0.0f;
    MoveDrive drive;         // root motion of an action (empty: none)
};

// Full movement state of a character (what prediction compares and restores).
struct CharacterState {
    WorldPosition position;
    Vec3 velocity;
    float yaw = 0.0f;
    bool grounded = false;
};

// Everything that decides how a vehicle goes on moving (what prediction compares and restores).
struct VehicleSnapshot {
    WorldPosition position;
    Quat rotation;
    Vec3 velocity;
    Vec3 angularVelocity;
    float steer = 0.0f;       // -1..1, where the steering is
    float traction = 1.0f;    // share of the gas that traction control lets through
    float rpm = 0.0f;
    int32_t gear = 0;
    float shifting[4] = {};   // the gear box: clutch 0..1, seconds left of shifting, of gripping, of waiting
    std::vector<float> wheelSpeed;  // rad/s, wheels in entity order; a tracked vehicle: its left and right track
    Vec3 lean;                // a motorcycle: the up it leans to now (world space); else 0
    // The solver's memory of the last step (local to one process, never sent): with it the next step is exactly the
    // one that followed. Empty: what the vehicle has now is kept.
    std::vector<uint8_t> solver;
};

// What pushes a body (PhysicsWorld::push).
enum class BodyPush : uint32_t {
    Force = 0,           // N, over the whole next step: engines, wind, magnets (push again every tick)
    Torque = 1,          // N·m, over the whole next step
    Impulse = 2,         // N·s, at once: hits, explosions, jumps
    AngularImpulse = 3,  // N·m·s, at once
};

// A simulated body now (PhysicsWorld::bodyState).
struct BodyState {
    float mass = 0.0f;       // kg
    WorldPosition centerOfMass;  // world space
    Vec3 velocity;           // m/s, of the center of mass
    Vec3 angularVelocity;    // rad/s
    bool sleeping = false;   // it came to rest and costs nothing until something touches it
};

class PhysicsWorld {
public:
    enum class Role { Server, Client };
    virtual ~PhysicsWorld() = default;

    virtual Role role() const = 0;

    // Where the client currently shows an entity (interpolated server state).
    using PoseSource = std::function<bool(EntityId, Transform&)>;

    // Match bodies and characters to the components. Picks up what game code changed since the
    // last call (moved / teleported entities, new velocities, edited shapes). `dt` is the time
    // kinematic bodies have to reach a new pose.
    // Client: `pose` places proxies; `predicted` is the one character simulated locally.
    virtual void sync(World& world, float dt, const PoseSource* pose = nullptr, EntityId predicted = kInvalidEntity) = 0;

    // Server: simulate rigid bodies for dt seconds and write Transform / RigidBody.velocity back.
    virtual void step(World& world, float dt) = 0;

    // ---- characters
    virtual bool hasCharacter(EntityId e) const = 0;
    // One movement step. Does not touch the World: the caller writes the returned state where
    // it belongs (the server into Transform / CharacterController, prediction into its history).
    virtual CharacterState moveCharacter(EntityId e, const CharacterController& params, const MoveIntent& intent, float dt) = 0;
    virtual CharacterState characterState(EntityId e) const = 0;
    virtual void setCharacterState(EntityId e, const CharacterState& state) = 0;
    // Server: store a character's state in its components (and remember it as "ours", so
    // changes made later by game code are recognized as teleports / knockback).
    virtual void writeCharacter(World& world, EntityId e, const CharacterState& state, Vec3 move) = 0;

    // ---- queries and forces
    // layerMask: bit n = collision layer n (Project Settings > Physics > Layers); zones are never hit.
    virtual bool raycast(const WorldPosition& origin, Vec3 direction, float maxDistance, RaycastHit& hit, EntityId ignore = kInvalidEntity,
                         uint32_t layerMask = ~0u) const = 0;
    // Entities whose colliders overlap a sphere / a box (zones never; bodies of characters on the server,
    // not the predicted character on a client), each once, by entity id. Writes up to `capacity` into
    // `out` and returns how many it wrote.
    virtual size_t overlapSphere(const WorldPosition& center, float radius, EntityId* out, size_t capacity, EntityId ignore = kInvalidEntity,
                                 uint32_t layerMask = ~0u) const = 0;
    virtual size_t overlapBox(const WorldPosition& center, Vec3 halfExtents, Quat rotation, EntityId* out, size_t capacity, EntityId ignore = kInvalidEntity,
                              uint32_t layerMask = ~0u) const = 0;
    // A sphere moved along a ray: the first collider it touches. hit.point is the contact point,
    // hit.distance how far the sphere's center moved (0 = it started touching something).
    virtual bool sphereCast(const WorldPosition& origin, float radius, Vec3 direction, float maxDistance, RaycastHit& hit, EntityId ignore = kInvalidEntity,
                            uint32_t layerMask = ~0u) const = 0;
    // Every collider a ray goes through, each entity once (where the ray enters it), nearest first. Writes up to `capacity`
    // hits and returns how many it wrote.
    virtual size_t raycastAll(const WorldPosition& /*origin*/, Vec3 /*direction*/, float /*maxDistance*/, RaycastHit* /*out*/, size_t /*capacity*/,
                              EntityId /*ignore*/ = kInvalidEntity, uint32_t /*layerMask*/ = ~0u) const {
        return 0;
    }
    // A collider's shape (Collider: shape, sizes, center, mesh; as an entity at `position` would have it) moved along a ray: what it
    // touches, each entity once, nearest first (capacity 1: only the first). Hits as in sphereCast. A mesh moves as its convex hull.
    virtual size_t castCollider(const Collider& /*shape*/, const WorldPosition& /*position*/, Quat /*rotation*/, Vec3 /*direction*/, float /*maxDistance*/,
                                RaycastHit* /*out*/, size_t /*capacity*/, EntityId /*ignore*/ = kInvalidEntity, uint32_t /*layerMask*/ = ~0u) const {
        return 0;
    }
    // Entities that overlap a collider's shape, as overlapSphere.
    virtual size_t overlapCollider(const Collider& /*shape*/, const WorldPosition& /*position*/, Quat /*rotation*/, EntityId* /*out*/, size_t /*capacity*/,
                                   EntityId /*ignore*/ = kInvalidEntity, uint32_t /*layerMask*/ = ~0u) const {
        return 0;
    }
    virtual void addImpulse(EntityId e, Vec3 impulse) = 0;  // push(e, Impulse, impulse)
    // Server: pushes a dynamic body, at a point in world space (Force, Impulse; null: at its center of mass). Applied when the
    // next step begins, so an entity made in the same tick can be pushed right away. Thread safe.
    virtual void push(EntityId /*e*/, BodyPush /*kind*/, Vec3 /*value*/, const WorldPosition* /*point*/ = nullptr) {}
    // Server: pushes every dynamic body within `radius` away from `center`: `impulse` (N·s) there, less with the distance and
    // nothing at the edge. `lift` (0..1) turns the push upwards.
    virtual void explode(const WorldPosition& /*center*/, float /*radius*/, float /*impulse*/, float /*lift*/ = 0.0f, EntityId /*ignore*/ = kInvalidEntity,
                         uint32_t /*layerMask*/ = ~0u) {}
    // Server: puts a dynamic body to sleep where it is, or wakes it up, when the next step begins.
    virtual void setSleeping(EntityId /*e*/, bool /*sleeping*/) {}
    // Server: a dynamic body as the simulation has it. False: no such body (yet).
    virtual bool bodyState(EntityId /*e*/, BodyState& /*out*/) const { return false; }

    // ---- vehicles (VehicleComponents.h). Server: part of step(). Client: only the ones it predicts are simulated, by
    // beginVehicleSteps(), any number of stepVehicles(), endVehicleSteps(); what they run into is there as the client sees it.
    virtual bool hasVehicle(EntityId /*e*/) const { return false; }
    // How many simulation steps step(dt) makes.
    virtual int simulationSteps(float /*dt*/) const { return 1; }
    // The controls of each simulation step of the next step() / stepVehicles() (fewer: the last ones go on). Without a
    // call: the ones in the Vehicle component.
    virtual void setVehicleControls(EntityId /*e*/, std::span<const VehicleControls> /*steps*/) {}
    virtual bool vehicleSnapshot(EntityId /*e*/, VehicleSnapshot& /*out*/) const { return false; }
    virtual void setVehicleSnapshot(EntityId /*e*/, const VehicleSnapshot& /*state*/) {}
    // Client: the vehicles to simulate here, from the next sync() on.
    virtual void predictVehicles(std::span<const EntityId> /*vehicles*/) {}
    virtual void beginVehicleSteps(World& /*world*/) {}
    virtual void stepVehicles(float /*dt*/) {}
    virtual void endVehicleSteps() {}
    // Client: turns, steers and springs the wheels of every vehicle, as `pose` shows it (call once a frame). Predicted
    // ones: `alpha` between the last two steps.
    virtual void showVehicles(World& /*world*/, float /*dt*/, const PoseSource& /*pose*/, float /*alpha*/) {}

    virtual size_t bodyCount() const = 0;
    virtual size_t characterCount() const = 0;
};

// Fixed step of player movement commands (client prediction and the server use the same).
inline constexpr float kCommandRate = 60.0f;
inline constexpr float kCommandDt = 1.0f / kCommandRate;

}  // namespace me
