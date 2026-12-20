using MultiEngine;

namespace Samples.Joints;

/// <summary>
/// State of the Joints sample (package me.physics): when the door turns around next. Kept in a component, not in
/// the system, so it survives a hot reload. No [Sync]: only the server needs it.
/// </summary>
[Component]
public partial struct JointsSample : IComponent
{
    /// <summary>Seconds until the door's motor turns the other way.</summary>
    public float NextSwing;
    /// <summary>The door (its Joint's motor is driven by the sample).</summary>
    public EntityId Door;
    /// <summary>The heavy ball that is dropped on the weld.</summary>
    public EntityId Ball;
}
