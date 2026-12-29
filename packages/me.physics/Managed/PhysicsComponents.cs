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
    /// level geometry. Exact for static and kinematic bodies; dynamic ones collide with its convex hull.
    /// </summary>
    Mesh = 3,
    /// <summary>An upright cylinder of <see cref="Collider.Radius"/> and <see cref="Collider.Height"/>: barrels, wheels, pillars, coins.</summary>
    Cylinder = 4,
    /// <summary>The convex hull of a model (<see cref="Collider.Mesh"/>, or the entity's Model): rocks, props. Cheaper than its triangles.</summary>
    ConvexHull = 5,
    /// <summary>A capsule with <see cref="Collider.Radius"/> at the bottom and <see cref="Collider.TopRadius"/> at the top: limbs, bottles.</summary>
    TaperedCapsule = 6,
    /// <summary>A cylinder with <see cref="Collider.Radius"/> at the bottom and <see cref="Collider.TopRadius"/> at the top (0 = a cone): buckets, traffic cones.</summary>
    TaperedCylinder = 7,
    /// <summary>
    /// Flat ground, <see cref="Collider.Size"/> X by Z: everything below it is solid, so nothing falls through however fast it is.
    /// For static bodies and zones (everything under a height); a body that moves gets a thin box instead.
    /// </summary>
    Plane = 8,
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
/// A body made of several shapes (a car, a table) has more colliders on entities of their own that name it in
/// <see cref="Body"/>: see <see cref="Physics.AddCollider"/>.
/// </summary>
[Component("MultiEngine.Collider")]
public partial struct Collider : IComponent
{
    /// <summary>The shape.</summary>
    [Sync(SyncMode.Reliable)] public ColliderShape Shape;
    /// <summary>Box: full size along X, Y and Z, in meters (before Transform.Scale). Plane: X and Z, how far it reaches.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Size;
    /// <summary>Every round shape: radius in meters (the tapered ones: at the bottom).</summary>
    [Sync(SyncMode.Reliable)] public float Radius;
    /// <summary>Capsule, cylinder and the tapered ones: total height in meters, including rounded ends.</summary>
    [Sync(SyncMode.Reliable)] public float Height;
    /// <summary>Offset of the shape's center from the entity's origin (the defaults put the shape on the ground). Not used by Mesh and ConvexHull.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Center;
    /// <summary>Mesh, ConvexHull: the model that collides; none = the entity's Model.</summary>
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
    /// <summary>
    /// An entity this one never collides with; queries that ignore that entity skip this one too. For what belongs to a
    /// character: the parts of its ragdoll, a shield, a held weapon. None (default) = collides with everyone its layer does.
    /// </summary>
    [Sync(SyncMode.Reliable)] public EntityId Ignore;
    /// <summary>
    /// 1 (together with <see cref="Ignore"/>) = collides only with the colliders that ignore the same entity, and no query or
    /// zone finds it: the animated body that a limp arm lies against.
    /// </summary>
    [Sync(SyncMode.Reliable)] public uint Internal;
    /// <summary>
    /// The shape turned about its center: round shapes stand along Y, a wheel lies on its side (<see cref="Turned"/>).
    /// Not used by Mesh and ConvexHull.
    /// </summary>
    [Sync(SyncMode.Reliable)] public Quaternion Rotation;
    /// <summary>TaperedCapsule, TaperedCylinder: the radius at the top, in meters (0 = a cone).</summary>
    [Sync(SyncMode.Reliable)] public float TopRadius;
    /// <summary>
    /// The entity whose body this shape belongs to: one more shape of that body. None (default) = its own body. Where it sits: at the
    /// place its <see cref="Attachment"/> to the body gives it, else in the body's space (<see cref="Center"/>, <see cref="Rotation"/>).
    /// The body's layer, mass, <see cref="Trigger"/> and <see cref="Ignore"/> count, not the part's; its friction too, unless the part
    /// has a <see cref="PhysicsSurface"/> of its own (tires on a car). Set it to none to break
    /// the part off. See <see cref="OnBody"/>, <see cref="Physics.AddCollider"/>.
    /// </summary>
    [Sync(SyncMode.Reliable)] public EntityId Body;
    /// <summary>
    /// Mesh, ConvexHull: 1 = the shape is made in the background and the body comes a moment later, when it is ready. 0 (default) =
    /// the tick that first sees the collider waits for its shape: milliseconds for a large model, which players see as a hitch. For
    /// level geometry added while the game runs. Where a character or a moving body is right at the shape, the
    /// triangles around it are there at once, so nothing falls through; queries do not see the rest until it is ready
    /// (<see cref="Physics.IsLoaded"/>).
    /// </summary>
    /// <example>
    /// <code>
    /// World.Add(piece, Collider.FromMesh(ground) with { Background = 1 });
    /// </code>
    /// </example>
    [Sync(SyncMode.Reliable)] public uint Background;
    /// <summary>
    /// Mesh: 1 = the ground goes on past the border of this mesh, because another piece of it lies there. Wheels, balls and
    /// characters then cross the seam as if both were one mesh; otherwise the border is a real edge, and what comes fast is thrown up.
    /// Edges inside the mesh (a curb, a ledge) stay as they are. Set it on both pieces. Terrains side by side need nothing.
    /// </summary>
    /// <example>
    /// <code>
    /// World.Add(piece, Collider.FromMesh() with { Seamless = 1 });   // one of many pieces of a road
    /// </code>
    /// </example>
    [Sync(SyncMode.Reliable)] public uint Seamless;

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
        Ignore = default;
        Internal = 0;
        Rotation = Quaternion.Identity;
        TopRadius = 0.25f;
        Body = default;
        Background = 0;
        Seamless = 0;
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

    /// <summary>An upright cylinder standing on the entity's origin (barrels, pillars); <see cref="Turned"/> lays it down (wheels).</summary>
    /// <param name="radius">Radius in meters.</param>
    /// <param name="height">Height in meters.</param>
    /// <example>
    /// <code>
    /// World.Add(barrel, Collider.Cylinder(0.4f, 1f));
    /// // a wheel that rolls forward: its axle along X
    /// World.Add(wheel, Collider.Cylinder(0.35f, 0.2f).Turned(Quaternion.CreateFromAxisAngle(Vector3.UnitZ, MathF.PI / 2)) with { Center = Vector3.Zero });
    /// </code>
    /// </example>
    public static Collider Cylinder(float radius, float height) =>
        new() { Shape = ColliderShape.Cylinder, Radius = radius, Height = height, Center = new Vector3(0, height * 0.5f, 0) };

    /// <summary>A cone standing on the entity's origin, its tip up.</summary>
    /// <param name="radius">Radius at the bottom, in meters.</param>
    /// <param name="height">Height in meters.</param>
    public static Collider Cone(float radius, float height) => TaperedCylinder(radius, 0f, height);

