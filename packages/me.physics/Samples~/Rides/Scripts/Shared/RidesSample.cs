using MultiEngine;

namespace Samples.Rides;

/// <summary>
/// State of the Rides sample (package me.physics): where the lift goes next. Kept in a component, not in the
/// system, so it survives a hot reload. No [Sync]: only the server needs it.
/// </summary>
[Component]
public partial struct RidesSample : IComponent
{
    /// <summary>The lift's cabin (its Joint's position motor is driven by the sample).</summary>
    public EntityId Lift;
    /// <summary>The mine cart.</summary>
    public EntityId Cart;
    /// <summary>The cable car's cabin.</summary>
    public EntityId Cabin;
    /// <summary>The cable it hangs on.</summary>
    public EntityId Cable;
    /// <summary>Seconds until the lift leaves its floor.</summary>
    public float Wait;
}
