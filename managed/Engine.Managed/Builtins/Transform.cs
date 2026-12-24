using System.Numerics;

namespace MultiEngine;

/// <summary>
/// Placement in the world. Built into the engine (C++: me::Transform, same name and layout):
/// interest management uses Position to decide who sees what, clients interpolate Position and
/// Rotation between server updates. The rotation is a quaternion; <see cref="Yaw"/>,
/// <see cref="Pitch"/> and <see cref="Roll"/> read and change it as angles (radians).
/// </summary>
/// <example>
/// <code>
/// ref var t = ref World.Get&lt;Transform&gt;(entity);
/// t.Yaw += 2f * dt;                                    // turn around the vertical axis
/// t.Position += t.Forward * 3f * dt;                   // walk where it faces
/// t.Rotation = Quaternion.CreateFromAxisAngle(Vector3.UnitX, 0.3f) * t.Rotation;  // any rotation
/// </code>
/// </example>
[Component("MultiEngine.Transform")]
public partial struct Transform : IComponent
{
    /// <summary>
    /// Position in meters (Y is up), exact at any distance from the origin; it is used like a <see cref="Vector3"/>.
    /// Replicated often, in steps of about 2 mm within ±16 km (both in Project Settings > Network).
    /// </summary>
    [Sync(SyncMode.Unreliable), Quantize(-16384f, 16384f, 24)]
    public WorldPosition Position;

    /// <summary>
    /// Orientation (a unit quaternion; identity faces -Z). Replicated with the position (32 bits,
    /// "smallest three") and interpolated with slerp on clients.
    /// </summary>
    [Sync(SyncMode.Unreliable)]
    public Quaternion Rotation;

    /// <summary>Size multiplier along X, Y and Z (also scales colliders).</summary>
    [Sync(SyncMode.Reliable)]
    public Vector3 Scale;

    /// <summary>At the origin, not rotated, scale 1.</summary>
    public Transform()
    {
        Position = default;
        Rotation = Quaternion.Identity;
        Scale = Vector3.One;
    }

    /// <summary>Rotation around the vertical axis (Y), in radians. 0 = facing -Z.</summary>
    /// <remarks>Setting it keeps <see cref="Pitch"/> and <see cref="Roll"/>.</remarks>
    public float Yaw
    {
        readonly get { ToYawPitchRoll(Rotation, out float yaw, out _, out _); return yaw; }
        set { ToYawPitchRoll(Rotation, out _, out float pitch, out float roll); Rotation = FromYawPitchRoll(value, pitch, roll); }
    }

    /// <summary>Rotation around the side axis (X), in radians: looking up (positive) / down. Within ±π/2.</summary>
    /// <remarks>Setting it keeps <see cref="Yaw"/> and <see cref="Roll"/>.</remarks>
    public float Pitch
    {
        readonly get { ToYawPitchRoll(Rotation, out _, out float pitch, out _); return pitch; }
        set { ToYawPitchRoll(Rotation, out float yaw, out _, out float roll); Rotation = FromYawPitchRoll(yaw, value, roll); }
    }

    /// <summary>Rotation around the forward axis (Z), in radians: tilting sideways.</summary>
    /// <remarks>Setting it keeps <see cref="Yaw"/> and <see cref="Pitch"/>.</remarks>
    public float Roll
    {
        readonly get { ToYawPitchRoll(Rotation, out _, out _, out float roll); return roll; }
        set { ToYawPitchRoll(Rotation, out float yaw, out float pitch, out _); Rotation = FromYawPitchRoll(yaw, pitch, value); }
    }

    /// <summary>The direction the entity faces (its -Z axis), length 1. Cameras and lights look along it.</summary>
    public readonly Vector3 Forward => Vector3.Transform(-Vector3.UnitZ, Rotation);

    /// <summary>The entity's right (its +X axis), length 1.</summary>
    public readonly Vector3 Right => Vector3.Transform(Vector3.UnitX, Rotation);

    /// <summary>The entity's up (its +Y axis), length 1.</summary>
    public readonly Vector3 Up => Vector3.Transform(Vector3.UnitY, Rotation);

    /// <summary>Turns the entity (yaw and pitch, no roll) so it faces <paramref name="target"/>, e.g. a camera looking at the player.</summary>
    /// <param name="target">The point to face.</param>
    public void LookAt(WorldPosition target)
    {
        Vector3 d = target - Position;
        float length = d.Length();
        if (length < 1e-5f) return;
        Rotation = FromYawPitchRoll(MathF.Atan2(-d.X, -d.Z), MathF.Asin(Math.Clamp(d.Y / length, -1f, 1f)), 0);
    }

    /// <summary>
    /// A rotation from angles in radians: yaw around Y, then pitch around the turned X, then roll
    /// around the turned Z (the engine's order, the same as <see cref="Quaternion.CreateFromYawPitchRoll"/>).
    /// </summary>
    /// <param name="yaw">Around the vertical axis; 0 faces -Z.</param>
    /// <param name="pitch">Up (positive) / down.</param>
    /// <param name="roll">Sideways tilt.</param>
    /// <returns>The rotation.</returns>
    public static Quaternion FromYawPitchRoll(float yaw, float pitch = 0, float roll = 0) =>
        Quaternion.CreateFromYawPitchRoll(yaw, pitch, roll);

    /// <summary>The angles of a rotation (inverse of <see cref="FromYawPitchRoll"/>; pitch within ±π/2).</summary>
    /// <param name="rotation">A unit quaternion.</param>
    /// <param name="yaw">Around the vertical axis.</param>
    /// <param name="pitch">Up / down.</param>
    /// <param name="roll">Sideways tilt (0 when looking straight up or down).</param>
    public static void ToYawPitchRoll(Quaternion rotation, out float yaw, out float pitch, out float roll)
    {
        Quaternion q = rotation;
        float xx = q.X * q.X, yy = q.Y * q.Y, zz = q.Z * q.Z;
        float xy = q.X * q.Y, xz = q.X * q.Z, yz = q.Y * q.Z, wx = q.W * q.X, wy = q.W * q.Y, wz = q.W * q.Z;
        float r00 = 1 - 2 * (yy + zz), r02 = 2 * (xz + wy), r10 = 2 * (xy + wz), r11 = 1 - 2 * (xx + zz);
        float r12 = 2 * (yz - wx), r20 = 2 * (xz - wy), r22 = 1 - 2 * (xx + yy);
        float sp = -r12;
        if (MathF.Abs(sp) > 0.99999f)
        {
            pitch = MathF.CopySign(MathF.PI / 2, sp);
            yaw = MathF.Atan2(-r20, r00);
            roll = 0;
            return;
        }
        pitch = MathF.Asin(sp);
        yaw = MathF.Atan2(r02, r22);
        roll = MathF.Atan2(r10, r11);
    }
}
