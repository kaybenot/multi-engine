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
    [Sync(SyncMode.Unreliable), Quantize(-16384f, 16384f, 24)]
    public Vector3 Position;

    [Sync(SyncMode.Unreliable), Quantize(-MathF.PI, MathF.PI, 12)]
    public float Yaw;

    [Sync(SyncMode.Reliable), Quantize(-MathF.PI, MathF.PI, 12)]
    public float Pitch;

    [Sync(SyncMode.Reliable), Quantize(-MathF.PI, MathF.PI, 12)]
    public float Roll;

    [Sync(SyncMode.Reliable)]
    public Vector3 Scale;

    public Transform()
    {
        Position = default;
        Yaw = Pitch = Roll = 0;
        Scale = Vector3.One;
    }
}

/// <summary>
/// What to draw: a model from the project's Assets (drag it onto the field in the editor) and its
/// material: a .mat file or a .shadergraph (used with its default values). No material = the
/// engine's default lit material.
/// </summary>
[Component("MultiEngine.Model")]
public partial struct Model : IComponent
{
    [Sync(SyncMode.Reliable)] public AssetRef Mesh;
    [Sync(SyncMode.Reliable)] public uint Tint;   // RGBA8, multiplied with the model colors
    [Sync(SyncMode.Reliable)] public uint Flags;  // FlagNoShadowCasting, ...
    [Sync(SyncMode.Reliable)] public AssetRef Material;

    /// <summary>Flags bit: the model is not drawn into shadow maps.</summary>
    public const uint FlagNoShadowCasting = 1u << 0;

    public Model()
    {
        Mesh = default;
        Tint = 0xFFFFFFFF;
        Flags = 0;
        Material = default;
    }
}
