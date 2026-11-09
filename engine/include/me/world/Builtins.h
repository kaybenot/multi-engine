#pragma once
#include <cstdint>

#include "me/core/Types.h"
#include "me/world/ComponentRegistry.h"

namespace me {

// Engine-level components. C# mirrors them in Engine.Managed/Builtins (MultiEngine.Transform,
// MultiEngine.Model, MultiEngine.Collider, ...) with the same names and memory layout.

// Placement in the world. Interest management uses `position`; clients interpolate
// position/yaw between snapshots. pitch/roll/scale change rarely, so they go reliably.
struct Transform {
    Vec3 position;
    float yaw = 0.0f;    // radians, around +Y
    float pitch = 0.0f;  // radians, around +X (applied after yaw)
    float roll = 0.0f;   // radians, around +Z
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

// What to draw for an entity: a mesh imported from the project's Assets (by asset id).
struct Model {
    uint64_t mesh = 0;           // AssetId of a model file; 0 = placeholder cube
    uint32_t tint = 0xFFFFFFFF;  // RGBA8 multiplied with the mesh colors
    uint32_t flags = 0;
};

// Marker: the entity exists only on the server (spawners, player starts, triggers, ...).
// It keeps its Transform for the editor, but is never sent to clients.
struct ServerOnly {
    uint8_t reserved = 0;
};

// Editor/debug name. Never sent to clients.
struct Name {
    char text[48] = {};
};

// ---------------------------------------------------------------- physics (Jolt)
// An entity with a Collider takes part in physics. Without a RigidBody it is static (walls,
// ground, trees); with one it is Kinematic (moved by game code) or Dynamic (simulated).
// Characters (players, NPCs) use CharacterController instead of RigidBody.
// Colliders are replicated: clients need the world's shapes to predict their own character.

enum class ColliderShape : uint32_t { Box = 0, Sphere = 1, Capsule = 2 };

struct Collider {
    uint32_t shape = 0;           // ColliderShape
    Vec3 size{1.0f, 1.0f, 1.0f};  // Box: full size (multiplied by Transform.scale)
    float radius = 0.5f;          // Sphere / Capsule
    float height = 2.0f;          // Capsule: total height, caps included
    Vec3 center{0.0f, 0.5f, 0.0f};  // offset from the entity origin (models stand on y = 0)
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

// A walking character (Jolt CharacterVirtual): slopes, steps, gravity, jumping. The owning
// client predicts its own character from its inputs; the server checks and corrects it.
// Characters without an owner (NPCs) walk in the direction game code puts in `move`.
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
};

// Marker: replicated to every client regardless of distance (terrain, huge static colliders,
// global objects). Use sparingly: these entities cost bandwidth for everyone.
struct AlwaysRelevant {
    uint8_t reserved = 0;
};

inline constexpr const char* kTransformName = "MultiEngine.Transform";
inline constexpr const char* kModelName = "MultiEngine.Model";
inline constexpr const char* kNameName = "MultiEngine.Name";
inline constexpr const char* kServerOnlyName = "MultiEngine.ServerOnly";
inline constexpr const char* kColliderName = "MultiEngine.Collider";
inline constexpr const char* kRigidBodyName = "MultiEngine.RigidBody";
inline constexpr const char* kCharacterControllerName = "MultiEngine.CharacterController";
inline constexpr const char* kAlwaysRelevantName = "MultiEngine.AlwaysRelevant";

// World bounds used for position quantization: +/- 16 km, 24 bits per axis (~2 mm).
inline constexpr float kWorldExtent = 16384.0f;

void registerBuiltins(ComponentRegistry& registry);

}  // namespace me
