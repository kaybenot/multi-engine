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
    // An entity this one never collides with, whose queries skip it too (their `ignore`): the character a ragdoll's
    // part, a shield or a held weapon belongs to. kInvalidEntity: none.
    EntityId ignore = kInvalidEntity;
    // 1 (with `ignore`): collides only with the colliders that ignore the same entity, and no query or zone finds it. The
    // animated body that a limp arm lies against.
    uint32_t internal = 0;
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
    // kg·m²; > 0: at least as hard to turn about every axis. Thin bodies in a chain (a rope's links, a ragdoll's limbs) spin
    // about their own line with almost no resistance, which makes stiff joints shake; this calms them.
    float minInertia = 0.0f;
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
// the server only (clients see the results through Transform). One Joint per entity: a chain is one joint
// per link, each pointing to the previous link. Several joints on one body (a ragdoll's pelvis, a gear on its
// axle) sit on entities of their own whose `body` names it.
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
    Cone = 5,      // ball and socket whose `axis` swings within a cone and twists within limits (ragdoll shoulders, hips, necks)
    SixDof = 6,    // six degrees of freedom: each move along / turn around the frame's axes locked, limited or free
    Gear = 7,      // couples the turning of two hinged bodies (gears, belts): needs a Hinge on each body
    Pulley = 8,    // a rope over two fixed points: one side gets longer as the other gets shorter (lifts, counterweights)
    RackAndPinion = 9,  // couples the turning of a hinged body (the pinion) with the sliding of another (the rack): steering, gates, lifts
    Path = 10,     // `anchor` stays on the curve of a Spline (`spline`): mine carts, lifts, cable cars, roller coasters
};
// Path: how the body turns as it goes along the curve. "Its place" is how it stands to the curve when the joint is made,
// or, with `normal` given, `axis` along the curve and `normal` up.
enum class PathTurn : uint32_t {
    Follow = 0,  // turns with the curve (carts, trains, roller coasters)
    Free = 1,    // turns as it likes around `anchor` (a crate on a cable)
    Keep = 2,    // does not turn at all (platforms, paternosters)
    Roll = 3,    // follows the curve, free to roll around its direction (a cart that can tip over sideways)
    Yaw = 4,     // stays upright on the curve, free to turn around its up (a swivel)
    Pitch = 5,   // follows its bends, free to swing around the sideways axis (a cable car's cabin hanging from the cable)
};
enum class JointMotor : uint32_t {
    Off = 0,
    Velocity = 1,  // Hinge: rad/s, Slider, Path: m/s
    Position = 2,  // Hinge: rad, Slider: m (from the start pose; within the limits), Path: m from the start of the curve
    // Cone, SixDof: Velocity turns (and moves) at motorAngularVelocity / motorVelocity, Position goes to motorRotation /
    // motorPosition and holds it there.
};