    /// <summary>A cylinder with another radius at the top, standing on the entity's origin (buckets, lampshades).</summary>
    /// <param name="radius">Radius at the bottom, in meters.</param>
    /// <param name="topRadius">Radius at the top, in meters (0 = a cone).</param>
    /// <param name="height">Height in meters.</param>
    public static Collider TaperedCylinder(float radius, float topRadius, float height) =>
        new() { Shape = ColliderShape.TaperedCylinder, Radius = radius, TopRadius = topRadius, Height = height, Center = new Vector3(0, height * 0.5f, 0) };

    /// <summary>A capsule with another radius at the top, standing on the entity's origin (limbs, bottles).</summary>
    /// <param name="radius">Radius of the lower end, in meters.</param>
    /// <param name="topRadius">Radius of the upper end, in meters.</param>
    /// <param name="height">Total height in meters, including the rounded ends.</param>
    public static Collider TaperedCapsule(float radius, float topRadius, float height) =>
        new() { Shape = ColliderShape.TaperedCapsule, Radius = radius, TopRadius = topRadius, Height = height, Center = new Vector3(0, height * 0.5f, 0) };

    /// <summary>The convex hull of a model: rocks and props that need no exact triangles, static or moving.</summary>
    /// <param name="mesh">The model; none = the entity's own Model.</param>
    public static Collider ConvexHull(AssetRef mesh = default) => new() { Shape = ColliderShape.ConvexHull, Mesh = mesh, Center = Vector3.Zero };

    /// <summary>Flat ground through the entity's origin: solid below, so nothing falls through it (static bodies only).</summary>
    /// <param name="size">How far it reaches along X and Z, in meters.</param>
    /// <example>
    /// <code>
    /// World.Add(ground, Collider.Plane(2000f));
    /// World.Add(abyss, Collider.Plane(2000f) with { Trigger = 1 });   // a zone: whatever fell below this height
    /// </code>
    /// </example>
    public static Collider Plane(float size) => new() { Shape = ColliderShape.Plane, Size = new Vector3(size, 1f, size), Center = Vector3.Zero };

    /// <summary>The same shape turned about its center (<see cref="Rotation"/>).</summary>
    /// <param name="rotation">The turn, on top of the one it has.</param>
    public readonly Collider Turned(Quaternion rotation) => this with { Rotation = Quaternion.Normalize(rotation * (Rotation == default ? Quaternion.Identity : Rotation)) };

    /// <summary>The same shape as one more shape of another entity's body (<see cref="Body"/>).</summary>
    /// <param name="body">The entity whose body it belongs to.</param>
    public readonly Collider OnBody(EntityId body) => this with { Body = body };
}

/// <summary>Makes a Collider move: kinematic (driven by code) or dynamic (simulated on the server).</summary>
[Component("MultiEngine.RigidBody")]
public partial struct RigidBody : IComponent
{
    /// <summary>How the body moves.</summary>
    [Sync(SyncMode.Reliable)] public BodyMotion Motion;
    /// <summary>Mass in kg; 0 = computed from the shape's volume.</summary>
    [Sync(SyncMode.Reliable)] public float Mass;
    /// <summary>Friction coefficient (0 = ice, 0.5 = default, 1 = rubber).</summary>
    [Sync(SyncMode.Reliable)] public float Friction;
    /// <summary>Bounciness, 0 (none) to 1 (keeps all its speed).</summary>
    [Sync(SyncMode.Reliable)] public float Restitution;
    /// <summary>How quickly the body slows down on its own (air resistance), per second.</summary>
    [Sync(SyncMode.Reliable)] public float LinearDamping;
    /// <summary>How quickly the body stops spinning on its own, per second.</summary>
    [Sync(SyncMode.Reliable)] public float AngularDamping;
    /// <summary>Multiplier of the world's gravity (0 = floats, 1 = normal).</summary>
    [Sync(SyncMode.Reliable)] public float GravityScale;
    /// <summary>1 = the body never tips over (keeps standing upright), 0 = it rotates freely.</summary>
    [Sync(SyncMode.Reliable)] public uint LockRotation;
    /// <summary>m/s. Kept up to date by the server; assign it to throw / push the body.</summary>
    public Vector3 Velocity;
    /// <summary>
    /// kg·m²; above 0, the body is at least this hard to turn about every axis. Thin bodies in a chain (the links of a rope,
    /// the limbs of a ragdoll) spin about their own line with almost no resistance, which makes stiff joints shake; this calms them.
    /// </summary>
    [Sync(SyncMode.Reliable)] public float MinInertia;
    /// <summary>rad/s around the world's axes. Kept up to date by the server; assign it to spin the body.</summary>
    public Vector3 AngularVelocity;
    /// <summary>
    /// Axes of the world the body does not move along or turn around: a side view (<c>JointAxes.MoveZ | JointAxes.TurnX | JointAxes.TurnY</c>),
    /// a crate on a rail. With all six it stands still like a kinematic body.
    /// </summary>
    /// <example>
    /// <code>
    /// World.Add(crate, new RigidBody { LockAxes = JointAxes.MoveZ | JointAxes.TurnX | JointAxes.TurnY });   // a 2D game
    /// </code>
    /// </example>
    [Sync(SyncMode.Reliable)] public JointAxes LockAxes;
    /// <summary>
    /// 1 = continuous collision detection: the body is swept along its path, so it does not pass through a wall thinner than
    /// what it flies in one step. For bullets, balls and everything else that is small and fast; it costs more, but only while the
    /// body moves far in a step. Dynamic bodies.
    /// </summary>
    [Sync(SyncMode.Reliable)] public uint Continuous;
    /// <summary>
    /// Moves the center of mass from where the shape has it, in the entity's space (scaled by Transform.Scale). A low one keeps vehicles and boats upright.
    /// </summary>
    [Sync(SyncMode.Reliable)] public Vector3 CenterOfMass;
    /// <summary>Times the shape's moment of inertia: above 1 the body is harder to turn, below 1 easier.</summary>
    [Sync(SyncMode.Reliable)] public float InertiaScale;
    /// <summary>The highest speed in m/s, which keeps a badly set up body from exploding; 0 = no limit.</summary>
    [Sync(SyncMode.Reliable)] public float MaxSpeed;
    /// <summary>The highest turning speed in rad/s (47.12 = 7.5 turns a second); 0 = no limit. Raise it for fast wheels and propellers.</summary>
    [Sync(SyncMode.Reliable)] public float MaxAngularSpeed;
    /// <summary>1 = the body falls asleep when it comes to rest and costs nothing until something touches it; 0 = always simulated.</summary>
    [Sync(SyncMode.Reliable)] public uint AllowSleep;
    /// <summary>1 = long and flat bodies tumble in flight as real ones do (a thrown hammer, a spinning top).</summary>
    [Sync(SyncMode.Reliable)] public uint Gyroscopic;
    /// <summary>1 = no bumps at the inner edges of a mesh floor, for rolling balls and sliding pucks. Costs more.</summary>
    [Sync(SyncMode.Reliable)] public uint SmoothContacts;
    /// <summary>Solver passes over the speeds of this body and what it touches; 0 = Project Settings > Physics. More for high stacks and heavy things on light ones.</summary>
    [Sync(SyncMode.Reliable)] public uint Iterations;
    /// <summary>Solver passes that push it apart from what it sank into; 0 = Project Settings > Physics.</summary>
    [Sync(SyncMode.Reliable)] public uint PositionIterations;
    /// <summary>1 = the server emits <see cref="CollisionStarted"/> and <see cref="CollisionEnded"/> for what this body touches.</summary>
    [Sync(SyncMode.Reliable)] public uint ReportContacts;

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
        MinInertia = 0;
        AngularVelocity = default;
        LockAxes = JointAxes.None;
        Continuous = 0;
        CenterOfMass = default;
        InertiaScale = 1;
        MaxSpeed = 500f;
        MaxAngularSpeed = 47.12f;
        AllowSleep = 1;
        Gyroscopic = 0;
        SmoothContacts = 0;
        Iterations = 0;
        PositionIterations = 0;
        ReportContacts = 0;
    }
}

