using System.Numerics;

namespace MultiEngine;

// Physics components of package me.physics (C++: packages/me.physics/include/me/physics/
// PhysicsComponents.h, same names and memory layout), simulated by Jolt Physics. Add them in the
// editor or from code.

/// <summary>Shape of a <see cref="Collider"/>.</summary>
public enum ColliderShape : uint
{
    /// <summary>A box of <see cref="Collider.Size"/> (full size along X, Y, Z).</summary>
    Box = 0,
    /// <summary>A sphere of <see cref="Collider.Radius"/>.</summary>
    Sphere = 1,
    /// <summary>An upright capsule of <see cref="Collider.Radius"/> and total <see cref="Collider.Height"/>.</summary>
    Capsule = 2,
    /// <summary>
    /// The triangles of a model (<see cref="Collider.Mesh"/>, or the entity's Model): stairs, ramps,
    /// level geometry. Exact for static colliders; dynamic bodies collide with its convex hull.
    /// </summary>
    Mesh = 3,
}

/// <summary>How a <see cref="RigidBody"/> moves.</summary>
public enum BodyMotion : uint
{
    /// <summary>Never moves (walls, ground, trees).</summary>
    Static = 0,
    /// <summary>Moved by game code through its Transform (doors, platforms); pushes dynamic bodies.</summary>
    Kinematic = 1,
    /// <summary>Simulated: falls, collides, can be pushed.</summary>
    Dynamic = 2,
}

/// <summary>
/// Collision shape. Without a RigidBody the entity is static. Sizes are multiplied by
/// Transform.Scale. Replicated: clients collide against the same shapes when they predict.
/// </summary>
[Component("MultiEngine.Collider")]
public partial struct Collider : IComponent
{
    /// <summary>The shape as a number (a <see cref="ColliderShape"/>); use <see cref="ShapeType"/> in code.</summary>
    [Sync(SyncMode.Reliable)] public uint Shape;
    /// <summary>Box: full size along X, Y and Z, in meters (before Transform.Scale).</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Size;
    /// <summary>Sphere and capsule: radius in meters.</summary>
    [Sync(SyncMode.Reliable)] public float Radius;
    /// <summary>Capsule: total height in meters, including both rounded ends.</summary>
    [Sync(SyncMode.Reliable)] public float Height;
    /// <summary>Offset of the shape's center from the entity's origin (the defaults put the shape on the ground). Not used by meshes.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Center;
    /// <summary>Mesh: the model whose triangles collide; none = the entity's Model.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Mesh;

    /// <summary>The shape, typed.</summary>
    public ColliderShape ShapeType { readonly get => (ColliderShape)Shape; set => Shape = (uint)value; }

    /// <summary>A 1 m box standing on the entity's origin.</summary>
    public Collider()
    {
        Shape = 0;
        Size = Vector3.One;
        Radius = 0.5f;
        Height = 2f;
        Center = new Vector3(0, 0.5f, 0);
        Mesh = default;
    }

    /// <summary>A box standing on the entity's origin.</summary>
    /// <param name="size">Full size along X, Y and Z, in meters.</param>
    /// <example>
    /// <code>
    /// World.Add(crate, Collider.Box(new Vector3(1, 1, 1)));
    /// </code>
    /// </example>
    public static Collider Box(Vector3 size) => new() { ShapeType = ColliderShape.Box, Size = size, Center = new Vector3(0, size.Y * 0.5f, 0) };

    /// <summary>A sphere resting on the entity's origin.</summary>
    /// <param name="radius">Radius in meters.</param>
    public static Collider Sphere(float radius) => new() { ShapeType = ColliderShape.Sphere, Radius = radius, Center = new Vector3(0, radius, 0) };

    /// <summary>The triangles of a model (level geometry). Static entities collide exactly; dynamic ones with the convex hull.</summary>
    /// <param name="mesh">The model; none = the entity's own Model.</param>
    /// <example>
    /// <code>
    /// World.Add(stairs, Collider.FromMesh());   // collides like its Model looks
    /// </code>
    /// </example>
    public static Collider FromMesh(AssetRef mesh = default) => new() { ShapeType = ColliderShape.Mesh, Mesh = mesh, Center = Vector3.Zero };

    /// <summary>An upright capsule standing on the entity's origin (characters, pillars).</summary>
    /// <param name="radius">Radius in meters.</param>
    /// <param name="height">Total height in meters, including the rounded ends.</param>
    public static Collider Capsule(float radius, float height) =>
        new() { ShapeType = ColliderShape.Capsule, Radius = radius, Height = height, Center = new Vector3(0, height * 0.5f, 0) };
}

