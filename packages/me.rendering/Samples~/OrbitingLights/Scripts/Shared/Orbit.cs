using MultiEngine;

namespace Samples.OrbitingLights;

/// <summary>
/// Moves an entity in a circle (the Orbiting Lights sample of package me.rendering). Server only:
/// clients just receive the Transform it changes.
/// </summary>
[Component]
public partial struct Orbit : IComponent
{
    /// <summary>Current angle in radians.</summary>
    public float Angle;
    /// <summary>Radius of the circle in meters.</summary>
    public float Radius;
    /// <summary>Radians per second (negative: the other way round).</summary>
    public float Speed;
    /// <summary>Height above the ground.</summary>
    public float Height;
}