/// <summary>How the values of two touching surfaces make one (<see cref="PhysicsSurface"/>). When the two differ, the higher mode is used.</summary>
public enum SurfaceCombine : uint
{
    /// <summary>Friction: the square root of a × b. Restitution: the larger one.</summary>
    Default = 0,
    /// <summary>The average of both.</summary>
    Average = 1,
    /// <summary>The smaller one: ice, slippery whatever lies on it.</summary>
    Minimum = 2,
    /// <summary>a × b.</summary>
    Multiply = 3,
    /// <summary>The larger one: rubber, which grips (or bounces) whatever touches it.</summary>
    Maximum = 4,
}

/// <summary>
/// What a <see cref="Collider"/>'s surface is like: friction and bounce (also of static colliders, which have no
/// <see cref="RigidBody"/>), a surface that moves (conveyor belts, turntables), and a platform open from one side. Belts and
/// one-way platforms carry and let through characters too, predicted on the player's client.
/// </summary>
/// <example>
/// <code>
/// World.Add(belt, new PhysicsSurface { Velocity = new Vector3(2, 0, 0) });    // carries things along its own X at 2 m/s
/// World.Add(ledge, new PhysicsSurface { OneWay = Vector3.UnitY });            // jump up through it, stand on it
/// World.Add(ice, new PhysicsSurface { Friction = 0.02f, FrictionCombine = SurfaceCombine.Minimum });
/// </code>
/// </example>
[Component("MultiEngine.PhysicsSurface")]
public partial struct PhysicsSurface : IComponent
{
    /// <summary>Friction coefficient (0 = ice, 0.5 = default, 1 = rubber), in place of <see cref="RigidBody.Friction"/>.</summary>
    [Sync(SyncMode.Reliable)] public float Friction;
    /// <summary>Bounciness, 0 (none) to 1 (keeps all its speed), in place of <see cref="RigidBody.Restitution"/>.</summary>
    [Sync(SyncMode.Reliable)] public float Restitution;
    /// <summary>How its friction and that of what touches it make one.</summary>
    [Sync(SyncMode.Reliable)] public SurfaceCombine FrictionCombine;
    /// <summary>The same for its bounciness.</summary>
    [Sync(SyncMode.Reliable)] public SurfaceCombine RestitutionCombine;
    /// <summary>m/s in the entity's own space (not scaled): the surface moves, the entity does not. What lies on it is carried along.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Velocity;
    /// <summary>rad/s around the entity's origin, in its own space: what lies on it is carried around (a turntable: Y).</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Spin;
    /// <summary>
    /// The direction (in the entity's own space) in which things pass through; from the other side they land on it. Y: a
    /// platform to jump up through. Zero = solid.
    /// </summary>
    [Sync(SyncMode.Reliable)] public Vector3 OneWay;

    /// <summary>A solid surface with friction 0.5 and no bounce.</summary>
    public PhysicsSurface()
    {
        Friction = 0.5f;
        Restitution = 0;
        FrictionCombine = SurfaceCombine.Default;
        RestitutionCombine = SurfaceCombine.Default;
        Velocity = default;
        Spin = default;
        OneWay = default;
    }
}

/// <summary>
/// A body with <see cref="RigidBody.ReportContacts"/> = 1 touched something: impact sounds, damage, things that break. Emitted on the
/// server after the physics step, once for a pair of bodies however many points they touch at; when both bodies ask, each gets its
/// own. It ends with one <see cref="CollisionEnded"/>; falling asleep does not end it. Characters are found as what hit or was
/// hit by the body.
/// </summary>
/// <example>
/// <code>
/// [Handler]
/// void OnCollision(in CollisionStarted e)
/// {
///     if (e.Impulse > 200f &amp;&amp; World.Has&lt;Vase&gt;(e.Entity))   // N·s: how hard it hit
///         World.Destroy(e.Entity);
/// }
/// </code>
/// </example>
[Event("MultiEngine.CollisionStarted")]
public partial struct CollisionStarted : IEvent
{
    /// <summary>The body that reports its contacts.</summary>
    public EntityId Entity;
    /// <summary>What it touched.</summary>
    public EntityId Other;
    /// <summary>Where, in world space.</summary>
    public WorldPosition Point;
    /// <summary>The surface normal of <see cref="Other"/> there, pointing towards <see cref="Entity"/>.</summary>
    public Vector3 Normal;
    /// <summary>How fast they came together along the normal, in m/s.</summary>
    public float Speed;
    /// <summary>How hard they hit, in N·s (an estimate for the two bodies alone; 0 when neither is dynamic).</summary>
    public float Impulse;
}