/// <summary>Makes a Collider move: kinematic (driven by code) or dynamic (simulated on the server).</summary>
[Component("MultiEngine.RigidBody")]
public partial struct RigidBody : IComponent
{
    /// <summary>How the body moves, as a number (a <see cref="BodyMotion"/>); use <see cref="MotionType"/> in code.</summary>
    [Sync(SyncMode.Reliable)] public uint Motion;
    /// <summary>Mass in kg; 0 = computed from the shape's volume.</summary>
    public float Mass;
    /// <summary>Friction coefficient (0 = ice, 0.5 = default, 1 = rubber).</summary>
    public float Friction;
    /// <summary>Bounciness, 0 (none) to 1 (keeps all its speed).</summary>
    public float Restitution;
    /// <summary>How quickly the body slows down on its own (air resistance), per second.</summary>
    public float LinearDamping;
    /// <summary>How quickly the body stops spinning on its own, per second.</summary>
    public float AngularDamping;
    /// <summary>Multiplier of the world's gravity (0 = floats, 1 = normal).</summary>
    public float GravityScale;
    /// <summary>1 = the body never tips over (keeps standing upright), 0 = it rotates freely.</summary>
    public uint LockRotation;
    /// <summary>m/s. Kept up to date by the server; assign it to throw / push the body.</summary>
    public Vector3 Velocity;

    /// <summary>How the body moves, typed.</summary>
    public BodyMotion MotionType { readonly get => (BodyMotion)Motion; set => Motion = (uint)value; }

    /// <summary>A dynamic body with default friction and damping, mass from its shape.</summary>
    public RigidBody()
    {
        Motion = (uint)BodyMotion.Dynamic;
        Mass = 0;
        Friction = 0.5f;
        Restitution = 0;
        LinearDamping = 0.05f;
        AngularDamping = 0.05f;
        GravityScale = 1;
        LockRotation = 0;
        Velocity = default;
    }
}

/// <summary>
/// A walking character: slopes, steps, gravity, jumping, collisions. Players: the owning client
/// calls <c>Net.SetMoveIntent</c> and the engine predicts the movement immediately; the server
/// runs the same steps and corrects the client if needed. NPCs (no owner): set <see cref="Move"/>
/// on the server.
/// </summary>
[Component("MultiEngine.CharacterController")]
public partial struct CharacterController : IComponent
{
    /// <summary>Radius of the character's capsule, in meters.</summary>
    [Sync(SyncMode.Reliable)] public float Radius;
    /// <summary>Total height of the character's capsule, in meters.</summary>
    [Sync(SyncMode.Reliable)] public float Height;
    /// <summary>Walking speed in m/s at full input.</summary>
    [Sync(SyncMode.Reliable)] public float MoveSpeed;
    /// <summary>Upward speed of a jump in m/s; 0 = cannot jump.</summary>
    [Sync(SyncMode.Reliable)] public float JumpSpeed;
    /// <summary>Steepest walkable slope, in radians (0.87 ≈ 50°).</summary>
    [Sync(SyncMode.Reliable)] public float MaxSlope;
    /// <summary>Highest step (stairs, curbs) climbed without jumping, in meters.</summary>
    [Sync(SyncMode.Reliable)] public float StepHeight;
    /// <summary>Multiplier of the world's gravity.</summary>
    [Sync(SyncMode.Reliable)] public float GravityScale;
    /// <summary>How much the direction can still be changed in the air, 0 (none) to 1 (full).</summary>
    [Sync(SyncMode.Reliable)] public float AirControl;
    /// <summary>Wanted direction (length 0..1). NPCs: set it. Players: the last input.</summary>
    public Vector3 Move;
    /// <summary>Current velocity. Assign it for knockback / launch pads (server).</summary>
    public Vector3 Velocity;
    /// <summary>1 while standing on the ground (set by the engine); see <see cref="IsGrounded"/>.</summary>
    public uint Grounded;

    /// <summary>True while the character stands on the ground (can jump).</summary>
    public readonly bool IsGrounded => Grounded != 0;

    /// <summary>A human-sized character (0.4 m radius, 1.8 m tall, 6 m/s).</summary>
    public CharacterController()
    {
        Radius = 0.4f;
        Height = 1.8f;
        MoveSpeed = 6f;
        JumpSpeed = 6f;
        MaxSlope = 0.87f;
        StepHeight = 0.35f;
        GravityScale = 1f;
        AirControl = 0.3f;
        Move = default;
        Velocity = default;
        Grounded = 0;
    }
}
