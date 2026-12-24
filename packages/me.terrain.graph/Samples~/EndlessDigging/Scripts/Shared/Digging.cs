using System.Numerics;
using MultiEngine;

namespace Samples.EndlessDigging;

/// <summary>Client → server: the shovel, at a point on the ground.</summary>
[ServerRpc] public partial record Dig(Vector3 Point, bool PutBack);

/// <summary>Walks after a player: it finds its way around the holes.</summary>
[Component]
public partial struct Companion : IComponent
{
    /// <summary>Whom it follows.</summary>
    public EntityId Of;
}

/// <summary>What a player carries.</summary>
[Component]
public partial struct Digger : IComponent
{
    /// <summary>Ground in the wheelbarrow, m³.</summary>
    [Sync(SyncMode.Reliable)] public float Carried;
    /// <summary>Seconds until the shovel can be used again.</summary>
    public float Wait;
}
