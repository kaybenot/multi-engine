using System.Numerics;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>Where a ray hit a collider (<see cref="Physics.Raycast"/>).</summary>
/// <param name="Entity">The entity whose collider was hit.</param>
/// <param name="Point">The hit point in world space.</param>
/// <param name="Normal">The surface normal at the hit point (unit length, pointing out of the collider).</param>
/// <param name="Distance">Distance from the ray's origin to <paramref name="Point"/>, in meters.</param>
public readonly record struct RaycastHit(EntityId Entity, Vector3 Point, Vector3 Normal, float Distance);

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
        uint entity = 0;
        if (NativeRaycast((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, o, d, maxDistance, ignore.Value, (layers ?? LayerMask.All).Bits, r, &entity) == 0)
        {
            hit = default;
            return false;
        }
        hit = new RaycastHit(new EntityId(entity), new Vector3(r[0], r[1], r[2]), new Vector3(r[3], r[4], r[5]), r[6]);
        return true;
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
