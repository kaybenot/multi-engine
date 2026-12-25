using System.Numerics;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>Where a ray (<see cref="Physics.Raycast"/>) or a moving sphere (<see cref="Physics.SphereCast"/>) hit a collider.</summary>
/// <param name="Entity">The entity whose body was hit.</param>
/// <param name="Point">The hit point in world space.</param>
/// <param name="Normal">The surface normal at the hit point (unit length, pointing out of the collider).</param>
/// <param name="Distance">Raycast: from the origin to <paramref name="Point"/>. SphereCast: how far the sphere's center moved. In meters.</param>
public readonly record struct RaycastHit(EntityId Entity, WorldPosition Point, Vector3 Normal, float Distance)
{
    /// <summary>
    /// The entity whose <see cref="Collider"/> was hit. The same as <see cref="Entity"/>, or one of the parts of a body with
    /// several shapes (<see cref="Collider.Body"/>): a car's door, a boss's weak spot.
    /// </summary>
    public EntityId Part { get; init; }
}

/// <summary>
/// Physics queries and forces for game code: <c>Physics.Raycast(...)</c> in any system. Acts on the
/// world whose code is running (<see cref="CurrentWorld"/>). Bodies themselves come from
/// components: <see cref="Collider"/>, <see cref="RigidBody"/>, <see cref="CharacterController"/>.
/// Server: the real simulation. Client: the shapes this client sees (for aiming, ground checks).
/// </summary>
public static unsafe class Physics
{
    [DllImport("me.physics", EntryPoint = "mePhysicsRaycast")]
    private static extern int NativeRaycast(void* host, int isServer, float* origin, float* direction, float maxDistance, uint ignore, uint layerMask,
                                            float* hit, uint* entity);

