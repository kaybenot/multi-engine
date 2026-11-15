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
    /// <summary>The shape.</summary>
    [Sync(SyncMode.Reliable)] public ColliderShape Shape;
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
    /// <summary>
    /// 1 = a zone (trigger): nothing collides with it, and dynamic / kinematic bodies and characters
    /// that come in and go out raise <see cref="TriggerEntered"/> / <see cref="TriggerExited"/>.
    /// See <see cref="IsTrigger"/>, <see cref="TriggerBox"/>.
    /// </summary>
    [Sync(SyncMode.Reliable)] public uint Trigger;
    /// <summary>
    /// Collision layer 0..31 (Project Settings > Physics > Layers: names and who collides with whom;
    /// <c>PhysicsLayers.Player</c> is the number of the layer named Player). 0 = Default. A zone on a layer
    /// only reports the layers that collide with it.
    /// </summary>
    [Sync(SyncMode.Reliable)] public uint Layer;

    /// <summary>True for a zone (<see cref="Trigger"/> = 1).</summary>
    public readonly bool IsTrigger => Trigger != 0;

    /// <summary>A 1 m box standing on the entity's origin.</summary>
    public Collider()
    {
        Shape = ColliderShape.Box;
        Size = Vector3.One;
        Radius = 0.5f;
        Height = 2f;
        Center = new Vector3(0, 0.5f, 0);
        Mesh = default;
        Trigger = 0;
        Layer = 0;
    }

    /// <summary>A box zone standing on the entity's origin: reports what comes in and goes out, collides with nothing.</summary>
    /// <param name="size">Full size along X, Y and Z, in meters.</param>
    /// <example>
    /// <code>
    /// World.Add(portal, Collider.TriggerBox(new Vector3(2, 3, 1)));
    /// </code>
    /// </example>
    public static Collider TriggerBox(Vector3 size) => Box(size) with { Trigger = 1 };

    /// <summary>A sphere zone centered on the entity's origin (Center = 0): reports what comes in and goes out.</summary>
    /// <param name="radius">Radius in meters.</param>
    public static Collider TriggerSphere(float radius) => new() { Shape = ColliderShape.Sphere, Radius = radius, Center = Vector3.Zero, Trigger = 1 };

    /// <summary>A box standing on the entity's origin.</summary>
    /// <param name="size">Full size along X, Y and Z, in meters.</param>
    /// <example>
    /// <code>
    /// World.Add(crate, Collider.Box(new Vector3(1, 1, 1)));
    /// </code>
    /// </example>
    public static Collider Box(Vector3 size) => new() { Shape = ColliderShape.Box, Size = size, Center = new Vector3(0, size.Y * 0.5f, 0) };

    /// <summary>A sphere resting on the entity's origin.</summary>
    /// <param name="radius">Radius in meters.</param>
    public static Collider Sphere(float radius) => new() { Shape = ColliderShape.Sphere, Radius = radius, Center = new Vector3(0, radius, 0) };

    /// <summary>The triangles of a model (level geometry). Static entities collide exactly; dynamic ones with the convex hull.</summary>
    /// <param name="mesh">The model; none = the entity's own Model.</param>
    /// <example>
    /// <code>
    /// World.Add(stairs, Collider.FromMesh());   // collides like its Model looks
    /// </code>
    /// </example>
    public static Collider FromMesh(AssetRef mesh = default) => new() { Shape = ColliderShape.Mesh, Mesh = mesh, Center = Vector3.Zero };

    /// <summary>An upright capsule standing on the entity's origin (characters, pillars).</summary>
    /// <param name="radius">Radius in meters.</param>
    /// <param name="height">Total height in meters, including the rounded ends.</param>
    public static Collider Capsule(float radius, float height) =>
        new() { Shape = ColliderShape.Capsule, Radius = radius, Height = height, Center = new Vector3(0, height * 0.5f, 0) };
}

/// <summary>Makes a Collider move: kinematic (driven by code) or dynamic (simulated on the server).</summary>
[Component("MultiEngine.RigidBody")]
public partial struct RigidBody : IComponent
{
    /// <summary>How the body moves.</summary>
    [Sync(SyncMode.Reliable)] public BodyMotion Motion;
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

    /// <summary>A dynamic body with default friction and damping, mass from its shape.</summary>
    public RigidBody()
    {
        Motion = BodyMotion.Dynamic;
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
    /// <summary>Collision layer 0..31, like <see cref="Collider.Layer"/> (e.g. <c>PhysicsLayers.Player</c>).</summary>
    [Sync(SyncMode.Reliable)] public uint Layer;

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
        Layer = 0;
    }
}

/// <summary>
/// A dynamic or kinematic body or a character came into a zone (a <see cref="Collider"/> with
/// <see cref="Collider.Trigger"/> = 1). Server: gameplay (portals, traps, checkpoints), emitted after
/// each physics step. Clients: the same for what that client sees (its own character predicted), for
/// cosmetics only. Order is deterministic: zones by entity, exits before entries, entities in order.
/// Every entry is followed by exactly one <see cref="TriggerExited"/>.
/// </summary>
/// <example>
/// <code>
/// [Handler]
/// void OnTriggerEntered(in TriggerEntered e)
/// {
///     var player = World.OwnerOf(e.Entity);            // the player whose character came in
///     if (player.IsValid &amp;&amp; World.Has&lt;Portal&gt;(e.Trigger))
///         Maps.Transfer(player, MapNames.Dungeon);
/// }
/// </code>
/// </example>
[Event("MultiEngine.TriggerEntered")]
public partial struct TriggerEntered : IEvent
{
    /// <summary>The zone.</summary>
    public EntityId Trigger;
    /// <summary>What came in.</summary>
    public EntityId Entity;
}

/// <summary>
/// Something left a zone (see <see cref="TriggerEntered"/>), or the zone itself was removed.
/// <see cref="Gone"/>: the entity no longer exists in this world (destroyed, moved to another map,
/// out of this client's view), so do not read its components.
/// </summary>
[Event("MultiEngine.TriggerExited")]
public partial struct TriggerExited : IEvent
{
    /// <summary>The zone.</summary>
    public EntityId Trigger;
    /// <summary>What went out.</summary>
    public EntityId Entity;
    /// <summary>True when <see cref="Entity"/> no longer exists here (it did not walk out: it vanished).</summary>
    public bool Gone;
}
