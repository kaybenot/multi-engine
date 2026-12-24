namespace MultiEngine;

/// <summary>
/// What to draw: a model from the project's Assets (drag it onto the field in the editor) or a built-in mesh
/// (<see cref="BuiltinAssets"/>), and its material: a .mat file, a .shadergraph (used with its default values) or
/// <see cref="BuiltinAssets.DefaultLit"/>. A new Model is the built-in cube with Default Lit. None
/// (<see cref="AssetRef.None"/>) is never filled in silently: no mesh draws nothing, no material draws the error
/// material (a magenta checker) with a warning in the console.
/// </summary>
[Component("MultiEngine.Model")]
public partial struct Model : IComponent
{
    /// <summary>The model asset (an imported .fbx / .gltf / .obj ...) or a built-in mesh; none = nothing is drawn.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Mesh;
    /// <summary>Color multiplied with the model's colors (sRGB, packed as 0xAABBGGRR; white = unchanged).</summary>
    [Sync(SyncMode.Reliable)] public Color32 Tint;
    /// <summary>Drawing options: a combination of the Flag... constants, e.g. <see cref="FlagNoShadowCasting"/>.</summary>
    [Sync(SyncMode.Reliable)] public uint Flags;
    /// <summary>The material (.mat, .shadergraph or <see cref="BuiltinAssets.DefaultLit"/>); none = the error material.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Material;
    /// <summary>Rendering layers (a bit mask, layer 0 = 1): renderer features can draw chosen layers
    /// again, e.g. an outline around layer 1 (Project Settings &gt; Rendering &gt; Renderer Features).</summary>
    [Sync(SyncMode.Reliable)] public uint Layers;

    /// <summary>Flags bit: the model is not drawn into shadow maps.</summary>
    public const uint FlagNoShadowCasting = 1u << 0;
    /// <summary>Flags bit: the mouse and fingers reach in-game screens (UI documents in render textures) behind the
    /// model. For what is always in front of the camera: the player's own hands, a weapon.</summary>
    public const uint FlagPointerPasses = 1u << 1;

    /// <summary>The built-in cube, white tint, casts shadows, <see cref="BuiltinAssets.DefaultLit"/>.</summary>
    public Model()
    {
        Mesh = BuiltinAssets.Cube;
        Tint = 0xFFFFFFFF;
        Flags = 0;
        Material = BuiltinAssets.DefaultLit;
        Layers = 1;
    }
}
