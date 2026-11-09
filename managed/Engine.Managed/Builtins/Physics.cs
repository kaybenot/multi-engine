using System.Numerics;

namespace MultiEngine;

// Physics components. Built into the engine (C++: engine/include/me/world/Builtins.h, same
// names and memory layout) and simulated by Jolt Physics. Add them in the editor or from code.

public enum ColliderShape : uint { Box = 0, Sphere = 1, Capsule = 2 }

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
    [Sync(SyncMode.Reliable)] public uint Shape;       // ColliderShape
    [Sync(SyncMode.Reliable)] public Vector3 Size;     // Box: full size
    [Sync(SyncMode.Reliable)] public float Radius;     // Sphere, Capsule
    [Sync(SyncMode.Reliable)] public float Height;     // Capsule: total height
    [Sync(SyncMode.Reliable)] public Vector3 Center;   // offset from the entity origin

    public ColliderShape ShapeType { readonly get => (ColliderShape)Shape; set => Shape = (uint)value; }

    public Collider()
    {
        Shape = 0;
        Size = Vector3.One;
        Radius = 0.5f;
        Height = 2f;
        Center = new Vector3(0, 0.5f, 0);
    }

    public static Collider Box(Vector3 size) => new() { ShapeType = ColliderShape.Box, Size = size, Center = new Vector3(0, size.Y * 0.5f, 0) };
    public static Collider Sphere(float radius) => new() { ShapeType = ColliderShape.Sphere, Radius = radius, Center = new Vector3(0, radius, 0) };
    public static Collider Capsule(float radius, float height) =>
        new() { ShapeType = ColliderShape.Capsule, Radius = radius, Height = height, Center = new Vector3(0, height * 0.5f, 0) };
}

/// <summary>Makes a Collider move: kinematic (driven by code) or dynamic (simulated on the server).</summary>
[Component("MultiEngine.RigidBody")]
public partial struct RigidBody : IComponent
{
    [Sync(SyncMode.Reliable)] public uint Motion;     // BodyMotion
    public float Mass;                                // kg; 0 = from the shape's volume
    public float Friction;
    public float Restitution;                         // bounciness 0..1
    public float LinearDamping;
    public float AngularDamping;
    public float GravityScale;
    public uint LockRotation;                         // 1 = stays upright
    /// <summary>m/s. Kept up to date by the server; assign it to throw / push the body.</summary>
    public Vector3 Velocity;

    public BodyMotion MotionType { readonly get => (BodyMotion)Motion; set => Motion = (uint)value; }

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
    [Sync(SyncMode.Reliable)] public float Radius;
    [Sync(SyncMode.Reliable)] public float Height;
    [Sync(SyncMode.Reliable)] public float MoveSpeed;     // m/s
    [Sync(SyncMode.Reliable)] public float JumpSpeed;     // m/s; 0 = cannot jump
    [Sync(SyncMode.Reliable)] public float MaxSlope;      // radians
    [Sync(SyncMode.Reliable)] public float StepHeight;
    [Sync(SyncMode.Reliable)] public float GravityScale;
    [Sync(SyncMode.Reliable)] public float AirControl;    // 0..1
    /// <summary>Wanted direction (length 0..1). NPCs: set it. Players: the last input.</summary>
    public Vector3 Move;
    /// <summary>Current velocity. Assign it for knockback / launch pads (server).</summary>
    public Vector3 Velocity;
    public uint Grounded;

    public readonly bool IsGrounded => Grounded != 0;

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

/// <summary>Replicated to every client regardless of distance (terrain, huge colliders). Use sparingly.</summary>
[Component("MultiEngine.AlwaysRelevant")]
public partial struct AlwaysRelevant : IComponent
{
    public byte Reserved;
}
