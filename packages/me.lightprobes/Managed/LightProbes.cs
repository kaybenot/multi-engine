using System.Numerics;

namespace MultiEngine;

/// <summary>Where in its box a <see cref="LightProbeVolume"/> has probes.</summary>
public enum ProbePlacement : uint
{
    /// <summary>Everywhere in it.</summary>
    Everywhere = 0,
    /// <summary>Near the entities with a <see cref="LightProbe"/> in the box.</summary>
    Points = 1,
}

/// <summary>
/// A box of light probes (C++: me::LightProbeVolume, package me.lightprobes): the baked light of the places in it, for
/// everything without baked light of its own: characters, particles, fog, water, small objects. The editor bakes it (the button
/// in the Inspector). Its light moves and turns with the entity, so a prefab of a house brings the light of its rooms along,
/// also when the game creates it.
/// </summary>
/// <example>
/// <code>
/// // the lamps of a house go out slowly: the light they gave in its rooms too
/// ref LightProbeVolume probes = ref World.Get&lt;LightProbeVolume&gt;(house);
/// probes.Intensity = Math.Max(probes.Intensity - Time.DeltaTime, 0);
/// </code>
/// </example>
[Component("MultiEngine.LightProbeVolume")]
public partial struct LightProbeVolume : IComponent
{
    /// <summary>The baked light (a .lightprobes file); none: not baked yet, the volume does nothing.</summary>
    [Sync(SyncMode.Reliable), AssetType(AssetKind.LightProbes)] public AssetRef Data;
    /// <summary>The box in meters, along the entity's axes. The entity's scale does not count.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Size;
    /// <summary>The middle of the box, from the entity.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Center;
    /// <summary>Meters between probes where they are closest (at walls and objects, and where the light changes), for the next bake.</summary>
    [Sync(SyncMode.Reliable)] public float Spacing;
    /// <summary>Meters between probes in open places, at most, for the next bake. As small as <see cref="Spacing"/>: as close everywhere.</summary>
    [Sync(SyncMode.Reliable)] public float Widest;
    /// <summary>Where the box has probes, for the next bake.</summary>
    [Sync(SyncMode.Reliable)] public ProbePlacement Placement;
    /// <summary>Times the baked light.</summary>
    [Sync(SyncMode.Reliable)] public float Intensity;
    /// <summary>Meters inside the box' sides over which its light goes over into that of other volumes, or the sky's.</summary>
    [Sync(SyncMode.Reliable)] public float BlendDistance;
    /// <summary>Where volumes overlap the higher one counts. The same: the one with closer probes.</summary>
    [Sync(SyncMode.Reliable)] public int Priority;
    /// <summary>1: the light follows the sky and the sun as they change. The next bake keeps what it needs for that.</summary>
    [Sync(SyncMode.Reliable)] public uint FollowDay;
    /// <summary>Meters from the camera up to which the light is loaded and shown; 0: everywhere.</summary>
    [Sync(SyncMode.Reliable)] public float LoadDistance;

    /// <summary>10 x 4 x 10 m with a probe every meter, and every 8 m where nothing is near.</summary>
    public LightProbeVolume()
    {
        Size = new(10, 4, 10);
        Spacing = 1;
        Intensity = 1;
        BlendDistance = 0.5f;
        Widest = 8;
        LoadDistance = 200;
    }
}

/// <summary>
/// A probe placed by hand (C++: me::LightProbe, package me.lightprobes), for volumes with <see cref="ProbePlacement.Points"/>:
/// the volume whose box it stands in bakes the probes around it. Only the bake reads it.
/// </summary>
[Component("MultiEngine.LightProbe")]
public partial struct LightProbe : IComponent
{
    /// <summary>Meters around it that get light. The 8 nearest probes are always baked.</summary>
    public float Range;

    /// <summary>With a range of 2 m.</summary>
    public LightProbe() => Range = 2;
}
