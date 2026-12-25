using System.Numerics;

namespace MultiEngine;

/// <summary>When a <see cref="ReflectionProbe"/> takes its picture.</summary>
public enum ReflectionProbeMode : uint
{
    /// <summary>In the editor, into a .reflectionprobe file: costs nothing while the game runs. A probe that was never baked takes one picture when it is first seen.</summary>
    Baked = 0,
    /// <summary>In the game when it is first seen, then after <see cref="ReflectionProbe.RequestRefresh"/> or when it moves: a door that opens, a light that is switched on, generated rooms.</summary>
    OnDemand = 1,
    /// <summary>In the game, again and again: moving things show in it. It costs drawing the scene once more every frame, at the size of the probe.</summary>
    Live = 2,
}

/// <summary>
/// What shiny surfaces in a box reflect: the surroundings of one place in it, stretched to the box so that walls, windows and
/// floors appear where they are. The Transform places, rotates and scales the box; make it the size of the room. Screen-space
/// reflections go first where they find something, the sky fills what the probe saw of it and everything outside of probes.
/// Built into the engine (C++: me::ReflectionProbe).
/// </summary>
/// <example>
/// <code>
/// // client: the power is back, the room looks different now
/// ref var probe = ref world.Get&lt;ReflectionProbe&gt;(room);
/// probe.RequestRefresh();
/// </code>
/// </example>
[Component("MultiEngine.ReflectionProbe")]
public partial struct ReflectionProbe : IComponent
{
    /// <summary>Size of the box in meters (times the Transform's scale), up to the walls of the room.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Size;
    /// <summary>Where the picture is taken: meters from the middle of the box, along its axes.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 CaptureOffset;
    /// <summary>Meters outside the box over which the probe fades out: how long the transition to the next one is.</summary>
    [Sync(SyncMode.Reliable)] public float BlendDistance;
    /// <summary>1 = the picture is stretched to the box, 0 = as if everything in it were far away (outdoors).</summary>
    [Sync(SyncMode.Reliable)] public uint BoxProjection;
    /// <summary>Multiplies the reflections (1 = as bright as the room).</summary>
    [Sync(SyncMode.Reliable)] public float Intensity;
    /// <summary>
    /// 0..1: how much the brightness follows the light of the place a surface is in (a dark corner reflects less than the middle
    /// of the room). It needs that light to be known: screen-space GI, light probes or lightmaps.
    /// </summary>
    [Sync(SyncMode.Reliable)] public float BrightnessAdaptation;
    /// <summary>Where boxes overlap the higher one covers the others; with the same priority the smaller box does.</summary>
    [Sync(SyncMode.Reliable)] public int Priority;
    /// <summary>Meters from the camera to the box beyond which the probe is not shown (it fades out before); 0 = always shown.</summary>
    [Sync(SyncMode.Reliable)] public float DrawDistance;
    /// <summary>When the picture is taken.</summary>
    [Sync(SyncMode.Reliable)] public ReflectionProbeMode Mode;
    /// <summary>Counts <see cref="RequestRefresh"/> calls: every change takes a new picture.</summary>
    [Sync(SyncMode.Reliable)] public uint RefreshRequest;
    /// <summary>The picture taken in the editor (.reflectionprobe).</summary>
    [AssetType(AssetKind.ReflectionProbe)][Sync(SyncMode.Reliable)] public AssetRef Baked;

    /// <summary>A 10 × 4 × 10 m room, baked, with a transition of 0.25 m, shown up to 100 m away.</summary>
    public ReflectionProbe()
    {
        Size = new Vector3(10, 4, 10);
        CaptureOffset = default;
        BlendDistance = 0.25f;
        BoxProjection = 1;
        Intensity = 1;
        BrightnessAdaptation = 1;
        Priority = 0;
        DrawDistance = 100;
        Mode = ReflectionProbeMode.Baked;
        RefreshRequest = 0;
        Baked = default;
    }

    /// <summary>
    /// Takes a new picture in the next frames, in every mode (a baked probe then shows it instead of its file until the map is
    /// loaded again). On the server this refreshes the probe for every player.
    /// </summary>
    public void RequestRefresh() => RefreshRequest++;
}
