namespace MultiEngine;

/// <summary>
/// Assets the engine makes itself (never files): meshes for <see cref="Model.Mesh"/> and the default material for
/// <see cref="Model.Material"/>. They have reserved ids and show in the editor's pickers like read-only assets.
/// </summary>
/// <example>
/// <code>
/// World.Add(e, new Model { Mesh = BuiltinAssets.Sphere });  // a 1 m ball with the default material
/// </code>
/// </example>
public static class BuiltinAssets
{
    /// <summary>A 1 m cube standing on the ground (y from 0 to 1): what a new <see cref="Model"/> shows.</summary>
    public static AssetRef Cube => new(0x4D45_0000_0000_0005UL);
    /// <summary>A sphere 1 m wide, standing on the ground.</summary>
    public static AssetRef Sphere => new(0x4D45_0000_0000_0001UL);
    /// <summary>A flat 1 x 1 m square facing up (+Y).</summary>
    public static AssetRef Plane => new(0x4D45_0000_0000_0002UL);
    /// <summary>A cylinder 1 m wide and high, standing on the ground.</summary>
    public static AssetRef Cylinder => new(0x4D45_0000_0000_0003UL);
    /// <summary>A capsule 1 m wide and 2 m high, standing on the ground.</summary>
    public static AssetRef Capsule => new(0x4D45_0000_0000_0004UL);

    /// <summary>
    /// The default material of a new <see cref="Model"/>: every part of an imported model is drawn with the material
    /// its importer made for it; parts without one, built-in meshes and meshes without parts get the engine's
    /// default lit material (vertex colors times the tint). A material of <see cref="AssetRef.None"/> means "none"
    /// and is drawn with the error material (a magenta checker).
    /// </summary>
    public static AssetRef DefaultLit => new(0x4D45_0001_0000_0001UL);
}