/// <summary>Two bodies no longer touch (see <see cref="CollisionStarted"/>), or the other one was removed. A reporting body that is destroyed itself gets none.</summary>
[Event("MultiEngine.CollisionEnded")]
public partial struct CollisionEnded : IEvent
{
    /// <summary>The body that reports its contacts.</summary>
    public EntityId Entity;
    /// <summary>What it touched.</summary>
    public EntityId Other;
    /// <summary>True when <see cref="Other"/> no longer exists here: do not read its components.</summary>
    public bool Gone;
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

/// <summary>What a <see cref="Joint"/> lets its body do relative to the body it is connected to.</summary>
public enum JointType : uint
{
    /// <summary>Welded: no relative movement at all (breakable connections, objects made of several bodies).</summary>
    Fixed = 0,
    /// <summary>Turns around <see cref="Joint.Axis"/> through <see cref="Joint.Anchor"/> (doors, wheels, levers).</summary>
    Hinge = 1,
    /// <summary>Moves along <see cref="Joint.Axis"/> without turning (drawers, elevators, pistons).</summary>
    Slider = 2,
    /// <summary>A ball and socket at <see cref="Joint.Anchor"/>: turns freely in every direction (hanging lamps, ragdoll shoulders).</summary>
    Point = 3,
    /// <summary>Keeps <see cref="Joint.Anchor"/> and <see cref="Joint.ConnectedAnchor"/> at a distance (ropes, chains, springs).</summary>
    Distance = 4,
    /// <summary>
    /// A ball and socket whose <see cref="Joint.Axis"/> (the bone) swings within a cone (<see cref="Joint.ConeAngle"/>,
    /// <see cref="Joint.ConeAngle2"/>) and twists within <see cref="Joint.LimitMin"/> .. <see cref="Joint.LimitMax"/>: ragdoll shoulders, hips, necks.
    /// </summary>
    Cone = 5,
    /// <summary>
    /// Six degrees of freedom: moving along and turning around each axis of the frame (<see cref="Joint.Axis"/>,
    /// <see cref="Joint.Normal"/>, and the one across both) is locked, limited or free. Knees that also slide, wheels on suspension, anything in between.
    /// </summary>
    SixDof = 6,
    /// <summary>Couples the turning of two hinged bodies (gears, belts): each body needs a <see cref="Hinge"/> joint of its own.</summary>
    Gear = 7,
    /// <summary>A rope over two fixed points (<see cref="Joint.PulleyPoint"/>, <see cref="Joint.ConnectedPulleyPoint"/>): one side gets longer as the other gets shorter (lifts, counterweights).</summary>
    Pulley = 8,
    /// <summary>
    /// Couples the turning of a hinged body (the pinion, a gear) with the sliding of another (the rack, a toothed bar): one body
    /// needs a <see cref="Hinge"/>, the other a <see cref="Slider"/> joint of its own. Steering, sliding gates, lifts.
    /// </summary>
    RackAndPinion = 9,
    /// <summary>
    /// <see cref="Joint.Anchor"/> stays on the curve of a <see cref="MultiEngine.Spline"/> (<see cref="Joint.Spline"/>): mine carts, lifts,
    /// cable cars, roller coasters. <see cref="Joint.PathTurn"/> says how the body turns on the way.
    /// </summary>
    Path = 10,
}

/// <summary>How a body on a <see cref="JointType.Path"/> joint turns while it moves along the curve.</summary>
public enum PathTurn : uint
{
    /// <summary>With the curve, as if on rails: it keeps the way it stands to the curve (mine carts, trains, roller coasters).</summary>
    Follow = 0,
    /// <summary>Freely: the joint only holds the anchor on the curve (a bead on a wire, something hanging from a zip line).</summary>
    Free = 1,
    /// <summary>Not at all: it keeps the rotation it started with (lifts, moving platforms).</summary>
    Keep = 2,
    /// <summary>With the curve, but it swings freely from side to side around it (a cabin or a chair under a cable).</summary>
    Roll = 3,
    /// <summary>It turns freely around the curve's up (a turntable on rails).</summary>
    Yaw = 4,
    /// <summary>With the curve to the sides, but it swings freely forward and back: a cable car's cabin stays level on a slope.</summary>
    Pitch = 5,
}

/// <summary>Axes a body moves along and turns around: of the world (<see cref="RigidBody.LockAxes"/>), or of a <see cref="JointType.SixDof"/> joint's frame (X = <see cref="Joint.Axis"/>, Y = <see cref="Joint.Normal"/>, Z across both).</summary>
[System.Flags]
public enum JointAxes : uint
{
    /// <summary>No axis.</summary>
    None = 0,
    /// <summary>Moving along X.</summary>
    MoveX = 1 << 0,
    /// <summary>Moving along Y.</summary>
    MoveY = 1 << 1,
    /// <summary>Moving along Z.</summary>
    MoveZ = 1 << 2,
    /// <summary>Turning around X (twist).</summary>
    TurnX = 1 << 3,
    /// <summary>Turning around Y.</summary>
    TurnY = 1 << 4,
    /// <summary>Turning around Z.</summary>
    TurnZ = 1 << 5,
    /// <summary>Moving along every axis.</summary>
    Move = MoveX | MoveY | MoveZ,
    /// <summary>Turning around every axis.</summary>
    Turn = TurnX | TurnY | TurnZ,
}

/// <summary>How the motor of a hinge, slider, path, cone or six-degrees-of-freedom <see cref="Joint"/> drives it.</summary>
public enum JointMotor : uint
{
    /// <summary>No motor: the joint moves only when something pushes it.</summary>
    Off = 0,
    /// <summary>
    /// Keeps turning / sliding at <see cref="Joint.MotorTarget"/>: rad/s for a hinge, m/s for a slider and along a path. Cone, SixDof: at
    /// <see cref="Joint.MotorAngularVelocity"/> and <see cref="Joint.MotorVelocity"/>.
    /// </summary>
    Velocity = 1,
    /// <summary>
    /// Goes to <see cref="Joint.MotorTarget"/> and holds it there: an angle in radians (hinge) or a position in meters (slider),
    /// from the start pose, or a distance along a path in meters from its start. Cone, SixDof: to <see cref="Joint.MotorRotation"/> and <see cref="Joint.MotorPosition"/>.
    /// </summary>
    Position = 2,
}

/// <summary>
/// Connects the body of its entity (a <see cref="Collider"/> with a <see cref="RigidBody"/>) to another body, or to
/// the world: a door on a hinge, a drawer on a slider, a lamp on a chain, a crate welded to a cart. Simulated on the
/// server; clients see the bodies move through their Transforms.
/// <para>
/// The joint is made when both bodies exist, from where they stand then: that pose is angle / position 0 for
/// <see cref="LimitMin"/>, <see cref="LimitMax"/> and the motor. <see cref="Anchor"/> and <see cref="Axis"/> are in
/// this entity's space. One joint per entity: a chain is one joint per link, each connected to the link before.
/// For several joints on one body (a ragdoll's pelvis, a gear on its axle) give each joint an entity of its own
/// and set <see cref="Body"/> to the body it moves.
/// Change the motor, limits or spring at any time (opening a door is <c>World.Get&lt;Joint&gt;(door).MotorTarget = ...</c>).
/// </para>
/// </summary>
/// <example>
/// <code>
/// // a door hinged at its left edge, opening up to 100 degrees, pushed open by a motor
/// World.Add(door, Joint.Hinge(anchor: new Vector3(-0.5f, 1, 0), axis: Vector3.UnitY)
///     .WithLimits(-100f * MathF.PI / 180f, 0f)
///     .WithVelocityMotor(-1.5f, strength: 300f));
/// </code>
/// </example>
[Component("MultiEngine.Joint")]
public partial struct Joint : IComponent
{
    /// <summary>What the joint lets the body do.</summary>
    public JointType Type;
    /// <summary>The other body. None (default) = the world: the joint holds the body in place.</summary>
    public EntityId Connected;
    /// <summary>Where the bodies are joined, in this entity's space (scaled by Transform.Scale).</summary>
    public Vector3 Anchor;
    /// <summary>Hinge: the axis it turns around. Slider: the direction it moves along. Cone: the twist axis (along the bone). SixDof: the X axis. Path: see <see cref="Normal"/>. In this entity's space.</summary>
    public Vector3 Axis;
    /// <summary>Distance, Pulley: the point on the connected body (in its space), or in world space when connected to the world.</summary>
    public Vector3 ConnectedAnchor;
    /// <summary>1 = <see cref="LimitMin"/> .. <see cref="LimitMax"/> apply; see <see cref="WithLimits"/>.</summary>
    public uint Limits;
    /// <summary>Hinge, Cone (twist): radians (-π .. 0). Slider: meters (≤ 0). Distance, Pulley: the shortest length in meters. Path: meters from the start of the curve.</summary>
    public float LimitMin;
    /// <summary>Hinge, Cone (twist): radians (0 .. π). Slider: meters (≥ 0). Distance, Pulley: the longest length in meters. Path: meters from the start of the curve (closed curves: also across the start, -5 .. 5).</summary>
    public float LimitMax;
    /// <summary>Hz. 0 = hard limits; above 0 the limits (Distance: the length) are a spring of that frequency.</summary>
    public float Spring;
    /// <summary>Damping of the spring: 0 = keeps bouncing, 1 = comes to rest without overshooting.</summary>
    public float Damping;
    /// <summary>The motor of a hinge, slider, path, cone or six-degrees-of-freedom joint.</summary>
    public JointMotor Motor;
    /// <summary>Hinge, Slider, Path: what the motor aims for, a velocity or a position, see <see cref="JointMotor"/>.</summary>
    public float MotorTarget;
    /// <summary>The motor's maximum torque (N·m: hinge, cone) or force (N: slider, path, the moves of a SixDof). A weak motor can be pushed back by the player.</summary>
    public float MotorStrength;
    /// <summary>Torque (N·m) or force (N) that resists turning / sliding while the motor is off: a stiff door.</summary>
    public float Friction;
    /// <summary>The joint breaks when it has to hold more than this many newtons; 0 = never.</summary>
    public float BreakForce;
    /// <summary>The joint breaks when it has to hold more than this torque (N·m; not for point, distance and pulley joints); 0 = never.</summary>
    public float BreakTorque;
    /// <summary>1 = the two joined bodies still collide with each other (by default they pass through each other).</summary>
    public uint CollideConnected;
    /// <summary>1 once the joint broke (set by the server, with a <see cref="JointBroken"/> event). Set it back to 0 to join the bodies again where they are.</summary>
    public uint Broken;
    /// <summary>Written by the server: the hinge's angle (radians), the slider's position (meters), the distance's or pulley's length (meters) or how far along its path the body is (meters from the start).</summary>
    public float Position;
    /// <summary>
    /// The body the joint moves. None (default) = this entity's own. Another entity = one more joint on that body:
    /// <see cref="Anchor"/>, <see cref="Axis"/> and <see cref="Normal"/> are then in that entity's space.
    /// </summary>
    public EntityId Body;
    /// <summary>A direction across <see cref="Axis"/> that turns the frame around it (zero = any). Cone: what <see cref="ConeAngle"/> swings towards. SixDof: the Y axis. Path: when given, <see cref="Axis"/> is turned along the curve and this one up, however the body stands at the start (see <see cref="WithFrame"/>).</summary>
    public Vector3 Normal;
    /// <summary>Cone: how far the axis may swing towards <see cref="Normal"/>, in radians (0 .. π).</summary>
    public float ConeAngle;
    /// <summary>Cone: how far the axis may swing across <see cref="Normal"/> (towards Axis × Normal), in radians (0 .. π).</summary>
    public float ConeAngle2;
    /// <summary>
    /// Gear: the connected body turns <c>-Ratio</c> times as far as this one (2 = a gear with twice the teeth on this
    /// body; negative = the same way, like a belt). Pulley: the rope's length is
    /// <c>|Anchor - PulleyPoint| + Ratio * |ConnectedAnchor - ConnectedPulleyPoint|</c> (2 = a block and tackle).
    /// RackAndPinion: how many meters the slider moves per radian of the hinge, which is the pinion's radius (negative = the other way).
    /// </summary>
    public float Ratio;
    /// <summary>Pulley: the fixed point in the world that the rope from <see cref="Anchor"/> runs over.</summary>
    public Vector3 PulleyPoint;
    /// <summary>Pulley: the fixed point in the world that the rope from <see cref="ConnectedAnchor"/> runs over.</summary>
    public Vector3 ConnectedPulleyPoint;
    /// <summary>SixDof: the lowest position along X (<see cref="Axis"/>), Y (<see cref="Normal"/>) and Z, in meters. Min = max locks the axis.</summary>
    public Vector3 LinearMin;
    /// <summary>SixDof: the highest position along X, Y and Z, in meters.</summary>
    public Vector3 LinearMax;
    /// <summary>SixDof: the lowest angle around X, Y and Z, in radians (-π .. π). Min = max locks the axis.</summary>
    public Vector3 AngularMin;
    /// <summary>SixDof: the highest angle around X, Y and Z, in radians (-π .. π).</summary>
    public Vector3 AngularMax;
    /// <summary>SixDof: the axes without limits, see <see cref="JointAxes"/>.</summary>
    public JointAxes FreeAxes;
    /// <summary>Cone, SixDof with a <see cref="JointMotor.Position"/> motor: the turn from the start pose to hold, about this entity's own axes (identity = the start pose).</summary>
    public Quaternion MotorRotation;
    /// <summary>
    /// Cone, SixDof: rad/s around the frame's axes (<see cref="Axis"/>, <see cref="Normal"/>, the one across both). With a
    /// position motor: how fast the target itself turns (zero = it stands still).
    /// </summary>
    public Vector3 MotorAngularVelocity;
    /// <summary>SixDof with a position motor: where to hold the body along X, Y and Z, in meters from the start pose.</summary>
    public Vector3 MotorPosition;
    /// <summary>SixDof: m/s along X, Y and Z. With a position motor: how fast the target itself moves (zero = it stands still).</summary>
    public Vector3 MotorVelocity;
    /// <summary>SixDof: the maximum torque (N·m) of the motor's turns; <see cref="MotorStrength"/> is the force of its moves.</summary>
    public float MotorTorque;
    /// <summary>SixDof: the axes the motor drives (all by default).</summary>
    public JointAxes MotorAxes;
    /// <summary>Position motors: how stiffly the motor goes to its target, in Hz (2 = softly, 10 = snaps to it).</summary>
    public float MotorFrequency;
    /// <summary>Position motors: 0 = keeps swinging around the target, 1 = no overshoot.</summary>
    public float MotorDamping;
    /// <summary>1 = <see cref="Reference"/> says what the start pose is; see <see cref="WithReference"/>.</summary>
    public uint HasReference;
    /// <summary>This body's rotation as seen from the connected body (from the world without one) at which the joint's angles are 0.</summary>
    public Quaternion Reference;
    /// <summary>
    /// How many times per step the physics solver works on this joint; 0 (default) = as on every other. Long chains of joints
    /// with strong motors need more (20 for a ragdoll) or they shake.
    /// </summary>
    public uint Iterations;
    /// <summary>
    /// Path: the entity with the <see cref="MultiEngine.Spline"/>. The curve stands in the world where that entity is, or moves with the
    /// <see cref="Connected"/> body (which may be the same entity: rails on a ship).
    /// </summary>
    public EntityId Spline;
    /// <summary>Path: how the body turns on the way.</summary>
    public PathTurn PathTurn;
    /// <summary>
    /// A position motor of a hinge, slider or path goes to its target at most this fast (rad/s, m/s): a lift at walking speed.
    /// 0 (default) = as fast as its strength allows. See <see cref="WithMotorSpeed"/>.
    /// </summary>
    public float MotorSpeed;
    /// <summary>1 = the joint holds nothing for now. Back at 0 it joins the bodies again as they were at the start (a clutch, a magnet, a cart lifted off its track).</summary>
    public uint Disabled;
    /// <summary>Joints with a higher priority are solved last, so they give way least when joints disagree. 0 = like every other.</summary>
    public uint Priority;
    /// <summary>
    /// Like <see cref="Iterations"/>, for the pass that pulls drifted bodies together again: long bridges and chains sag less with
    /// more. 0 (default) = as on every other joint (at least 8 on a path).
    /// </summary>
    public uint PositionIterations;
    /// <summary>Written by the server: how many newtons the joint holds now. Compare it with <see cref="BreakForce"/> to creak before it breaks.</summary>
    public float Force;
    /// <summary>Written by the server: the torque the joint holds now, in N·m.</summary>
    public float Torque;

