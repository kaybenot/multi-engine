namespace MultiEngine;

/// <summary>
/// The baked light of a scene (C++: me::Lightmaps, package me.lightmaps), on any entity of it. The Lightmaps window of the
/// editor bakes it and adds this component. With <see cref="Next"/> and <see cref="Blend"/> the light goes over into another
/// bake of the same place: day and night, the power that fails.
/// </summary>
/// <example>
/// <code>
/// // the power fails: half a second later the hall shows the bake without its lamps
/// ref Lightmaps light = ref World.Get&lt;Lightmaps&gt;(hall);
/// light.Next = withoutPower;
/// light.Blend = Math.Min(light.Blend + Time.DeltaTime * 2, 1);
/// </code>
/// </example>
[Component("MultiEngine.Lightmaps")]
public partial struct Lightmaps : IComponent
{
    /// <summary>The bake that is shown (a .lightmap file).</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Data;
    /// <summary>The bake it goes over into; none: only <see cref="Data"/>. Their pages must have one size.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Next;
    /// <summary>How far it has gone over: 0 = all of <see cref="Data"/>, 1 = all of <see cref="Next"/>. In between both are in memory.</summary>
    [Sync(SyncMode.Reliable)] public float Blend;
    /// <summary>Times the light of both.</summary>
    [Sync(SyncMode.Reliable)] public float Strength;
    /// <summary>Graphics memory for the pages, in megabytes. What does not fit is shown from its small version; the nearest pages come first.</summary>
    [Sync(SyncMode.Reliable)] public float MemoryMB;
    /// <summary>Seconds a page that has just loaded takes to replace its small version.</summary>
    [Sync(SyncMode.Reliable)] public float Fade;

    /// <summary>At its own strength, with 256 MB for pages.</summary>
    public Lightmaps()
    {
        Strength = 1;
        MemoryMB = 256;
        Fade = 0.5f;
    }
}
