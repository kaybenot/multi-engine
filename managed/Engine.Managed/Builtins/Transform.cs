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
    [Sync(SyncMode.Unreliable), Angle, Quantize(-MathF.PI, MathF.PI, 12)]
    public float Yaw;

    /// <summary>Rotation around the side axis (X), in radians: looking up / down.</summary>
    [Sync(SyncMode.Reliable), Angle, Quantize(-MathF.PI, MathF.PI, 12)]
    public float Pitch;

    /// <summary>Rotation around the forward axis (Z), in radians: tilting sideways.</summary>
    [Sync(SyncMode.Reliable), Angle, Quantize(-MathF.PI, MathF.PI, 12)]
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

    /// <summary>The direction the entity faces (its -Z axis), length 1. Cameras and lights look along it.</summary>
    public readonly Vector3 Forward
    {
        get
        {
            float cp = MathF.Cos(Pitch);
            return new Vector3(-MathF.Sin(Yaw) * cp, MathF.Sin(Pitch), -MathF.Cos(Yaw) * cp);
        }
    }

    /// <summary>The entity's right (its +X axis), length 1.</summary>
    public readonly Vector3 Right
    {
        get
        {
            float cy = MathF.Cos(Yaw), sy = MathF.Sin(Yaw), cr = MathF.Cos(Roll), sr = MathF.Sin(Roll);
            float sp = MathF.Sin(Pitch), cp = MathF.Cos(Pitch);
            return new Vector3(cy * cr + sy * sp * sr, cp * sr, -sy * cr + cy * sp * sr);
        }
    }

    /// <summary>The entity's up (its +Y axis), length 1.</summary>
    public readonly Vector3 Up => Vector3.Cross(Right, Forward);

    /// <summary>Turns the entity (yaw and pitch, no roll) so it faces <paramref name="target"/>, e.g. a camera looking at the player.</summary>
    /// <param name="target">The point to face.</param>
    public void LookAt(Vector3 target)
    {
        Vector3 d = target - Position;
        float length = d.Length();
        if (length < 1e-5f) return;
        Yaw = MathF.Atan2(-d.X, -d.Z);
        Pitch = MathF.Asin(Math.Clamp(d.Y / length, -1f, 1f));
        Roll = 0;
    }
}
