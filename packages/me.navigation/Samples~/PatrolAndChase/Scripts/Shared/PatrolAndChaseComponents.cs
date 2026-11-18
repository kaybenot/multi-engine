using System.Numerics;
using MultiEngine;

namespace Samples.PatrolAndChase;

/// <summary>What the guard is doing.</summary>
public enum GuardMode : uint
{
    /// <summary>Walking from one patrol point to the next.</summary>
    Patrol = 0,
    /// <summary>Running after something it sees.</summary>
    Chase = 1,
    /// <summary>Lost sight of it: goes where it saw it last, then back to the patrol.</summary>
    Search = 2,
}

/// <summary>
/// A point of the guard's patrol, in the scene (an entity with a Transform). The guard walks them in the order of
/// <see cref="Order"/> and starts again.
/// </summary>
[Component]
public partial struct PatrolPoint : IComponent
{
    /// <summary>0 = first.</summary>
    public int Order;
}

/// <summary>
/// The guard of the sample, and its state (kept in a component, not in the system: it survives a hot reload). Every
/// field starts at zero in the scene file, which is a valid start: patrolling, towards the first point.
/// </summary>
[Component]
public partial struct Guard : IComponent
{
    /// <summary>Patrol, chase or search.</summary>
    public GuardMode Mode;
    /// <summary>The patrol point it goes to next.</summary>
    public int NextPoint;
    /// <summary>What it chases (an entity with <see cref="Chaseable"/>).</summary>
    public EntityId Target;
    /// <summary>Where it saw its target last.</summary>
    public Vector3 LastSeen;
    /// <summary>Chase: seconds until the path to the target is updated. Search: seconds until it gives up.</summary>
    public float Timer;
}

/// <summary>Something the guard chases when it sees it. Add it to the player's character to be chased too.</summary>
[Component]
public partial struct Chaseable : IComponent
{
    /// <summary>Not used (a component needs a field).</summary>
    public byte Unused;
}

/// <summary>The runner: wanders around and runs away from a guard that chases it.</summary>
[Component]
public partial struct Runner : IComponent
{
    /// <summary>Seconds until it picks another place to go.</summary>
    public float Timer;
}