    /// <summary>True once the joint broke.</summary>
    public readonly bool IsBroken => Broken != 0;

    /// <summary>A hinge around the Y axis through the entity's origin, connected to the world, no limits or motor.</summary>
    public Joint()
    {
        Type = JointType.Hinge;
        Connected = default;
        Anchor = Vector3.Zero;
        Axis = Vector3.UnitY;
        ConnectedAnchor = Vector3.Zero;
        Limits = 0;
        LimitMin = 0;
        LimitMax = 0;
        Spring = 0;
        Damping = 0.5f;
        Motor = JointMotor.Off;
        MotorTarget = 0;
        MotorStrength = 1000f;
        Friction = 0;
        BreakForce = 0;
        BreakTorque = 0;
        CollideConnected = 0;
        Broken = 0;
        Position = 0;
        Body = default;
        Normal = Vector3.Zero;
        ConeAngle = 0.5f;
        ConeAngle2 = 0.5f;
        Ratio = 1f;
        PulleyPoint = Vector3.Zero;
        ConnectedPulleyPoint = Vector3.Zero;
        LinearMin = LinearMax = AngularMin = AngularMax = Vector3.Zero;
        FreeAxes = JointAxes.None;
        MotorRotation = Quaternion.Identity;
        MotorAngularVelocity = MotorPosition = MotorVelocity = Vector3.Zero;
        MotorTorque = 1000f;
        MotorAxes = JointAxes.Move | JointAxes.Turn;
        MotorFrequency = 2f;
        MotorDamping = 1f;
        HasReference = 0;
        Reference = Quaternion.Identity;
        Iterations = 0;
        Spline = default;
        PathTurn = PathTurn.Follow;
        MotorSpeed = 0;
        Disabled = Priority = PositionIterations = 0;
        Force = Torque = 0;
    }

