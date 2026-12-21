using System.Numerics;

namespace MultiEngine;

/// <summary>Materials of <see cref="AcousticGeometry"/> (Steam Audio's presets): how much sound a surface
/// absorbs, scatters and lets through, per frequency band.</summary>
public enum AcousticMaterial : uint
{
    /// <summary>A bit of everything: the default.</summary>
    Generic = 0,
    /// <summary>Brick walls.</summary>
    Brick = 1,
    /// <summary>Concrete: reflects almost everything, lets almost nothing through.</summary>
    Concrete = 2,
    /// <summary>Tiles, ceramics.</summary>
    Ceramic = 3,
    /// <summary>Gravel: absorbs a lot.</summary>
    Gravel = 4,
    /// <summary>Carpet: absorbs the highs.</summary>
    Carpet = 5,
    /// <summary>Glass: windows.</summary>
    Glass = 6,
    /// <summary>Plaster walls.</summary>
    Plaster = 7,
    /// <summary>Wood: doors, floors.</summary>
    Wood = 8,
    /// <summary>Metal: lets more through than stone.</summary>
    Metal = 9,
    /// <summary>Rock, caves.</summary>
    Rock = 10,
}

/// <summary>What an <see cref="AcousticGeometry"/> is shaped like.</summary>
public enum AcousticShape : uint
{
    /// <summary>A box of <see cref="AcousticGeometry.Size"/> at the entity.</summary>
    Box = 0,
    /// <summary>The triangles of a model at the entity's Transform: its collision mesh (what a Mesh collider collides
    /// with) or, without one, its render mesh (skinned models, built-in shapes). Buildings, rocks, anything a box does
    /// not describe.</summary>
    Mesh = 1,
    /// <summary>The entity's terrain (package me.terrain).</summary>
    Terrain = 2,
}

/// <summary>
/// Something sound meets: a wall, a floor, a rock, a door. By default a box at the entity (its Transform's position
/// and rotation, moved by <see cref="Center"/>) of <see cref="Size"/> meters times the Transform's scale. With Steam Audio (package
/// me.audio.steamaudio) sounds behind it are muffled (occlusion), some get through (transmission, by
/// <see cref="Material"/>), and closed spaces get their reverb. It replicates: a door the server opens
/// opens for the sound too. C++: me::AcousticGeometry, same name and layout.
/// </summary>
[Component("MultiEngine.AcousticGeometry")]
public partial struct AcousticGeometry : IComponent
{
    /// <summary>The box in meters, before the Transform's scale.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Size;
    /// <summary>An <see cref="AcousticMaterial"/> as a number.</summary>
    [Sync(SyncMode.Reliable)] public uint Material;
    /// <summary>The box's center in the entity's space, before the scale: <c>(0, height / 2, 0)</c> for a wall or a
    /// door whose model stands on its origin (Modeler shapes, imported models).</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Center;
    /// <summary>An <see cref="AcousticShape"/> as a number: a box (default), the collision mesh of a model, or the
    /// entity's terrain.</summary>
    [Sync(SyncMode.Reliable)] public uint Shape;
    /// <summary><see cref="AcousticShape.Mesh"/>: the model whose triangles sound meets; none = the entity's own
    /// <c>Model</c>.</summary>
    [AssetType(AssetKind.Model)]
    [Sync(SyncMode.Reliable)] public AssetRef Mesh;

    /// <summary>A 1 m box of the generic material.</summary>
    public AcousticGeometry()
    {
        Size = Vector3.One;
        Material = (uint)AcousticMaterial.Generic;
        Center = Vector3.Zero;
        Shape = (uint)AcousticShape.Box;
        Mesh = default;
    }

    /// <summary>A box of <paramref name="size"/> meters of <paramref name="material"/>.</summary>
    /// <param name="size">The box in meters, before the Transform's scale.</param>
    /// <param name="material">What it is made of.</param>
    /// <param name="center">The box's center in the entity's space (default: the entity's position).</param>
    public AcousticGeometry(Vector3 size, AcousticMaterial material, Vector3 center = default)
    {
        Size = size;
        Material = (uint)material;
        Center = center;
        Shape = (uint)AcousticShape.Box;
        Mesh = default;
    }

    /// <summary>The collision mesh of a model (or the entity's terrain) of <paramref name="material"/>.</summary>
    /// <param name="shape"><see cref="AcousticShape.Mesh"/> or <see cref="AcousticShape.Terrain"/>.</param>
    /// <param name="material">What it is made of.</param>
    /// <param name="mesh">Mesh: the model; none = the entity's own <c>Model</c>.</param>
    public AcousticGeometry(AcousticShape shape, AcousticMaterial material, AssetRef mesh = default)
    {
        Size = Vector3.One;
        Material = (uint)material;
        Center = Vector3.Zero;
        Shape = (uint)shape;
        Mesh = mesh;
    }
}