    /// <summary>First collider hit by a ray. <paramref name="ignore"/>: e.g. the character that shoots.</summary>
    /// <param name="origin">Start of the ray, in world space.</param>
    /// <param name="direction">Direction of the ray (normalized by the engine).</param>
    /// <param name="maxDistance">How far to look, in meters (<c>float.PositiveInfinity</c>: without an end).</param>
    /// <param name="hit">The hit, when the method returns true.</param>
    /// <param name="ignore">An entity whose colliders the ray passes through.</param>
    /// <param name="layers">Only colliders on these layers (null = every layer). Zones are never hit.</param>
    /// <returns>True if something was hit.</returns>
    /// <example>
    /// <code>
    /// ref var t = ref World.Get&lt;Transform&gt;(shooter);
    /// var forward = t.Forward;
    /// if (Physics.Raycast(t.Position + Vector3.UnitY, forward, 50f, out var hit, ignore: shooter))
    ///     Log.Info($"hit {hit.Entity} at {hit.Distance:0.0} m");
    /// </code>
    /// </example>
    public static bool Raycast(WorldPosition origin, Vector3 direction, float maxDistance, out RaycastHit hit, EntityId ignore = default, LayerMask? layers = null)
    {
        float* o = (float*)&origin;
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        float* r = stackalloc float[HitFloats];
        uint* entity = stackalloc uint[2];
        if (NativeRaycast((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, o, d, maxDistance, ignore.Value, (layers ?? LayerMask.All).Bits, r, entity) == 0)
        {
            hit = default;
            return false;
        }
        hit = new RaycastHit(new EntityId(entity[0]), *(WorldPosition*)r, new Vector3(r[6], r[7], r[8]), r[9]) { Part = new EntityId(entity[1]) };
        return true;
    }

    [DllImport("me.physics", EntryPoint = "mePhysicsOverlapSphere")]
    private static extern int NativeOverlapSphere(void* host, int isServer, float* center, float radius, uint ignore, uint layerMask, uint* results, int capacity);

    [DllImport("me.physics", EntryPoint = "mePhysicsOverlapBox")]
    private static extern int NativeOverlapBox(void* host, int isServer, float* center, float* halfExtents, float* rotation, uint ignore, uint layerMask,
                                               uint* results, int capacity);

    [DllImport("me.physics", EntryPoint = "mePhysicsSphereCast")]
    private static extern int NativeSphereCast(void* host, int isServer, float* origin, float radius, float* direction, float maxDistance, uint ignore,
                                               uint layerMask, float* hit, uint* entity);

    /// <summary>
    /// Entities whose colliders overlap a sphere: area attacks, explosions, "who is near". Each entity
    /// once, in id order (the same on every run). Zones are never found; on the server characters are, on
    /// a client its own predicted character is not. No allocation: give it a span (e.g. <c>stackalloc</c>).
    /// </summary>
    /// <param name="center">Center of the sphere, in world space.</param>
    /// <param name="radius">Radius in meters.</param>
    /// <param name="results">Where the entities go. If the count equals its length there may be more: use a bigger span.</param>
    /// <param name="ignore">An entity left out (e.g. the attacker).</param>
    /// <param name="layers">Only colliders on these layers (null = every layer).</param>
    /// <returns>How many entities were written into <paramref name="results"/>.</returns>
    /// <example>
    /// <code>
    /// Span&lt;EntityId&gt; near = stackalloc EntityId[32];
    /// int n = Physics.OverlapSphere(bossPosition, 4f, near, ignore: boss, layers: LayerMask.Of(PhysicsLayers.Player));
    /// foreach (var e in near[..n])
    ///     if (World.Has&lt;Health&gt;(e)) World.Get&lt;Health&gt;(e).Current -= 20;
    /// </code>
    /// </example>
    public static int OverlapSphere(WorldPosition center, float radius, Span<EntityId> results, EntityId ignore = default, LayerMask? layers = null)
    {
        if (results.IsEmpty) return 0;
        float* c = (float*)&center;
        fixed (EntityId* r = results)
            return NativeOverlapSphere((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, c, radius, ignore.Value, (layers ?? LayerMask.All).Bits,
                                       (uint*)r, results.Length);
    }

    /// <summary>
    /// Entities whose colliders overlap a (rotated) box, like <see cref="OverlapSphere"/>: a sword swing in
    /// front of a character, a room, a pressure plate's area.
    /// </summary>
    /// <param name="center">Center of the box, in world space.</param>
    /// <param name="halfExtents">Half of the box's size along its own X, Y and Z, in meters.</param>
    /// <param name="rotation">The box's rotation (e.g. the attacker's <c>Transform.Rotation</c>).</param>
    /// <param name="results">Where the entities go.</param>
    /// <param name="ignore">An entity left out.</param>
    /// <param name="layers">Only colliders on these layers (null = every layer).</param>
    /// <returns>How many entities were written into <paramref name="results"/>.</returns>
    public static int OverlapBox(WorldPosition center, Vector3 halfExtents, Quaternion rotation, Span<EntityId> results, EntityId ignore = default,
                                 LayerMask? layers = null)
    {
        if (results.IsEmpty) return 0;
        float* c = (float*)&center;
        float* h = stackalloc float[3] { halfExtents.X, halfExtents.Y, halfExtents.Z };
        float* q = stackalloc float[4] { rotation.X, rotation.Y, rotation.Z, rotation.W };
        fixed (EntityId* r = results)
            return NativeOverlapBox((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, c, h, q, ignore.Value, (layers ?? LayerMask.All).Bits,
                                    (uint*)r, results.Length);
    }

    /// <summary>
    /// A sphere moved along a ray: the first collider it touches. A third-person camera that must not go
    /// into walls, a thick projectile, "can this fit through". <see cref="RaycastHit.Point"/> is the contact
    /// point, <see cref="RaycastHit.Distance"/> how far the sphere's center got (0 = it already touched).
    /// </summary>
    /// <param name="origin">Where the sphere's center starts.</param>
    /// <param name="radius">Radius of the sphere, in meters.</param>
    /// <param name="direction">Direction to move (normalized by the engine).</param>
    /// <param name="maxDistance">How far to move, in meters (<c>float.PositiveInfinity</c>: without an end).</param>
    /// <param name="hit">The hit, when the method returns true.</param>
    /// <param name="ignore">An entity whose colliders it passes through (e.g. the player's character).</param>
    /// <param name="layers">Only colliders on these layers (null = every layer). Zones are never hit.</param>
    /// <returns>True if something was hit.</returns>
    /// <example>
    /// <code>
    /// // camera collision: stop 0.3 m before the first wall between the head and the wanted position
    /// var back = wanted - head;
    /// float distance = back.Length();
    /// if (Physics.SphereCast(head, 0.3f, back, distance, out var hit, ignore: player))
    ///     distance = hit.Distance;
    /// cameraTransform.Position = head + Vector3.Normalize(back) * distance;
    /// </code>
    /// </example>
    public static bool SphereCast(WorldPosition origin, float radius, Vector3 direction, float maxDistance, out RaycastHit hit, EntityId ignore = default,
                                  LayerMask? layers = null)
    {
        float* o = (float*)&origin;
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        float* r = stackalloc float[HitFloats];
        uint* entity = stackalloc uint[2];
        if (NativeSphereCast((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, o, radius, d, maxDistance, ignore.Value,
                             (layers ?? LayerMask.All).Bits, r, entity) == 0)
        {
            hit = default;
            return false;
        }
        hit = new RaycastHit(new EntityId(entity[0]), *(WorldPosition*)r, new Vector3(r[6], r[7], r[8]), r[9]) { Part = new EntityId(entity[1]) };
        return true;
    }

    /// <summary>
    /// Gives a body one more shape: a new entity with <paramref name="collider"/>, whose <see cref="Collider.Body"/> is the body.
    /// <see cref="Collider.Center"/> and <see cref="Collider.Rotation"/> say where it sits in the body's space. The entity has no
    /// Transform, so a body on the move costs nothing more on the network. A part made from a model (Mesh, ConvexHull) sits at the
    /// body's origin: to place one, give its entity a Transform and an <see cref="Attachment"/> to the body.
    /// </summary>
    /// <param name="world">The server's world.</param>
    /// <param name="body">The entity whose body gets the shape: one with a <see cref="RigidBody"/> or a <see cref="Collider"/>.</param>
    /// <param name="collider">The shape.</param>
    /// <returns>The new entity: change its Collider to change the shape, destroy it to take the shape away. Destroy it with the body.</returns>
    /// <example>
    /// <code>
    /// var table = World.Create();
    /// World.Add(table, new Transform { Position = position, Scale = Vector3.One, Rotation = Quaternion.Identity });
    /// World.Add(table, new RigidBody { Mass = 20 });
    /// World.AddCollider(table, Collider.Box(new Vector3(2, 0.1f, 1)) with { Center = new Vector3(0, 0.95f, 0) });
    /// foreach (float x in (ReadOnlySpan&lt;float&gt;)[-0.9f, 0.9f])
    ///     World.AddCollider(table, Collider.Box(new Vector3(0.1f, 0.9f, 1)) with { Center = new Vector3(x, 0.45f, 0) });
    /// </code>
    /// </example>
    public static EntityId AddCollider(this World world, EntityId body, in Collider collider)
    {
        var part = world.Create();
        world.Add(part, collider.OnBody(body));
        return part;
    }

    [DllImport("me.physics", EntryPoint = "mePhysicsRaycastAll")]
    private static extern int NativeRaycastAll(void* host, int isServer, float* origin, float* direction, float maxDistance, uint ignore, uint layerMask,
                                               float* hits, uint* entities, int capacity);

    [DllImport("me.physics", EntryPoint = "mePhysicsCastCollider")]
    private static extern int NativeCastCollider(void* host, int isServer, void* collider, int colliderSize, float* position, float* rotation, float* direction,
                                                 float maxDistance, uint ignore, uint layerMask, float* hits, uint* entities, int capacity);

    [DllImport("me.physics", EntryPoint = "mePhysicsOverlapCollider")]
    private static extern int NativeOverlapCollider(void* host, int isServer, void* collider, int colliderSize, float* position, float* rotation, uint ignore,
                                                    uint layerMask, uint* results, int capacity);

    [DllImport("me.physics", EntryPoint = "mePhysicsPush")]
    private static extern void NativePush(void* server, uint entity, uint kind, float* value, float* point);

    [DllImport("me.physics", EntryPoint = "mePhysicsExplode")]
    private static extern void NativeExplode(void* server, float* center, float radius, float impulse, float lift, uint ignore, uint layerMask);

    [DllImport("me.physics", EntryPoint = "mePhysicsSetSleeping")]
    private static extern void NativeSetSleeping(void* server, uint entity, int sleeping);

    [DllImport("me.physics", EntryPoint = "mePhysicsBodyState")]
    private static extern int NativeBodyState(void* server, uint entity, float* state);

    private const int HitFloats = 10;   // point (a WorldPosition), normal, distance
    private const int StackHits = 32;   // queries with more room than this allocate

    // The hits a query wrote (HitFloats, whose body and whose collider each) as results.
    private static int CollectHits(Span<RaycastHit> results, float* hits, uint* entities, int count)
    {
        for (int i = 0; i < count; i++)
        {
            float* h = hits + i * HitFloats;
            results[i] = new RaycastHit(new EntityId(entities[2 * i]), *(WorldPosition*)h, new Vector3(h[6], h[7], h[8]), h[9]) { Part = new EntityId(entities[2 * i + 1]) };
        }
        return count;
    }

    /// <summary>
    /// Everything a ray goes through, nearest first: bullets that pierce, "what is between us". Each entity once, where the ray
    /// enters it. <see cref="Raycast"/> is cheaper when only the first one matters.
    /// </summary>
    /// <param name="origin">Start of the ray, in world space.</param>
    /// <param name="direction">Direction of the ray (normalized by the engine).</param>
    /// <param name="maxDistance">How far to look, in meters (<c>float.PositiveInfinity</c>: without an end).</param>
    /// <param name="results">Where the hits go: the nearest ones when there are more than fit.</param>
    /// <param name="ignore">An entity whose colliders the ray passes through.</param>
    /// <param name="layers">Only colliders on these layers (null = every layer). Zones are never hit.</param>
    /// <returns>How many hits were written into <paramref name="results"/>.</returns>
    /// <example>
    /// <code>
    /// Span&lt;RaycastHit&gt; hits = stackalloc RaycastHit[8];
    /// float damage = 60;
    /// foreach (var hit in hits[..Physics.RaycastAll(muzzle, forward, 100f, hits, ignore: shooter)])
    /// {
    ///     if (!World.Has&lt;Health&gt;(hit.Entity)) break;     // a wall stops it
    ///     World.Get&lt;Health&gt;(hit.Entity).Current -= (int)damage;
    ///     damage *= 0.5f;                                 // weaker behind everyone it went through
    /// }
    /// </code>
    /// </example>
    public static int RaycastAll(WorldPosition origin, Vector3 direction, float maxDistance, Span<RaycastHit> results, EntityId ignore = default, LayerMask? layers = null)
    {
        if (results.IsEmpty) return 0;
        float* o = (float*)&origin;
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        int room = results.Length;
        Span<float> hits = room <= StackHits ? stackalloc float[StackHits * HitFloats] : new float[room * HitFloats];
        Span<uint> entities = room <= StackHits ? stackalloc uint[StackHits * 2] : new uint[room * 2];
        fixed (float* h = hits)
        fixed (uint* e = entities)
            return CollectHits(results, h, e, NativeRaycastAll((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, o, d, maxDistance, ignore.Value,
                                                               (layers ?? LayerMask.All).Bits, h, e, room));
    }

    /// <summary>
    /// A shape moved along a ray: the first collider it touches. Any <see cref="Collider"/> shape: a character's capsule ("is the way
    /// free"), a box as wide as a door. The shape stands where an entity with this collider at <paramref name="position"/> would have it,
    /// so <see cref="Collider.Capsule"/> and <see cref="Collider.Box"/> stand on that point. A mesh moves as its convex hull.
    /// </summary>
    /// <param name="shape">The shape; its trigger, layer and ignored entity do not matter here.</param>
    /// <param name="position">Where it starts, in world space.</param>
    /// <param name="rotation">Its rotation.</param>
    /// <param name="direction">Direction to move (normalized by the engine).</param>
    /// <param name="maxDistance">How far to move, in meters (<c>float.PositiveInfinity</c>: without an end).</param>
    /// <param name="hit">The hit, when the method returns true: as of a <see cref="SphereCast"/>.</param>
    /// <param name="ignore">An entity whose colliders it passes through.</param>
    /// <param name="layers">Only colliders on these layers (null = every layer). Zones are never hit.</param>
    /// <returns>True if something was hit.</returns>
    /// <example>
    /// <code>
    /// // can the boss charge 10 m ahead?
    /// var t = World.Get&lt;Transform&gt;(boss);
    /// bool free = !Physics.Cast(Collider.Capsule(1f, 3f), t.Position + new Vector3(0, 0.1f, 0), t.Rotation, t.Forward, 10f, out _, ignore: boss);
    /// </code>
    /// </example>
    public static bool Cast(Collider shape, WorldPosition position, Quaternion rotation, Vector3 direction, float maxDistance, out RaycastHit hit,
                            EntityId ignore = default, LayerMask? layers = null)
    {
        hit = default;
        return CastAll(shape, position, rotation, direction, maxDistance, new Span<RaycastHit>(ref hit), ignore, layers) > 0;
    }

    /// <summary>Like <see cref="Cast"/>, but everything the shape touches on its way: each entity once, nearest first. A sword swing, a car's path.</summary>
    /// <param name="shape">The shape.</param>
    /// <param name="position">Where it starts, in world space.</param>
    /// <param name="rotation">Its rotation.</param>
    /// <param name="direction">Direction to move (normalized by the engine).</param>
    /// <param name="maxDistance">How far to move, in meters (<c>float.PositiveInfinity</c>: without an end).</param>
    /// <param name="results">Where the hits go: the nearest ones when there are more than fit.</param>
    /// <param name="ignore">An entity whose colliders it passes through.</param>
    /// <param name="layers">Only colliders on these layers (null = every layer).</param>
    /// <returns>How many hits were written into <paramref name="results"/>.</returns>
    public static int CastAll(Collider shape, WorldPosition position, Quaternion rotation, Vector3 direction, float maxDistance, Span<RaycastHit> results,
                              EntityId ignore = default, LayerMask? layers = null)
    {
        if (results.IsEmpty) return 0;
        float* p = (float*)&position;
        float* q = stackalloc float[4] { rotation.X, rotation.Y, rotation.Z, rotation.W };
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        int room = results.Length;
        Span<float> hits = room <= StackHits ? stackalloc float[StackHits * HitFloats] : new float[room * HitFloats];
        Span<uint> entities = room <= StackHits ? stackalloc uint[StackHits * 2] : new uint[room * 2];
        fixed (float* h = hits)
        fixed (uint* e = entities)
            return CollectHits(results, h, e, NativeCastCollider((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, &shape, sizeof(Collider), p, q, d,
                                                                 maxDistance, ignore.Value, (layers ?? LayerMask.All).Bits, h, e, room));
    }

    /// <summary>
    /// Entities whose colliders overlap a shape, like <see cref="OverlapSphere"/> with any <see cref="Collider"/>: does a building fit here,
    /// is there room to stand up. The shape stands where an entity at <paramref name="position"/> would have it (see <see cref="Cast"/>).
    /// </summary>
    /// <param name="shape">The shape.</param>
    /// <param name="position">Where it is, in world space.</param>
    /// <param name="rotation">Its rotation.</param>
    /// <param name="results">Where the entities go.</param>
    /// <param name="ignore">An entity left out.</param>
    /// <param name="layers">Only colliders on these layers (null = every layer).</param>
    /// <returns>How many entities were written into <paramref name="results"/>.</returns>
    public static int Overlap(Collider shape, WorldPosition position, Quaternion rotation, Span<EntityId> results, EntityId ignore = default, LayerMask? layers = null)
    {
        if (results.IsEmpty) return 0;
        float* p = (float*)&position;
        float* q = stackalloc float[4] { rotation.X, rotation.Y, rotation.Z, rotation.W };
        fixed (EntityId* r = results)
            return NativeOverlapCollider((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, &shape, sizeof(Collider), p, q, ignore.Value,
                                         (layers ?? LayerMask.All).Bits, (uint*)r, results.Length);
    }

    private enum PushKind : uint { Force = 0, Torque = 1, Impulse = 2, AngularImpulse = 3 }

    private static void Push(EntityId entity, PushKind kind, Vector3 value, WorldPosition? at, string method)
    {
        RequireServer(method);
        float* v = stackalloc float[3] { value.X, value.Y, value.Z };
        var point = at.GetValueOrDefault();
        NativePush((void*)CurrentWorld.NativeHost, entity.Value, (uint)kind, v, at.HasValue ? (float*)&point : null);
    }

    private static void RequireServer(string method)
    {
        if (!CurrentWorld.IsServer) throw new InvalidOperationException($"Physics.{method} works on the server (the client only shows what the server simulates).");
    }

    /// <summary>
    /// Server: pushes a dynamic rigid body once, e.g. a hit or a jump (impulse in N·s, i.e. mass × velocity change). Like every push it acts when the next
    /// physics step begins, so an entity created in the same tick can be pushed right away.
    /// </summary>
    /// <param name="entity">An entity with a dynamic <see cref="RigidBody"/>.</param>
    /// <param name="impulse">Impulse in world space.</param>
    /// <param name="at">Where it hits, in world space: off the center of mass it spins the body too. Null = at the center of mass.</param>
    /// <exception cref="InvalidOperationException">Called on a client.</exception>
    public static void AddImpulse(EntityId entity, Vector3 impulse, WorldPosition? at = null) => Push(entity, PushKind.Impulse, impulse, at, nameof(AddImpulse));

    /// <summary>Server: spins a dynamic rigid body once (N·m·s, i.e. moment of inertia × change of its angular velocity).</summary>
    /// <param name="entity">An entity with a dynamic <see cref="RigidBody"/>.</param>
    /// <param name="impulse">The axis it turns around, in world space; its length is how much.</param>
    /// <exception cref="InvalidOperationException">Called on a client.</exception>
    public static void AddAngularImpulse(EntityId entity, Vector3 impulse) => Push(entity, PushKind.AngularImpulse, impulse, null, nameof(AddAngularImpulse));

    /// <summary>
    /// Server: a force (N) on a dynamic rigid body during the next tick: engines, wind, magnets. Call it in every
    /// <c>OnTick</c> for as long as the force acts; the result does not depend on the tick rate.
    /// </summary>
    /// <param name="entity">An entity with a dynamic <see cref="RigidBody"/>.</param>
    /// <param name="force">Force in world space. An acceleration a needs a × <see cref="GetMass"/>.</param>
    /// <param name="at">Where it pulls, in world space: off the center of mass it turns the body too. Null = at the center of mass.</param>
    /// <exception cref="InvalidOperationException">Called on a client.</exception>
    /// <example>
    /// <code>
    /// // a rocket: its engine pushes along its own Y, from below the center
    /// var t = World.Get&lt;Transform&gt;(rocket);
    /// Physics.AddForce(rocket, Vector3.Transform(Vector3.UnitY, t.Rotation) * 5000f, at: t.Position);
    /// </code>
    /// </example>
    public static void AddForce(EntityId entity, Vector3 force, WorldPosition? at = null) => Push(entity, PushKind.Force, force, at, nameof(AddForce));

    /// <summary>Server: a torque (N·m) on a dynamic rigid body during the next tick; call it in every tick, like <see cref="AddForce"/>.</summary>
    /// <param name="entity">An entity with a dynamic <see cref="RigidBody"/>.</param>
    /// <param name="torque">The axis it turns around, in world space; its length is how strongly.</param>
    /// <exception cref="InvalidOperationException">Called on a client.</exception>
    public static void AddTorque(EntityId entity, Vector3 torque) => Push(entity, PushKind.Torque, torque, null, nameof(AddTorque));

    /// <summary>
    /// Server: pushes every dynamic rigid body within a radius away from a point. Walls do not shield (cast a ray to check), and characters
    /// are not pushed: change their <see cref="CharacterController.Velocity"/>.
    /// </summary>
    /// <param name="center">Where it goes off, in world space.</param>
    /// <param name="radius">How far it reaches, in meters.</param>
    /// <param name="impulse">N·s on a body right at the center; less with the distance, nothing at the radius.</param>
    /// <param name="lift">0 = straight away from the center, 1 = straight up: a little of it makes things fly nicely.</param>
    /// <param name="ignore">An entity left out.</param>
    /// <param name="layers">Only bodies on these layers (null = every layer).</param>
    /// <exception cref="InvalidOperationException">Called on a client.</exception>
    /// <example>
    /// <code>
    /// Physics.Explode(World.Get&lt;Transform&gt;(grenade).Position, radius: 6f, impulse: 400f, lift: 0.3f);
    /// </code>
    /// </example>
    public static void Explode(WorldPosition center, float radius, float impulse, float lift = 0f, EntityId ignore = default, LayerMask? layers = null)
    {
        RequireServer(nameof(Explode));
        float* c = (float*)&center;
        NativeExplode((void*)CurrentWorld.NativeHost, c, radius, impulse, lift, ignore.Value, (layers ?? LayerMask.All).Bits);
    }

    [DllImport("me.physics", EntryPoint = "mePhysicsPreload")]
    private static extern void NativePreload(ulong mesh, int hull);
    [DllImport("me.physics", EntryPoint = "mePhysicsIsLoaded")]
    private static extern int NativeIsLoaded(ulong mesh, int hull);

    /// <summary>
    /// Makes the collision shape of a model in the background, before anything collides with it: a <see cref="Collider"/> added later
    /// gets its body at once. Call it for what comes soon (the next piece of a road, the wreck of a car that burns). The shape is
    /// shared by the server and the clients of this process. Returns at once; asking twice costs nothing.
    /// </summary>
    /// <param name="mesh">The model, as in <see cref="Collider.Mesh"/>. Its collision file must exist already.</param>
    /// <param name="convexHull">The convex hull instead of the triangles: for dynamic bodies and <see cref="ColliderShape.ConvexHull"/>.</param>
    /// <example>
    /// <code>
    /// Physics.Preload(nextPiece);
    /// // some ticks later
    /// if (Physics.IsLoaded(nextPiece)) World.Add(piece, Collider.FromMesh(nextPiece));
    /// </code>
    /// </example>
    public static void Preload(AssetRef mesh, bool convexHull = false) => NativePreload(mesh.Id, convexHull ? 1 : 0);

    /// <summary>Whether the collision shape of a model is in memory (<see cref="Preload"/>, or something collides with it). Never loads anything.</summary>
    /// <param name="mesh">The model, as in <see cref="Collider.Mesh"/>.</param>
    /// <param name="convexHull">Its convex hull instead of the triangles.</param>
    /// <returns>False also for a model without a collision file.</returns>
    public static bool IsLoaded(AssetRef mesh, bool convexHull = false) => NativeIsLoaded(mesh.Id, convexHull ? 1 : 0) != 0;

    /// <summary>Server: wakes up a dynamic body that fell asleep. Touching, pushing and changing it wakes it by itself.</summary>
    /// <param name="entity">An entity with a dynamic <see cref="RigidBody"/>.</param>
    /// <exception cref="InvalidOperationException">Called on a client.</exception>
    public static void WakeUp(EntityId entity)
    {
        RequireServer(nameof(WakeUp));
        NativeSetSleeping((void*)CurrentWorld.NativeHost, entity.Value, 0);
    }

    /// <summary>Server: puts a dynamic body to sleep where it is, even in the air, until something touches it: a stack that must stand when the map starts.</summary>
    /// <param name="entity">An entity with a dynamic <see cref="RigidBody"/>.</param>
    /// <exception cref="InvalidOperationException">Called on a client.</exception>
    public static void Sleep(EntityId entity)
    {
        RequireServer(nameof(Sleep));
        NativeSetSleeping((void*)CurrentWorld.NativeHost, entity.Value, 1);
    }

    private static bool State(EntityId entity, float* state, string method)
    {
        RequireServer(method);
        return NativeBodyState((void*)CurrentWorld.NativeHost, entity.Value, state) != 0;
    }

    /// <summary>Server: true while a dynamic body sleeps (it came to rest and nothing touches it).</summary>
    /// <param name="entity">An entity with a dynamic <see cref="RigidBody"/>.</param>
    /// <returns>False also when the entity has no dynamic body.</returns>
    /// <exception cref="InvalidOperationException">Called on a client.</exception>
    public static bool IsSleeping(EntityId entity)
    {
        float* s = stackalloc float[14];
        return State(entity, s, nameof(IsSleeping)) && s[13] != 0;
    }

    /// <summary>Server: the mass of a dynamic body in kg, also when <see cref="RigidBody.Mass"/> is 0 (from its volume).</summary>
    /// <param name="entity">An entity with a dynamic <see cref="RigidBody"/>.</param>
    /// <returns>0 when the entity has no dynamic body (yet: a new entity gets it in the next physics step).</returns>
    /// <exception cref="InvalidOperationException">Called on a client.</exception>
    public static float GetMass(EntityId entity)
    {
        float* s = stackalloc float[14];
        return State(entity, s, nameof(GetMass)) ? s[0] : 0;
    }

    /// <summary>Server: the center of mass of a dynamic body, in world space.</summary>
    /// <param name="entity">An entity with a dynamic <see cref="RigidBody"/>.</param>
    /// <returns>Zero when the entity has no dynamic body (yet).</returns>
    /// <exception cref="InvalidOperationException">Called on a client.</exception>
    public static WorldPosition GetCenterOfMass(EntityId entity)
    {
        float* s = stackalloc float[14];
        return State(entity, s, nameof(GetCenterOfMass)) ? *(WorldPosition*)(s + 1) : default;
    }

    /// <summary>Server: how fast a point of a dynamic body moves (its velocity and its spin together), in m/s.</summary>
    /// <param name="entity">An entity with a dynamic <see cref="RigidBody"/>.</param>
    /// <param name="point">The point, in world space.</param>
    /// <returns>Zero when the entity has no dynamic body (yet).</returns>
    /// <exception cref="InvalidOperationException">Called on a client.</exception>
    public static Vector3 GetVelocityAt(EntityId entity, WorldPosition point)
    {
        float* s = stackalloc float[14];
        if (!State(entity, s, nameof(GetVelocityAt))) return default;
        return new Vector3(s[7], s[8], s[9]) + Vector3.Cross(new Vector3(s[10], s[11], s[12]), point - *(WorldPosition*)(s + 1));
    }
}
