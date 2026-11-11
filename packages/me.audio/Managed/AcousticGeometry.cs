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

/// <summary>
/// Something sound meets: a wall, a floor, a rock, a door. A box at the entity (its Transform's position
/// and rotation) of <see cref="Size"/> meters times the Transform's scale. With Steam Audio (package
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

    /// <summary>A 1 m box of the generic material.</summary>
    public AcousticGeometry()
    {
        Size = Vector3.One;
        Material = (uint)AcousticMaterial.Generic;
    }

    /// <summary>A box of <paramref name="size"/> meters of <paramref name="material"/>.</summary>
    public AcousticGeometry(Vector3 size, AcousticMaterial material)
    {
        Size = size;
        Material = (uint)material;
    }
}
