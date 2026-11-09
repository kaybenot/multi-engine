using System.Numerics;
using MultiEngine.Interop;

namespace MultiEngine;

public readonly record struct RaycastHit(EntityId Entity, Vector3 Point, Vector3 Normal, float Distance);

/// <summary>
/// Physics queries and forces for game code (<c>Physics</c> in every system). Bodies themselves
/// come from components: Collider, RigidBody, CharacterController.
/// Server: the real simulation. Client: the shapes this client sees (for aiming, ground checks).
/// </summary>
public sealed unsafe class Physics
{
    private readonly void* _host;
    private readonly bool _server;

    internal Physics(void* host, bool server)
    {
        _host = host;
        _server = server;
    }

    /// <summary>First collider hit by a ray. <paramref name="ignore"/>: e.g. the character that shoots.</summary>
    public bool Raycast(Vector3 origin, Vector3 direction, float maxDistance, out RaycastHit hit, EntityId ignore = default)
    {
        float* o = stackalloc float[3] { origin.X, origin.Y, origin.Z };
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        float* r = stackalloc float[7];
        uint entity = 0;
        if (Native.Api->Raycast(_host, _server ? 1 : 0, o, d, maxDistance, ignore.Value, r, &entity) == 0)
        {
            hit = default;
            return false;
        }
        hit = new RaycastHit(new EntityId(entity), new Vector3(r[0], r[1], r[2]), new Vector3(r[3], r[4], r[5]), r[6]);
        return true;
    }

    /// <summary>Server: pushes a dynamic rigid body (impulse in N·s, i.e. mass × velocity change).</summary>
    public void AddImpulse(EntityId entity, Vector3 impulse)
    {
        if (!_server) throw new InvalidOperationException("Physics.AddImpulse works on the server (the client only shows what the server simulates).");
        float* i = stackalloc float[3] { impulse.X, impulse.Y, impulse.Z };
        Native.Api->AddImpulse(_host, entity.Value, i);
    }
}
