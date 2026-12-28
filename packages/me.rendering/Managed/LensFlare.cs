namespace MultiEngine;

/// <summary>
/// How a light looks through the lens: on an entity with a <see cref="DirectionalLight"/>, <see cref="PointLight"/>,
/// <see cref="SpotLight"/> or <see cref="AreaLight"/>. The Lens Flare effect of a volume shows it (it is off until a volume turns
/// it on). Built into the engine (C++: me::LensFlare).
/// </summary>
/// <remarks>
/// Lights without this component show the effect's own look, unless the effect is set to lights with the component only
/// (<c>lensFlare.lights</c>). A light whose own <c>LensFlare</c> is 0 (<see cref="PointLight.LensFlare"/>) shows none, with or without
/// this component. The brightness follows from the light that reaches the camera, so a weak lamp far away shows none.
/// </remarks>
/// <example>
/// <code>
/// // the headlights of a car: a look of their own, twice as strong
/// world.Add(headlight, new LensFlare { Look = Headlight, Intensity = 2 });
/// // a light that only brightens a dark corner: no lamp is there to be seen
/// world.Add(fill, new PointLight { Intensity = 300, Range = 4, LensFlare = 0 });
/// </code>
/// </example>
[Component("MultiEngine.LensFlare")]
public partial struct LensFlare : IComponent
{
    /// <summary>Multiplies the brightness of the flare; 0 = this light shows none.</summary>
    [Sync(SyncMode.Reliable)] public float Intensity;
    /// <summary>Meters: how big the lamp is. The flare fades while something covers this much of it. Not used by directional lights.</summary>
    [Sync(SyncMode.Reliable)] public float Size;
    /// <summary>What it looks like (.lensflare); none = what the Lens Flare effect says.</summary>
    [AssetType(AssetKind.LensFlare)][Sync(SyncMode.Reliable)] public AssetRef Look;

    /// <summary>As bright as the lens makes it, for a lamp of 10 cm, with the effect's look.</summary>
    public LensFlare()
    {
        Intensity = 1;
        Size = 0.1f;
        Look = default;
    }
}
