using MultiEngine;

namespace Samples.Crowd;

/// <summary>
/// Spawns the crowd around its entity and switches it between wandering and gathering. Its state lives here (not
/// in the system), so it survives a hot reload; zeros (as in the scene file) mean "not spawned yet, wandering".
/// </summary>
[Component]
public partial struct CrowdSpawner : IComponent
{
    /// <summary>How many walkers (300 in the sample's scene).</summary>
    public int Count;
    /// <summary>1 once the walkers are there.</summary>
    public int Spawned;
    /// <summary>1 while everyone goes to one gate.</summary>
    public int Gathering;
    /// <summary>The gate they go to next (<see cref="CrowdGate.Order"/>).</summary>
    public int Gate;
    /// <summary>Seconds until the crowd switches between wandering and gathering.</summary>
    public float Timer;
}

/// <summary>A place the whole crowd goes to (an entity with a Transform).</summary>
[Component]
public partial struct CrowdGate : IComponent
{
    /// <summary>The gates are visited in this order.</summary>
    public int Order;
}

/// <summary>One walker of the crowd.</summary>
[Component]
public partial struct Walker : IComponent
{
    /// <summary>Seconds until it picks another place to wander to.</summary>
    public float Timer;
}