    /// <summary>Welds the body to another one (or to the world) where they are now.</summary>
    /// <param name="connected">The other body; none = the world.</param>
    /// <param name="breakForce">Newtons it holds before it breaks; 0 = never.</param>
    public static Joint Fixed(EntityId connected = default, float breakForce = 0) =>
        new() { Type = JointType.Fixed, Connected = connected, BreakForce = breakForce };

    /// <summary>A hinge: the body turns around <paramref name="axis"/> through <paramref name="anchor"/>.</summary>
    /// <param name="anchor">A point on the hinge, in this entity's space.</param>
    /// <param name="axis">The axis it turns around, in this entity's space.</param>
    /// <param name="connected">The other body (a door frame); none = the world.</param>
    public static Joint Hinge(Vector3 anchor, Vector3 axis, EntityId connected = default) =>
        new() { Type = JointType.Hinge, Anchor = anchor, Axis = axis, Connected = connected };

    /// <summary>A slider: the body moves along <paramref name="axis"/> and does not turn.</summary>
    /// <param name="axis">The direction it moves along, in this entity's space.</param>
    /// <param name="connected">The other body (a cabinet); none = the world.</param>
    public static Joint Slider(Vector3 axis, EntityId connected = default) =>
        new() { Type = JointType.Slider, Axis = axis, Connected = connected };

    /// <summary>A ball and socket at <paramref name="anchor"/>: the body hangs there and turns freely.</summary>
    /// <param name="anchor">The pivot, in this entity's space.</param>
    /// <param name="connected">The other body; none = the world.</param>
    public static Joint Point(Vector3 anchor, EntityId connected = default) =>
        new() { Type = JointType.Point, Anchor = anchor, Connected = connected };

    /// <summary>
    /// A rope or rod: keeps <paramref name="anchor"/> (on this body) at the distance it has now from
    /// <paramref name="connectedAnchor"/> (on the connected body, or a point in the world). <see cref="WithLimits"/> lets
    /// the length vary between two values (a slack rope), <see cref="Spring"/> makes it a spring.
    /// </summary>
    /// <param name="anchor">The point on this body, in its space.</param>
    /// <param name="connectedAnchor">The point on the connected body (its space), or in world space without one.</param>
    /// <param name="connected">The other body; none = the world.</param>
    /// <example>
    /// <code>
    /// // a lamp on a 2 m chain from the ceiling
    /// World.Get&lt;Transform&gt;(lamp).Position = ceiling - new Vector3(0, 2, 0);
    /// World.Add(lamp, Joint.Distance(Vector3.Zero, ceiling));
    /// </code>
    /// </example>
    public static Joint Distance(Vector3 anchor, Vector3 connectedAnchor, EntityId connected = default) =>
        new() { Type = JointType.Distance, Anchor = anchor, ConnectedAnchor = connectedAnchor, Connected = connected };

    /// <summary>
    /// A ragdoll joint: a ball and socket at <paramref name="anchor"/> whose <paramref name="axis"/> (along the bone) swings
    /// at most <paramref name="swing"/> radians towards <paramref name="normal"/> and <paramref name="swing2"/> across it.
    /// Twisting around the bone is free until <see cref="WithLimits"/> limits it.
    /// </summary>
    /// <param name="anchor">The pivot (the shoulder), in this entity's space.</param>
    /// <param name="axis">Along the bone, in this entity's space.</param>
    /// <param name="normal">A direction across the bone that <paramref name="swing"/> is measured towards.</param>
    /// <param name="swing">Radians towards <paramref name="normal"/> (0 .. π).</param>
    /// <param name="swing2">Radians across <paramref name="normal"/> (0 .. π).</param>
    /// <param name="connected">The parent bone's body; none = the world.</param>
    /// <example>
    /// <code>
    /// // an upper arm on the chest: 80 degrees forward and back, 45 up and down, a quarter turn of twist each way
    /// World.Add(upperArm, Joint.Cone(new Vector3(0, 0.15f, 0), -Vector3.UnitY, Vector3.UnitZ, 1.4f, 0.8f, chest)
    ///     .WithLimits(-MathF.PI / 4, MathF.PI / 4));
    /// </code>
    /// </example>
    public static Joint Cone(Vector3 anchor, Vector3 axis, Vector3 normal, float swing, float swing2, EntityId connected = default) =>
        new() { Type = JointType.Cone, Anchor = anchor, Axis = axis, Normal = normal, ConeAngle = swing, ConeAngle2 = swing2, Connected = connected };

