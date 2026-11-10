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

/// <summary>
/// What to draw: a model from the project's Assets (drag it onto the field in the editor) and its
/// material: a .mat file or a .shadergraph (used with its default values). No material = the
/// engine's default lit material.
/// </summary>
[Component("MultiEngine.Model")]
public partial struct Model : IComponent
{
    /// <summary>The model asset (an imported .fbx / .gltf / .obj ...).</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Mesh;
    /// <summary>Color multiplied with the model's colors (sRGB, packed as 0xAABBGGRR; white = unchanged).</summary>
    [Sync(SyncMode.Reliable)] public uint Tint;
    /// <summary>Drawing options: a combination of the Flag... constants, e.g. <see cref="FlagNoShadowCasting"/>.</summary>
    [Sync(SyncMode.Reliable)] public uint Flags;
    /// <summary>The material (.mat or .shadergraph); none = the default lit material.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Material;
    /// <summary>Rendering layers (a bit mask, layer 0 = 1): renderer features can draw chosen layers
    /// again, e.g. an outline around layer 1 (Project Settings &gt; Rendering &gt; Renderer Features).</summary>
    [Sync(SyncMode.Reliable)] public uint Layers;

    /// <summary>Flags bit: the model is not drawn into shadow maps.</summary>
    public const uint FlagNoShadowCasting = 1u << 0;

    /// <summary>No mesh yet, white tint, casts shadows, default material.</summary>
    public Model()
    {
        Mesh = default;
        Tint = 0xFFFFFFFF;
        Flags = 0;
        Material = default;
        Layers = 1;
    }
}
