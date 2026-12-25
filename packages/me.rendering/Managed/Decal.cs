using System.Numerics;

namespace MultiEngine;

/// <summary>
/// A picture thrown onto whatever surfaces are in its box: dirt, cracks, blood, road markings. The Transform places, rotates
/// and scales the box; the picture goes along its forward axis (-Z), its top towards the up axis. Models, terrain and
/// see-through surfaces get it, without a mesh of its own. Built into the engine (C++: me::Decal).
/// </summary>
/// <remarks>
/// <para>The material gives the picture. Decals read the properties of the Standard Lit material by their names (base map and
/// color with its opacity, normal map, ORM map, emission); the nodes of a shader graph do not run.</para>
/// <para>For marks that code leaves while the game runs (bullet holes, footprints) use <see cref="Decals"/>: they need no
/// entity, and the oldest make room for new ones.</para>
/// </remarks>
/// <example>
/// <code>
/// // server: a scorch mark that every player sees, also the ones who join later
/// var mark = world.Create();
/// world.Add(mark, new Transform { Position = place, Rotation = Decals.RotationOnto(Vector3.UnitY) });
/// world.Add(mark, new Decal { Material = scorch, Size = new Vector3(3, 3, 1) });
/// </code>
/// </example>
[Component("MultiEngine.Decal")]
public partial struct Decal : IComponent
{
    /// <summary>Meters (times the Transform's scale): width, height, and how deep the box reaches, half in front of its middle and half behind it.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Size;
    /// <summary>Multiplied with the material's color (sRGB); alpha makes it see-through.</summary>
    [Sync(SyncMode.Reliable)] public Color32 Color;
    /// <summary>0..1: how much of the surface it covers.</summary>
    [Sync(SyncMode.Reliable)] public float Opacity;
    /// <summary>Multiplies the material's emission; 0 = none.</summary>
    [Sync(SyncMode.Reliable)] public float Emission;
    /// <summary>1 = the surface takes the decal's color.</summary>
    [Sync(SyncMode.Reliable)] public uint AffectsColor;
    /// <summary>1 = the decal's normal map bends the surface.</summary>
    [Sync(SyncMode.Reliable)] public uint AffectsNormal;
    /// <summary>1 = the surface becomes as smooth and metallic as the decal (a puddle: this alone).</summary>
    [Sync(SyncMode.Reliable)] public uint AffectsSmoothness;
    /// <summary>Degrees between a surface and the plane of the picture beyond which it gets nothing (it fades before): keeps a decal
    /// on a floor from being stretched down the side of a step. 180 = every surface in the box.</summary>
    [Sync(SyncMode.Reliable)] public float MaxAngle;
    /// <summary>0..1: the part of the box's depth over which the decal fades out towards both ends.</summary>
    [Sync(SyncMode.Reliable)] public float DepthFade;
    /// <summary>Meters from the camera beyond which it is not shown (it fades out before); 0 = always shown.</summary>
    [Sync(SyncMode.Reliable)] public float DrawDistance;
    /// <summary>Where decals overlap the higher one covers the others.</summary>
    [Sync(SyncMode.Reliable)] public int Priority;
    /// <summary>Which objects get it: a bit mask matched against <see cref="Model.Layers"/>. Terrain is on layer 0 (1).</summary>
    [Sync(SyncMode.Reliable)] public uint Layers;
    /// <summary>What it looks like (.mat or .shadergraph with the properties of Standard Lit); none = magenta.</summary>
    [AssetType(AssetKind.Material, AssetKind.ShaderGraph)][Sync(SyncMode.Reliable)] public AssetRef Material;

    /// <summary>1 × 1 m, half a meter deep, on every layer, shown up to 100 m away.</summary>
    public Decal()
    {
        Size = new Vector3(1, 1, 0.5f);
        Color = Color32.White;
        Opacity = 1;
        Emission = 1;
        AffectsColor = 1;
        AffectsNormal = 1;
        AffectsSmoothness = 1;
        MaxAngle = 80;
        DepthFade = 0.25f;
        DrawDistance = 100;
        Priority = 0;
        Layers = 0xFFFFFFFF;
        Material = default;
    }
}
