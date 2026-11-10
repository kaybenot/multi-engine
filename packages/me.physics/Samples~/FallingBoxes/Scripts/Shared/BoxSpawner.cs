using MultiEngine;

namespace Samples.FallingBoxes;

/// <summary>
/// State of the Falling Boxes sample (package me.physics): when the next box gets kicked.
/// Kept in a component, not in the system, so it survives a hot reload. No [Sync]: only the
/// server needs it.
/// </summary>
[Component]
public partial struct BoxSpawner : IComponent
{
    /// <summary>Seconds until the next kick.</summary>
    public float NextKick;
    /// <summary>How many kicks so far (picks the next box).</summary>
    public uint Kicks;
}
