using MultiEngine;

namespace Samples.ZonesAndQueries;

/// <summary>
/// A launch pad of the Zones and Queries sample (package me.physics): a zone that throws up what
/// comes into it. No [Sync]: only the server needs it.
/// </summary>
[Component]
public partial struct LaunchPad : IComponent
{
    /// <summary>Upward speed given to what enters, m/s.</summary>
    public float Speed;
}

/// <summary>State of the sample: when the next blast goes off (a component, so it survives a hot reload).</summary>
[Component]
public partial struct BlastClock : IComponent
{
    /// <summary>Seconds until the next blast.</summary>
    public float Next;
}
