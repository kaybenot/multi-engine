using System.Numerics;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>Where a ray (<see cref="Physics.Raycast"/>) or a moving sphere (<see cref="Physics.SphereCast"/>) hit a collider.</summary>
/// <param name="Entity">The entity whose body was hit.</param>
/// <param name="Point">The hit point in world space.</param>
/// <param name="Normal">The surface normal at the hit point (unit length, pointing out of the collider).</param>
/// <param name="Distance">Raycast: from the origin to <paramref name="Point"/>. SphereCast: how far the sphere's center moved. In meters.</param>
public readonly record struct RaycastHit(EntityId Entity, Vector3 Point, Vector3 Normal, float Distance)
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

    [DllImport("me.physics", EntryPoint = "mePhysicsAddImpulse")]
    private static extern void NativeAddImpulse(void* server, uint entity, float* impulse);

    /// <summary>First collider hit by a ray. <paramref name="ignore"/>: e.g. the character that shoots.</summary>
    /// <param name="origin">Start of the ray, in world space.</param>
    /// <param name="direction">Direction of the ray (normalized by the engine).</param>
    /// <param name="maxDistance">How far to look, in meters.</param>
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
    public static bool Raycast(Vector3 origin, Vector3 direction, float maxDistance, out RaycastHit hit, EntityId ignore = default, LayerMask? layers = null)
    {
        float* o = stackalloc float[3] { origin.X, origin.Y, origin.Z };
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        float* r = stackalloc float[7];
        uint* entity = stackalloc uint[2];
        if (NativeRaycast((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, o, d, maxDistance, ignore.Value, (layers ?? LayerMask.All).Bits, r, entity) == 0)
        {
            hit = default;
            return false;
        }
        hit = new RaycastHit(new EntityId(entity[0]), new Vector3(r[0], r[1], r[2]), new Vector3(r[3], r[4], r[5]), r[6]) { Part = new EntityId(entity[1]) };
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
    public static int OverlapSphere(Vector3 center, float radius, Span<EntityId> results, EntityId ignore = default, LayerMask? layers = null)
    {
        if (results.IsEmpty) return 0;
        float* c = stackalloc float[3] { center.X, center.Y, center.Z };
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
    public static int OverlapBox(Vector3 center, Vector3 halfExtents, Quaternion rotation, Span<EntityId> results, EntityId ignore = default,
                                 LayerMask? layers = null)
    {
        if (results.IsEmpty) return 0;
        float* c = stackalloc float[3] { center.X, center.Y, center.Z };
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
    /// <param name="maxDistance">How far to move, in meters.</param>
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
    public static bool SphereCast(Vector3 origin, float radius, Vector3 direction, float maxDistance, out RaycastHit hit, EntityId ignore = default,
                                  LayerMask? layers = null)
    {
        float* o = stackalloc float[3] { origin.X, origin.Y, origin.Z };
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        float* r = stackalloc float[7];
        uint* entity = stackalloc uint[2];
        if (NativeSphereCast((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, o, radius, d, maxDistance, ignore.Value,
                             (layers ?? LayerMask.All).Bits, r, entity) == 0)
        {
            hit = default;
            return false;
        }
        hit = new RaycastHit(new EntityId(entity[0]), new Vector3(r[0], r[1], r[2]), new Vector3(r[3], r[4], r[5]), r[6]) { Part = new EntityId(entity[1]) };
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

    /// <summary>Server: pushes a dynamic rigid body (impulse in N·s, i.e. mass × velocity change).</summary>
    /// <param name="entity">An entity with a dynamic <see cref="RigidBody"/>.</param>
    /// <param name="impulse">Impulse in world space.</param>
    /// <exception cref="InvalidOperationException">Called on a client.</exception>
    public static void AddImpulse(EntityId entity, Vector3 impulse)
    {
        if (!CurrentWorld.IsServer) throw new InvalidOperationException("Physics.AddImpulse works on the server (the client only shows what the server simulates).");
        float* i = stackalloc float[3] { impulse.X, impulse.Y, impulse.Z };
        NativeAddImpulse((void*)CurrentWorld.NativeHost, entity.Value, i);
    }
}