struct Joint {
    uint32_t type = 1;                  // JointKind
    EntityId connected = kInvalidEntity;  // the other body; kInvalidEntity = the world (fixed in place)
    Vec3 anchor;                        // where it joins, in this entity's space (Pulley: where its rope is tied)
    Vec3 axis{0.0f, 1.0f, 0.0f};        // Hinge: turning axis, Slider: sliding direction, Cone: the twist axis (the bone),
                                        // SixDof: the X axis (this entity's space)
    Vec3 connectedAnchor;               // Distance, Pulley: the point on the connected body (its space; world space without one)
    uint32_t limits = 0;                // 1 = limitMin .. limitMax apply (Path: m from the start of the curve)
    float limitMin = 0.0f;              // Hinge, Cone (twist): rad (-pi .. 0), Slider: m (<= 0), Distance, Pulley: m
    float limitMax = 0.0f;              // Hinge, Cone (twist): rad (0 .. pi), Slider: m (>= 0), Distance, Pulley: m
    float spring = 0.0f;                // Hz: 0 = hard limits; > 0 = the limits (Distance: the length) are a spring
    float damping = 0.5f;               // of the spring: 0 = keeps bouncing, 1 = no overshoot
    uint32_t motor = 0;                 // JointMotor (Hinge, Slider, Cone, SixDof, Path)
    float motorTarget = 0.0f;           // Hinge, Slider, Path: velocity or position, see JointMotor
    float motorStrength = 1000.0f;      // max torque (N·m: Hinge, Cone) / force (N: Slider, Path, SixDof's moves); 0 = the motor does nothing
    float friction = 0.0f;              // torque (N·m) / force (N) that resists movement while the motor is off
    float breakForce = 0.0f;            // N: the joint breaks above it; 0 = never
    float breakTorque = 0.0f;           // N·m: the same for turning (not Point, Distance, Pulley); 0 = never
    uint32_t collideConnected = 0;      // 1 = the two bodies still collide with each other
    uint32_t broken = 0;                // 1 = broke (written by the server); set back to 0 to join again where they are
    float position = 0.0f;              // written by the server: Hinge angle (rad), Slider position (m), Distance / Pulley length (m),
                                        // Path: m from the start of the curve
    // the body the joint moves: kInvalidEntity = this entity's own; another entity's = one more joint on that body
    // (anchor, axis and normal are then in that entity's space)
    EntityId body = kInvalidEntity;
    Vec3 normal;                        // a direction across `axis` (0 = any): Path: see PathTurn; Cone: what coneAngle swings towards; SixDof: the Y axis
    float coneAngle = 0.5f;             // Cone: how far `axis` may swing towards `normal` (rad, 0 .. pi)
    float coneAngle2 = 0.5f;            // Cone: the same towards axis x normal; twist: limitMin .. limitMax when limits = 1
    float ratio = 1.0f;                 // Gear: the connected body turns -ratio times as far; Pulley: see `pulleyPoint`;
                                        // RackAndPinion: meters the slider moves per radian of the hinge (the pinion's radius)
    Vec3 pulleyPoint;                   // Pulley: the world point the rope from `anchor` runs over; the rope's length is
    Vec3 connectedPulleyPoint;          //   |anchor - pulleyPoint| + ratio * |connectedAnchor - connectedPulleyPoint|
    Vec3 linearMin, linearMax;          // SixDof: meters along axis, normal, axis x normal (min = max: locked)
    Vec3 angularMin, angularMax;        // SixDof: radians around them (x: -pi .. pi; y, z: -pi .. pi)
    uint32_t freeAxes = 0;              // SixDof: bits 0..2 move freely along x, y, z; bits 3..5 turn freely around them
    // ---- motors of a cone and of six degrees of freedom (a ragdoll that holds a pose, a hand carrying something)
    Quat motorRotation;                 // Position: the turn from the start pose to hold, about this entity's own axes
    Vec3 motorAngularVelocity;          // rad/s around the frame's axes (Cone: axis, normal, axis x normal). Position: how fast the target turns
    Vec3 motorPosition;                 // SixDof, Position: meters along the frame's axes from the start pose
    Vec3 motorVelocity;                 // SixDof: m/s along them. Position: how fast the target moves
    float motorTorque = 1000.0f;        // SixDof: max torque (N·m) of its turns (motorStrength is the force of its moves)
    uint32_t motorAxes = 0x3F;          // SixDof: the axes the motor drives, bits as in freeAxes
    float motorFrequency = 2.0f;        // Hz, Position (every motor): how stiffly it goes to its target
    float motorDamping = 1.0f;          // of that: 0 = keeps swinging around the target, 1 = no overshoot
    // The start pose given instead of taken from where the bodies stand when the joint is made: 1 = angles are 0 where
    // this entity's rotation is the connected body's * `reference` (the world: `reference`). Limits of a ragdoll are
    // measured from the model's rest pose whatever pose it starts in.
    uint32_t hasReference = 0;
    Quat reference;
    // How many times per step the solver works on this joint; 0 = as on every other. Long chains of joints with strong motors
    // need more (20 for a ragdoll) or they shake.
    uint32_t iterations = 0;
    // ---- a joint on a path
    EntityId spline = kInvalidEntity;   // Path: the entity with the Spline. The curve stands in the world where that entity is, or
                                        // moves with the connected body (which may be the same entity: rails on a ship)
    uint32_t pathTurn = 0;              // Path: PathTurn
    // ---- every joint
    // A position motor of a hinge, a slider or a path goes to its target at most this fast (rad/s, m/s); 0 = as fast as its strength allows.
    float motorSpeed = 0.0f;
    uint32_t disabled = 0;              // 1 = holds nothing for now; back to 0: joins again with the same start pose (a clutch, a magnet)
    uint32_t priority = 0;              // joints with a higher one are solved last, so they give way least when joints disagree
    uint32_t positionIterations = 0;    // like `iterations`, for the pass that pulls drifted bodies together again (long bridges); 0 = as on every other (Path: 8)
    float force = 0.0f;                 // written by the server: N the joint holds now (compare with breakForce: creaking before it breaks)
    float torque = 0.0f;                // written by the server: N·m
};

// A smooth curve through points: what a Path joint moves along. Points are in the entity's space (its Transform, scale
// included), so moving the entity moves the whole curve. SplineCurve (me/physics/SplineCurve.h) evaluates it.
struct SplinePoint {
    Vec3 position;
    float roll = 0.0f;  // rad: how the curve banks here, to the right when looking along it
};
inline constexpr uint32_t kSplinePoints = 32;  // points in one component; `next` adds more, without a limit
struct Spline {
    uint32_t count = 2;                 // points used
    uint32_t closed = 0;                // 1 = the last point is joined to the first
    // Which way is up along the curve. 0: as close to the entity's Y as the curve allows (rails, roads, cables). 1: carried along
    // the curve without twisting, so it goes over the top of a loop upside down (roller coasters).
    uint32_t carryUp = 0;
    EntityId next = kInvalidEntity;     // another Spline whose points continue this one (in this entity's space; its other fields are not used)
    SplinePoint points[kSplinePoints] = {{{0.0f, 0.0f, 0.0f}, 0.0f}, {{0.0f, 0.0f, -10.0f}, 0.0f}};
};
inline constexpr const char* kSplineName = "MultiEngine.Spline";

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
