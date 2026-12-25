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

/// <summary>What the bake of a <see cref="LightProbeVolume"/> sees.</summary>
public enum ProbeScope : uint
{
    /// <summary>Everything around it.</summary>
    World = 0,
    /// <summary>
    /// Only what lies entirely in its box: a prefab that can be placed and turned anywhere. It takes the light of the day there,
    /// and that of the <see cref="LightProbeField"/> around it.
    /// </summary>
    Prefab = 1,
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
    /// <summary>What its bake sees, for the next bake. <see cref="ProbeScope.Prefab"/>: only what lies in the box.</summary>
    [Sync(SyncMode.Reliable)] public ProbeScope Scope;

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

/// <summary>How much of the light a <see cref="LightProbeField"/> works out.</summary>
public enum ProbeFieldQuality : uint
{
    /// <summary><see cref="Full"/> on graphics cards that trace rays in hardware, <see cref="Sky"/> on others.</summary>
    Auto = 0,
    /// <summary>The sky, the sun and lamps, with what surfaces reflect of them.</summary>
    Full = 1,
    /// <summary>How much of the sky every place sees, with few rays: caves and rooms get dark, nothing is reflected of lamps.</summary>
    Sky = 2,
}

/// <summary>
/// Light probes around the cameras, worked out on the graphics card while the game runs (C++: me::LightProbeField, package
/// me.lightprobes): for worlds that are generated, dug and built in. One in the world is enough, on any entity; where it stands
/// does not matter. Nothing has to be told that the world changed: static models, meshes made in code and terrains are looked
/// through all the time, and probes near a change are worked out again. Models count when they have the Static marker.
/// </summary>
/// <example>
/// <code>
/// // on the server, once the world is made: everyone who joins gets it
/// EntityId light = World.Create();
/// World.Add(light, new LightProbeField { Range = 96 });
/// </code>
/// </example>
[Component("MultiEngine.LightProbeField")]
public partial struct LightProbeField : IComponent
{
    /// <summary>Meters between probes. Half of it: eight times the work.</summary>
    [Sync(SyncMode.Reliable)] public float Spacing;
    /// <summary>Meters around a camera, on the ground, that get probes. Beyond, the light of the sky takes over.</summary>
    [Sync(SyncMode.Reliable)] public float Range;
    /// <summary>Meters above and below a camera that get probes.</summary>
    [Sync(SyncMode.Reliable)] public float Height;
    /// <summary>Meters around a change of the world in which probes are worked out again.</summary>
    [Sync(SyncMode.Reliable)] public float Reach;
    /// <summary>How much of the light is worked out.</summary>
    [Sync(SyncMode.Reliable)] public ProbeFieldQuality Quality;
    /// <summary>Rays per probe for each kind of light. More: less noise, more time until the light is there.</summary>
    [Sync(SyncMode.Reliable)] public uint Samples;
    /// <summary>Surfaces light visits at most.</summary>
    [Sync(SyncMode.Reliable)] public uint Bounces;
    /// <summary>
    /// Places of the sun every probe keeps once the sun moves, so that the day goes on without new rays. A sun that stands still
    /// takes one. 0: a moving sun is not reflected by surfaces.
    /// </summary>
    [Sync(SyncMode.Reliable)] public uint Suns;
    /// <summary>Milliseconds of a frame on the graphics card while there is something to work out, about.</summary>
    [Sync(SyncMode.Reliable)] public float GpuTime;
    /// <summary>Times the light.</summary>
    [Sync(SyncMode.Reliable)] public float Intensity;
    /// <summary>Among volumes that overlap, as <see cref="LightProbeVolume.Priority"/>. -1: volumes baked in the editor count first.</summary>
    [Sync(SyncMode.Reliable)] public int Priority;

    /// <summary>A probe every 2 m, up to 64 m away.</summary>
    public LightProbeField()
    {
        Spacing = 2;
        Range = 64;
        Height = 32;
        Reach = 16;
        Samples = 64;
        Bounces = 4;
        Suns = 12;
        GpuTime = 1.5f;
        Intensity = 1;
        Priority = -1;
    }
}
