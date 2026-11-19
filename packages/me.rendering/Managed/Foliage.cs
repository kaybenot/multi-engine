namespace MultiEngine;

/// <summary>
/// Many copies of one model drawn without an entity each: grass, bushes, trees, rocks. The copies (their
/// positions relative to this entity, rotations and sizes) are in a .foliage file; the renderer draws them as
/// instances of one mesh. Make them in the editor from entities that show the same model (Hierarchy &gt;
/// Convert to Foliage). Usually Static, one per cell of a streaming map.
/// </summary>
[Component("MultiEngine.Foliage")]
public partial struct Foliage : IComponent
{
    /// <summary>The .foliage file with the copies.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Instances;
    /// <summary>The model every copy shows.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Mesh;
    /// <summary>A material for all copies; <see cref="BuiltinAssets.DefaultLit"/> = the model's own materials (none = the error material).</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Material;
    /// <summary>Meters from the camera beyond which copies are not drawn (0 = always drawn).</summary>
    [Sync(SyncMode.Reliable)] public float MaxDistance;
    /// <summary>1 = the copies cast shadows.</summary>
    [Sync(SyncMode.Reliable)] public uint CastShadows;

    /// <summary>Drawn up to 300 m, casting shadows.</summary>
    public Foliage()
    {
        Instances = default;
        Mesh = default;
        Material = BuiltinAssets.DefaultLit;
        MaxDistance = 300f;
        CastShadows = 1;
    }
}
