namespace MultiEngine;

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
    [Sync(SyncMode.Reliable)] public Color32 Tint;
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