    /// <summary>
    /// Six degrees of freedom at <paramref name="anchor"/>, in the frame of <paramref name="axis"/> (X) and
    /// <paramref name="normal"/> (Y): everything locked until <see cref="WithLinearLimits"/>, <see cref="WithAngularLimits"/>
    /// or <see cref="WithFreeAxes"/> opens an axis.
    /// </summary>
    /// <param name="anchor">The joint's origin, in this entity's space.</param>
    /// <param name="axis">The frame's X axis, in this entity's space.</param>
    /// <param name="normal">The frame's Y axis (made square to <paramref name="axis"/>).</param>
    /// <param name="connected">The other body; none = the world.</param>
    public static Joint SixDof(Vector3 anchor, Vector3 axis, Vector3 normal, EntityId connected = default) =>
        new() { Type = JointType.SixDof, Anchor = anchor, Axis = axis, Normal = normal, Connected = connected };

    /// <summary>
    /// A gear between <paramref name="body"/> and <paramref name="connected"/>, both turning on hinges of their own: the
    /// connected one turns <c>-ratio</c> times as far. Put it on an entity of its own (it is a second joint on the body).
    /// </summary>
    /// <param name="body">The body this gear turns with (it has a hinge).</param>
    /// <param name="connected">The other hinged body.</param>
    /// <param name="ratio">How far the connected body turns for each turn of <paramref name="body"/>, the other way (2: it has half the teeth).</param>
    /// <example>
    /// <code>
    /// var link = World.Create();
    /// World.Add(link, Joint.Gear(bigWheel, smallWheel, ratio: 3f));
    /// </code>
    /// </example>
    public static Joint Gear(EntityId body, EntityId connected, float ratio = 1f) =>
        new() { Type = JointType.Gear, Body = body, Connected = connected, Ratio = ratio };

    /// <summary>
    /// A rack and pinion between a body on a hinge (the pinion) and one on a slider (the rack): turning one moves the other. The
    /// slider's <see cref="Position"/> is <c>radius</c> times the hinge's. Put it on an entity of its own (it is a second joint on the body).
    /// </summary>
    /// <param name="pinion">The gear: a body with a hinge.</param>
    /// <param name="rack">The toothed bar: a body with a slider.</param>
    /// <param name="radius">The pinion's radius: meters the rack moves per radian. Negative: the other way.</param>
    /// <example>
    /// <code>
    /// // a gate that a hand wheel opens: 2π * 0.2 m, about 1.26 m, per turn
    /// World.Add(wheel, Joint.Hinge(Vector3.Zero, Vector3.UnitZ));
    /// World.Add(gate, Joint.Slider(Vector3.Zero, Vector3.UnitX).WithLimits(0f, 3f));
    /// World.Add(World.Create(), Joint.RackAndPinion(wheel, gate, radius: 0.2f));
    /// </code>
    /// </example>
    public static Joint RackAndPinion(EntityId pinion, EntityId rack, float radius) =>
        new() { Type = JointType.RackAndPinion, Body = pinion, Connected = rack, Ratio = radius };

    /// <summary>
    /// A rope from <paramref name="anchor"/> up over <paramref name="pulley"/>, across to <paramref name="connectedPulley"/> and
    /// down to <paramref name="connectedAnchor"/> on the connected body. It can go slack but not get longer than at the start
    /// (<see cref="WithLimits"/>: other lengths).
    /// </summary>
    /// <param name="anchor">Where the rope is tied to this body, in its space.</param>
    /// <param name="pulley">The fixed point in the world above this body.</param>
    /// <param name="connectedAnchor">Where the rope is tied to the connected body, in its space.</param>
    /// <param name="connectedPulley">The fixed point in the world above the connected body.</param>
    /// <param name="connected">The body on the other end.</param>
    /// <param name="ratio">The connected side's share of the length (2 = a block and tackle: it moves half as far).</param>
    public static Joint Pulley(Vector3 anchor, Vector3 pulley, Vector3 connectedAnchor, Vector3 connectedPulley, EntityId connected, float ratio = 1f) =>
        new()
        {
            Type = JointType.Pulley, Anchor = anchor, PulleyPoint = pulley, ConnectedAnchor = connectedAnchor, ConnectedPulleyPoint = connectedPulley,
            Connected = connected, Ratio = ratio,
        };

    /// <summary>
    /// Keeps the body on the curve of a <see cref="MultiEngine.Spline"/>: a mine cart, a lift, a cable car. The body starts at the place on the
    /// curve nearest to it. <see cref="WithVelocityMotor"/> drives it (m/s; negative = back), <see cref="WithPositionMotor"/> takes it
    /// to a place (meters from the start), <see cref="WithLimits"/> keeps it on a stretch, and without a motor it rolls downhill.
    /// </summary>
    /// <param name="spline">The entity with the <see cref="MultiEngine.Spline"/> (<see cref="Splines.Create(ReadOnlySpan{Vector3}, bool, bool, SplineKind)"/> makes one).</param>
    /// <param name="anchor">The point of this body that stays on the curve, in its space (its wheels, the hook above a cabin).</param>
    /// <param name="turn">How the body turns on the way.</param>
    /// <param name="connected">The body the curve moves with (a ship with rails on it); none = the world.</param>
    /// <example>
    /// <code>
    /// // a mine cart driven around a closed track at 6 m/s, turned to look along it
    /// var track = Splines.Create([new(0, 1, 0), new(20, 1, 0), new(20, 3, 20), new(0, 1, 20)], closed: true);
    /// World.Add(cart, Joint.Path(track, anchor: new Vector3(0, -0.5f, 0))
    ///     .WithFrame(-Vector3.UnitZ, Vector3.UnitY)
    ///     .WithVelocityMotor(6f, strength: 5000f));
    /// </code>
    /// </example>
    public static Joint Path(EntityId spline, Vector3 anchor = default, PathTurn turn = PathTurn.Follow, EntityId connected = default) =>
        new() { Type = JointType.Path, Spline = spline, Anchor = anchor, PathTurn = turn, Connected = connected };

    /// <summary>The same joint with its frame given: a cone's, a six-degrees-of-freedom joint's, or on a path what goes along the curve and what is up.</summary>
    /// <param name="axis">Path: the direction in this entity's space that looks along the curve (-Z for most models).</param>
    /// <param name="normal">Path: the one that is up (Y for most models).</param>
    public readonly Joint WithFrame(Vector3 axis, Vector3 normal) => this with { Axis = axis, Normal = normal };

