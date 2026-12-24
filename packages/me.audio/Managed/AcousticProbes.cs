using System.Numerics;

namespace MultiEngine;

/// <summary>What an <see cref="AcousticProbes"/> volume bakes.</summary>
[System.Flags]
public enum AcousticProbeFlags : uint
{
    /// <summary>Nothing (the volume does nothing).</summary>
    None = 0,
    /// <summary>The room's reverb at every probe: no ray tracing at run time.</summary>
    Reverb = 1 << 0,
    /// <summary>Paths between the probes: sounds behind walls reach the listener around corners and through doors.</summary>
    Pathing = 1 << 1,
    /// <summary>No probes on the floors: only those placed by hand (<see cref="AcousticProbe"/>).</summary>
    ByHand = 1 << 2,
    /// <summary>Probes along the navigation mesh, only where characters can walk, instead of over every floor. Every
    /// place on the mesh reaches a probe in a straight line, and probes lead through every door. Bake the navigation
    /// mesh first. Does nothing together with <see cref="ByHand"/>.</summary>
    Navigation = 1 << 3,
}

/// <summary>
/// A volume of baked acoustics: probes over the floors inside a box (the entity's Transform, moved by
/// <see cref="Center"/>, of <see cref="Size"/> meters times the scale), <see cref="Spacing"/> meters apart and
/// <see cref="Height"/> above the floor. The editor bakes them from the <see cref="AcousticGeometry"/> around (Bake in
/// the inspector) into <see cref="Data"/>, a .acoustics file in Audio/Acoustics/. Where the listener is inside the
/// volume, the room's reverb comes from the probes and, with <see cref="AcousticProbeFlags.Pathing"/>, sounds behind
/// walls are heard around corners and through doors. Needs Steam Audio (package me.audio.steamaudio). Bake again
/// after the level changed. Volumes larger than <see cref="TileSize"/> are baked in tiles that load around the listener,
/// so one volume can cover a streaming map. Entities with an <see cref="AcousticProbe"/> inside the volume add probes
/// placed by hand; with <see cref="AcousticProbeFlags.Navigation"/> the others follow the navigation mesh.
/// C++: me::AcousticProbes, same name and layout.
/// </summary>
[Component("MultiEngine.AcousticProbes")]
public partial struct AcousticProbes : IComponent
{
    /// <summary>The volume in meters, before the Transform's scale.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Size;
    /// <summary>Meters between probes (smaller: finer, longer to bake, a larger file).</summary>
    [Sync(SyncMode.Reliable)] public float Spacing;
    /// <summary>The volume's center in the entity's space, before the scale.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Center;
    /// <summary>How far above the floor the probes are: where the listener's ears are.</summary>
    [Sync(SyncMode.Reliable)] public float Height;
    /// <summary><see cref="AcousticProbeFlags"/> as a number: what is baked.</summary>
    [Sync(SyncMode.Reliable)] public uint Flags;
    /// <summary>Pathing: the longest path baked between two probes, in meters.</summary>
    [Sync(SyncMode.Reliable)] public float PathRange;
    /// <summary>The baked .acoustics file (none: not baked yet).</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Data;
    /// <summary>A larger volume is baked in tiles of at most this many meters, which load around the listener (0: in one
    /// piece).</summary>
    [Sync(SyncMode.Reliable)] public float TileSize;
    /// <summary>How far a tile reaches into its neighbours, in meters: a sound that far beyond a tile's border is still
    /// heard around corners from inside it.</summary>
    [Sync(SyncMode.Reliable)] public float TileOverlap;
    /// <summary>Tiles nearer to the listener than this many meters are kept in memory (0: all of them, always).</summary>
    [Sync(SyncMode.Reliable)] public float LoadDistance;

    /// <summary>A 20 x 4 x 20 m volume standing on the entity, probes 2 m apart and 1.5 m above the floor, with reverb
    /// and pathing.</summary>
    public AcousticProbes()
    {
        Size = new Vector3(20, 4, 20);
        Spacing = 2;
        Center = new Vector3(0, 2, 0);
        Height = 1.5f;
        Flags = (uint)(AcousticProbeFlags.Reverb | AcousticProbeFlags.Pathing);
        PathRange = 100;
        Data = default;
        TileSize = 64;
        TileOverlap = 16;
        LoadDistance = 64;
    }
}
