#pragma once
// Physics for one World, on top of Jolt Physics (https://github.com/jrouwe/JoltPhysics).
//
// ECS stays the source of truth: entities describe what they are with components (Collider,
// RigidBody, CharacterController) and Transform; sync() creates, updates and removes Jolt
// bodies to match, step() simulates and writes the results back into the components.
// Nothing outside this file sees Jolt types.
//
// Two roles:
//  - Server: everything is simulated. Characters are Jolt CharacterVirtual (+ an inner body so
//    rigid bodies collide with them), moved per input command with moveCharacter().
//  - Client: nothing is simulated. Bodies are static / kinematic proxies placed where the
//    client sees them; only the client's own character is a real CharacterVirtual, used to
//    predict its movement against the same collision shapes the server has.
#include <functional>
#include <memory>

#include "me/core/Types.h"
#include "me/world/Builtins.h"

namespace me {

class World;

struct RaycastHit {
    EntityId entity = kInvalidEntity;
    Vec3 point;
    Vec3 normal;
    float distance = 0.0f;
};

// What a character wants to do during one movement step.
struct MoveIntent {
    float x = 0.0f;  // wanted direction on the ground (world space), length 0..1
    float z = 0.0f;
    bool jump = false;
};

// Full movement state of a character (what prediction compares and restores).
struct CharacterState {
    Vec3 position;
    Vec3 velocity;
    float yaw = 0.0f;
    bool grounded = false;
};

class PhysicsWorld {
public:
    enum class Role { Server, Client };
    explicit PhysicsWorld(Role role);
    ~PhysicsWorld();
    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    Role role() const;

    // Where the client currently shows an entity (interpolated server state).
    using PoseSource = std::function<bool(EntityId, Transform&)>;

    // Match bodies and characters to the components. Picks up what game code changed since the
    // last call (moved / teleported entities, new velocities, edited shapes). `dt` is the time
    // kinematic bodies have to reach a new pose.
    // Client: `pose` places proxies; `predicted` is the one character simulated locally.
    void sync(World& world, float dt, const PoseSource* pose = nullptr, EntityId predicted = kInvalidEntity);

    // Server: simulate rigid bodies for dt seconds and write Transform / RigidBody.velocity back.
    void step(World& world, float dt);

    // ---- characters
    bool hasCharacter(EntityId e) const;
    // One movement step. Does not touch the World: the caller writes the returned state where
    // it belongs (the server into Transform / CharacterController, prediction into its history).
    CharacterState moveCharacter(EntityId e, const CharacterController& params, const MoveIntent& intent, float dt);
    CharacterState characterState(EntityId e) const;
    void setCharacterState(EntityId e, const CharacterState& state);
    // Server: store a character's state in its components (and remember it as "ours", so
    // changes made later by game code are recognized as teleports / knockback).
    void writeCharacter(World& world, EntityId e, const CharacterState& state, Vec3 move);

    // ---- queries and forces
    bool raycast(Vec3 origin, Vec3 direction, float maxDistance, RaycastHit& hit, EntityId ignore = kInvalidEntity) const;
    void addImpulse(EntityId e, Vec3 impulse);  // dynamic bodies (server)

    size_t bodyCount() const;
    size_t characterCount() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Fixed step of player movement commands (client prediction and the server use the same).
inline constexpr float kCommandRate = 60.0f;
inline constexpr float kCommandDt = 1.0f / kCommandRate;

}  // namespace me