    /// <summary>
    /// The same joint whose position motor goes to its target at a steady speed instead of as fast as it can: a lift, a gate, a crane.
    /// While something holds the body up, the motor waits for it.
    /// </summary>
    /// <param name="speed">rad/s (hinge) or m/s (slider, path).</param>
    public readonly Joint WithMotorSpeed(float speed) => this with { MotorSpeed = speed };

    /// <summary>The same joint on another entity's body: one more joint on that body (put this one on an entity of its own).</summary>
    /// <param name="body">The body the joint moves.</param>
    public readonly Joint OnBody(EntityId body) => this with { Body = body };

    /// <summary>SixDof: the range of movement along X, Y and Z in meters (min = max: locked).</summary>
    /// <param name="min">The lowest position along each axis.</param>
    /// <param name="max">The highest position along each axis.</param>
    public readonly Joint WithLinearLimits(Vector3 min, Vector3 max) => this with { LinearMin = min, LinearMax = max };

    /// <summary>SixDof: the range of turning around X, Y and Z in radians, -π .. π (min = max: locked).</summary>
    /// <param name="min">The lowest angle around each axis.</param>
    /// <param name="max">The highest angle around each axis.</param>
    public readonly Joint WithAngularLimits(Vector3 min, Vector3 max) => this with { AngularMin = min, AngularMax = max };

    /// <summary>SixDof: axes that move or turn freely (their limits are ignored).</summary>
    /// <param name="axes">The free axes.</param>
    public readonly Joint WithFreeAxes(JointAxes axes) => this with { FreeAxes = axes };

    /// <summary>The same joint with limits: radians for a hinge and a cone's twist, meters for a slider (from the start pose), a distance and a pulley, meters from the start of a path.</summary>
    /// <param name="min">Hinge, Cone: -π .. 0. Slider: ≤ 0. Distance, Pulley: the shortest length.</param>
    /// <param name="max">Hinge, Cone: 0 .. π. Slider: ≥ 0. Distance, Pulley: the longest length.</param>
    public readonly Joint WithLimits(float min, float max) => this with { Limits = 1, LimitMin = min, LimitMax = max };

    /// <summary>The same joint with a motor that keeps it turning (rad/s), sliding or going along a path (m/s).</summary>
    /// <param name="velocity">rad/s (hinge) or m/s (slider, path).</param>
    /// <param name="strength">Maximum torque (N·m) or force (N).</param>
    public readonly Joint WithVelocityMotor(float velocity, float strength = 1000f) =>
        this with { Motor = JointMotor.Velocity, MotorTarget = velocity, MotorStrength = strength };

    /// <summary>The same joint with a motor that takes it to an angle (radians) or a position (meters) and holds it there.</summary>
    /// <param name="target">Radians (hinge) or meters (slider) from the start pose, or meters from the start of a path.</param>
    /// <param name="strength">Maximum torque (N·m) or force (N).</param>
    public readonly Joint WithPositionMotor(float target, float strength = 1000f) =>
        this with { Motor = JointMotor.Position, MotorTarget = target, MotorStrength = strength };

    /// <summary>
    /// The same cone or six-degrees-of-freedom joint with a motor that turns the body to a pose and holds it there, like a
    /// muscle: pushed away, it comes back as far as its strength allows. Change <see cref="MotorRotation"/> at any time.
    /// A six-degrees-of-freedom joint is also held in place (<see cref="MotorPosition"/>) where its axes can move; set
    /// <see cref="MotorAxes"/> to <see cref="JointAxes.Turn"/> to leave the moves alone.
    /// </summary>
    /// <param name="rotation">The turn from the start pose, about this entity's own axes (identity = the start pose).</param>
    /// <param name="torque">Maximum torque (N·m).</param>
    /// <param name="frequency">How stiffly it goes there, in Hz.</param>
    /// <param name="damping">0 = keeps swinging, 1 = no overshoot.</param>
    /// <example>
    /// <code>
    /// // an upper arm raised 60 degrees to the side; a hit pushes it down and it comes back up
    /// World.Add(upperArm, Joint.Cone(new Vector3(0, 0.15f, 0), -Vector3.UnitY, Vector3.UnitZ, 1.4f, 1.2f, chest)
    ///     .WithPoseMotor(Quaternion.CreateFromAxisAngle(Vector3.UnitZ, MathF.PI / 3), torque: 80f, frequency: 6f));
    /// </code>
    /// </example>
    public readonly Joint WithPoseMotor(Quaternion rotation, float torque = 1000f, float frequency = 2f, float damping = 1f) =>
        this with
        {
            Motor = JointMotor.Position, MotorRotation = rotation, MotorTorque = torque, MotorFrequency = frequency, MotorDamping = damping,
            MotorStrength = Type == JointType.SixDof ? MotorStrength : torque,
        };

    /// <summary>The same six-degrees-of-freedom joint with a motor that moves the body to a place and holds it there (a carried crate, a hovering drone). Also turns it to <see cref="MotorRotation"/> with <see cref="MotorTorque"/>.</summary>
    /// <param name="position">Meters along X, Y and Z from the start pose. The axes must be free or limited to move.</param>
    /// <param name="force">Maximum force (N).</param>
    /// <param name="frequency">How stiffly it goes there, in Hz.</param>
    /// <param name="damping">0 = keeps swinging, 1 = no overshoot.</param>
    public readonly Joint WithPlaceMotor(Vector3 position, float force = 1000f, float frequency = 2f, float damping = 1f) =>
        this with
        {
            Motor = JointMotor.Position, MotorPosition = position, MotorStrength = force, MotorFrequency = frequency, MotorDamping = damping,
        };

    /// <summary>
    /// The same joint with its zero pose given instead of taken from where the bodies stand when the joint is made: limits
    /// and motor targets are then measured from it. For a ragdoll that starts in the middle of an animation.
    /// </summary>
    /// <param name="rotation">This body's rotation as seen from the connected body (<c>Inverse(connected) * own</c>; from the world without one).</param>
    public readonly Joint WithReference(Quaternion rotation) => this with { HasReference = 1, Reference = rotation };
}

/// <summary>
/// A <see cref="Joint"/> broke: it had to hold more than its <see cref="Joint.BreakForce"/> or <see cref="Joint.BreakTorque"/>.
/// Emitted on the server after the physics step; the joint's <see cref="Joint.Broken"/> is 1 from then on.
/// </summary>
/// <example>
/// <code>
/// [Handler]
/// void OnJointBroken(in JointBroken e)
/// {
///     Log.Info($"{e.Entity} broke off");   // play a sound, spawn splinters, give points...
/// }
/// </code>
/// </example>
[Event("MultiEngine.JointBroken")]
public partial struct JointBroken : IEvent
{
    /// <summary>The entity whose Joint broke.</summary>
    public EntityId Entity;
    /// <summary>What it was joined to (none = the world).</summary>
    public EntityId Connected;
}
