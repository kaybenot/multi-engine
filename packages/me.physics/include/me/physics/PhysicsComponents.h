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
};

inline constexpr const char* kColliderName = "MultiEngine.Collider";
inline constexpr const char* kRigidBodyName = "MultiEngine.RigidBody";
inline constexpr const char* kCharacterControllerName = "MultiEngine.CharacterController";

}  // namespace me
