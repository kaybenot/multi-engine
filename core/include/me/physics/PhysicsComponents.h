#pragma once
// Physics components (data only). They belong to the physics package (packages/me.physics),
// which registers them when it is enabled; the definitions are part of the engine API because
// replication (character movement, prediction) and the editor use them.
//
// An entity with a Collider takes part in physics. Without a RigidBody it is static (walls,
// ground, trees); with one it is Kinematic (moved by game code) or Dynamic (simulated).
// Characters (players, NPCs) use CharacterController instead of RigidBody.
// Colliders are replicated: clients need the world's shapes to predict their own character.
#include <cstdint>

#include "me/core/Types.h"

namespace me {

// Mesh: the triangles of a model (its collision file, Library/Imported/<id>.col, written by the
// importers: the modeler's .polymesh files, models imported through assimp). Exact for static
// colliders (level geometry: floors, stairs, ramps); kinematic and dynamic bodies collide with
// the mesh's convex hull.
enum class ColliderShape : uint32_t { Box = 0, Sphere = 1, Capsule = 2, Mesh = 3 };

struct Collider {
    uint32_t shape = 0;           // ColliderShape
    Vec3 size{1.0f, 1.0f, 1.0f};  // Box: full size (multiplied by Transform.scale)
    float radius = 0.5f;          // Sphere / Capsule
    float height = 2.0f;          // Capsule: total height, caps included
    Vec3 center{0.0f, 0.5f, 0.0f};  // offset from the entity origin (models stand on y = 0); not used by Mesh
    uint64_t mesh = 0;            // Mesh: AssetId of the model (0 = the entity's Model)
    // 1 = a zone (trigger): nothing collides with it; the server emits TriggerEntered / TriggerExited
    // when dynamic or kinematic bodies and characters come in and go out (clients too, for what they see).
    uint32_t trigger = 0;
    uint32_t layer = 0;  // collision layer 0..31 (Project Settings > Physics > Layers: names, who collides with whom)
};

enum class BodyMotion : uint32_t { Static = 0, Kinematic = 1, Dynamic = 2 };

struct RigidBody {
    uint32_t motion = 2;          // BodyMotion
    float mass = 0.0f;            // kg; 0 = from the shape's volume
    float friction = 0.5f;
    float restitution = 0.0f;     // bounciness 0..1
    float linearDamping = 0.05f;
    float angularDamping = 0.05f;
    float gravityScale = 1.0f;
    uint32_t lockRotation = 0;    // 1 = stays upright (only turns around Y)
    Vec3 velocity;                // m/s; the server keeps it up to date, write it to push the body
};

// A walking character: slopes, steps, gravity, jumping. The owning client predicts its own
// character from its inputs; the server checks and corrects it. Characters without an owner
// (NPCs) walk in the direction game code puts in `move`.
struct CharacterController {
    float radius = 0.4f;
    float height = 1.8f;
    float moveSpeed = 6.0f;       // m/s
    float jumpSpeed = 6.0f;       // m/s upwards; 0 = cannot jump
    float maxSlope = 0.87f;       // radians (~50 degrees)
    float stepHeight = 0.35f;     // stairs / curbs it walks up
    float gravityScale = 1.0f;
    float airControl = 0.3f;      // 0 = no steering in the air, 1 = full
    Vec3 move;                    // wanted direction (length 0..1). Players: their last input
    Vec3 velocity;                // current velocity; write it for knockback / launch pads
    uint32_t grounded = 0;
    uint32_t layer = 0;  // collision layer 0..31, like Collider.layer
};

// A joint (constraint) connects the body of its entity (Collider + RigidBody) to another body, or to the
// world: a door on a hinge, a drawer on a slider, a lamp on a chain, a crate welded to a cart. Simulated on
// the server only (clients see the results through Transform). One joint per entity; a chain is one joint
// per link, each pointing to the previous link.
//
// The joint is made the first time both bodies exist, from where they stand then: that pose is angle /
// position 0 for limits and motors. Frames are given in this entity's space (anchor, axis), scaled by
// Transform.scale like Collider.center.
// (C#: JointType. Not called that here: me::anim::JointType is a bone limit of package me.animation.)
enum class JointKind : uint32_t {
    Fixed = 0,     // welded: no relative movement (breakable joints, compound objects)
    Hinge = 1,     // turns around `axis` through `anchor` (doors, wheels, levers)
    Slider = 2,    // moves along `axis`, no turning (drawers, elevators, pistons)
    Point = 3,     // ball and socket at `anchor`: turns freely (ragdoll shoulders, hanging lamps)
    Distance = 4,  // keeps `anchor` and `connectedAnchor` apart (ropes, chains, springs)
};
enum class JointMotor : uint32_t {
    Off = 0,
    Velocity = 1,  // Hinge: rad/s, Slider: m/s
    Position = 2,  // Hinge: rad, Slider: m (from the start pose; within the limits)
};

struct Joint {
    uint32_t type = 1;                  // JointKind
    EntityId connected = kInvalidEntity;  // the other body; kInvalidEntity = the world (fixed in place)
    Vec3 anchor;                        // where it joins, in this entity's space
    Vec3 axis{0.0f, 1.0f, 0.0f};        // Hinge: turning axis, Slider: sliding direction (this entity's space)
    Vec3 connectedAnchor;               // Distance: the point on the connected body (its space; world space without one)
    uint32_t limits = 0;                // 1 = limitMin .. limitMax apply
    float limitMin = 0.0f;              // Hinge: rad (-pi .. 0), Slider: m (<= 0), Distance: m
    float limitMax = 0.0f;              // Hinge: rad (0 .. pi), Slider: m (>= 0), Distance: m
    float spring = 0.0f;                // Hz: 0 = hard limits; > 0 = the limits (Distance: the length) are a spring
    float damping = 0.5f;               // of the spring: 0 = keeps bouncing, 1 = no overshoot
    uint32_t motor = 0;                 // JointMotor (Hinge, Slider)
    float motorTarget = 0.0f;           // velocity or position, see JointMotor
    float motorStrength = 1000.0f;      // max torque (N·m, Hinge) / force (N, Slider); 0 = the motor does nothing
    float friction = 0.0f;              // torque (N·m) / force (N) that resists movement while the motor is off
    float breakForce = 0.0f;            // N: the joint breaks above it; 0 = never
    float breakTorque = 0.0f;           // N·m: the same for turning (Fixed, Hinge, Slider); 0 = never
    uint32_t collideConnected = 0;      // 1 = the two bodies still collide with each other
    uint32_t broken = 0;                // 1 = broke (written by the server); set back to 0 to join again where they are
    float position = 0.0f;              // written by the server: Hinge angle (rad), Slider position (m), Distance length (m)
};

// A joint broke (Joint.breakForce / breakTorque exceeded), on the server's EventBus after the physics step.
struct JointBroken {
    EntityId entity = kInvalidEntity;     // the entity with the Joint
    EntityId connected = kInvalidEntity;  // what it was joined to (kInvalidEntity = the world)
};
inline constexpr const char* kJointName = "MultiEngine.Joint";
inline constexpr const char* kJointBrokenName = "MultiEngine.JointBroken";

// Events of zones (Collider.trigger = 1) on the EventBus of the world whose physics found them: the
// server's MapInstance (gameplay) and every client (cosmetics: only what that client sees, its own
// character predicted). Emitted after each physics step, per zone in entity order: exits first, then
// entries, each in entity order. Every entry gets exactly one exit.
struct TriggerEntered {
    EntityId trigger = kInvalidEntity;  // the zone
    EntityId entity = kInvalidEntity;   // what came in (a dynamic / kinematic body or a character)
};
struct TriggerExited {
    EntityId trigger = kInvalidEntity;
    EntityId entity = kInvalidEntity;
    bool gone = false;  // the entity no longer exists in this world (destroyed, moved to another map, out of this client's view)
};
inline constexpr const char* kTriggerEnteredName = "MultiEngine.TriggerEntered";
inline constexpr const char* kTriggerExitedName = "MultiEngine.TriggerExited";

inline constexpr const char* kColliderName = "MultiEngine.Collider";
inline constexpr const char* kRigidBodyName = "MultiEngine.RigidBody";
inline constexpr const char* kCharacterControllerName = "MultiEngine.CharacterController";

}  // namespace me
