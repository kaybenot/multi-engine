using System.Numerics;

namespace MultiEngine;

/// <summary>
/// Placement in the world. Built into the engine (C++: me::Transform, same name and layout):
/// interest management uses Position to decide who sees what, clients interpolate Position/Yaw.
/// Angles are in radians. Pitch/Roll/Scale change rarely, so they are sent reliably.
/// </summary>
[Component("MultiEngine.Transform")]
public partial struct Transform : IComponent
{
    /// <summary>Position in meters (Y is up). Replicated often, quantized to about 2 mm within ±16 km.</summary>
    [Sync(SyncMode.Unreliable), Quantize(-16384f, 16384f, 24)]
    public Vector3 Position;

    /// <summary>Rotation around the vertical axis (Y), in radians. 0 = facing -Z.</summary>
    [Sync(SyncMode.Unreliable), Quantize(-MathF.PI, MathF.PI, 12)]
    public float Yaw;

    /// <summary>Rotation around the side axis (X), in radians: looking up / down.</summary>
    [Sync(SyncMode.Reliable), Quantize(-MathF.PI, MathF.PI, 12)]
    public float Pitch;

    /// <summary>Rotation around the forward axis (Z), in radians: tilting sideways.</summary>
    [Sync(SyncMode.Reliable), Quantize(-MathF.PI, MathF.PI, 12)]
    public float Roll;

    /// <summary>Size multiplier along X, Y and Z (also scales colliders).</summary>
    [Sync(SyncMode.Reliable)]
    public Vector3 Scale;

    /// <summary>At the origin, not rotated, scale 1.</summary>
    public Transform()
    {
        Position = default;
        Yaw = Pitch = Roll = 0;
        Scale = Vector3.One;
    }
}
