namespace MultiEngine;

/// <summary>What a light does once the scene's light is baked (lightmaps, light probes). Without a bake every light is live.</summary>
public enum LightMode : uint
{
    /// <summary>Drawn every frame, light and shadows. It may move and change; only screen-space GI bounces it.</summary>
    Live = 0,
    /// <summary>Drawn every frame, with its bounced light from the bake. It must not move; small changes of it are fine.</summary>
    Mixed = 1,
    /// <summary>All of it is in the bake: it costs nothing while the game runs, and lights moving objects through light probes. Changes in the game do nothing.</summary>
    Baked = 2,
}

/// <summary>
/// The sun: light from one direction. Built into the engine (C++: me::DirectionalLight, same name
/// and layout). The entity's Transform aims it (Yaw/Pitch; the light travels along -Z). The
/// renderer uses the first one it finds; shader graphs read it through the Main Light node.
/// Lights reach every client regardless of distance: rotating the sun on the server is the time
/// of day every player sees. Only the main light casts shadows (cascaded shadow maps, set up in
/// Project Settings > Rendering).
/// </summary>
/// <remarks>Light units are physical: the sun and the ambient light in lux, point /
/// spot / area lights in lumens; how bright that looks is the camera's exposure (a Volume's
/// Exposure effect, EV100). With a Physically Based Sky the intensity is the sun above the
/// atmosphere: the air dims and reddens it near the horizon.</remarks>
[Component("MultiEngine.DirectionalLight")]
public partial struct DirectionalLight : IComponent
{
    /// <summary>Color in sRGB, packed as 0xAABBGGRR (red in the lowest byte; alpha unused).</summary>
    [Sync(SyncMode.Reliable)] public Color32 Color;
    /// <summary>Illuminance in lux (a clear day ~100000, overcast ~10000, sunset ~1000, full moon ~0.3).</summary>
    [Sync(SyncMode.Reliable)] public float Intensity;
    /// <summary>1 = casts shadows, 0 = does not.</summary>
    [Sync(SyncMode.Reliable)] public uint CastShadows;
    /// <summary>How dark its shadows are: 0 = invisible, 1 = full.</summary>
    [Sync(SyncMode.Reliable)] public float ShadowStrength;
    /// <summary>What is baked of it (lightmaps, light probes) and what is drawn every frame.</summary>
    [Sync(SyncMode.Reliable)] public LightMode Mode;
    /// <summary>How many meters the cookie covers before it repeats.</summary>
    [Sync(SyncMode.Reliable)] public float CookieSize;
    /// <summary>A texture whose pattern covers the light: shadows of leaves or clouds, a grating. It repeats every <see cref="CookieSize"/> meters around the entity and moves with it. <see cref="AssetRef.None"/>: none.</summary>
    [Sync(SyncMode.Reliable), AssetType(AssetKind.Texture)] public AssetRef Cookie;
    /// <summary>1 = the lens shows its star and ghosts where a volume has the Lens Flare effect on, 0 = never. How they look: the <see cref="MultiEngine.LensFlare"/> component.</summary>
    [Sync(SyncMode.Reliable)] public uint LensFlare;
    /// <summary>How strongly volumetric fog shows the light: 1 = as strong as it is, 0 = not at all. For a light that only brightens a place, or a lamp whose glow in the air is too much. Surfaces are lit as before.</summary>
    [Sync(SyncMode.Reliable)] public float FogIntensity;

    /// <summary>A slightly warm white sun of 100000 lux that casts full shadows.</summary>
    public DirectionalLight()
    {
        Color = 0xFFE5F2FF;
        Intensity = 100000.0f;
        CastShadows = 1;
        ShadowStrength = 1.0f;
        Mode = LightMode.Live;
        CookieSize = 10.0f;
        Cookie = AssetRef.None;
        LensFlare = 1;
        FogIntensity = 1.0f;
    }
}

/// <summary>Light from everywhere: a sky / horizon / ground gradient (shader graph: Ambient node).
/// A sky with "Ambient From Sky" (a Volume's Visual Environment) replaces it.</summary>
[Component("MultiEngine.AmbientLight")]
public partial struct AmbientLight : IComponent
{
    /// <summary>Light coming from above (sRGB, packed as 0xAABBGGRR).</summary>
    [Sync(SyncMode.Reliable)] public Color32 SkyColor;
    /// <summary>Light coming from the horizon (sRGB, packed as 0xAABBGGRR).</summary>
    [Sync(SyncMode.Reliable)] public Color32 EquatorColor;
    /// <summary>Light coming from below (sRGB, packed as 0xAABBGGRR).</summary>
    [Sync(SyncMode.Reliable)] public Color32 GroundColor;
    /// <summary>Lux reaching an upward surface from a sky of color 1 (the colors scale it).</summary>
    [Sync(SyncMode.Reliable)] public float Intensity;

    /// <summary>A soft daylight gradient: blue-grey sky, grey horizon, dark ground.</summary>
    public AmbientLight()
    {
        SkyColor = 0xFFB99678;
        EquatorColor = 0xFF736E69;
        GroundColor = 0xFF3A4046;
        Intensity = 100000.0f;
    }
}

/// <summary>
/// A light shining in all directions from the entity's position, fading out at Range.
/// Shadows are off by default: a shadow-casting point light renders its surroundings 6 times.
/// </summary>
[Component("MultiEngine.PointLight")]
public partial struct PointLight : IComponent
{
    /// <summary>Color in sRGB, packed as 0xAABBGGRR (red in the lowest byte; alpha unused).</summary>
    [Sync(SyncMode.Reliable)] public Color32 Color;
    /// <summary>Luminous power in lumens (a candle ~13, a 60 W bulb ~800, a street lamp ~20000). In daylight only very strong lights show.</summary>
    [Sync(SyncMode.Reliable)] public float Intensity;
    /// <summary>Distance in meters at which the light has faded out completely.</summary>
    [Sync(SyncMode.Reliable)] public float Range;
    /// <summary>1 = casts shadows, 0 = does not.</summary>
    [Sync(SyncMode.Reliable)] public uint CastShadows;
    /// <summary>How dark its shadows are: 0 = invisible, 1 = full.</summary>
    [Sync(SyncMode.Reliable)] public float ShadowStrength;
    /// <summary>What is baked of it (lightmaps, light probes) and what is drawn every frame.</summary>
    [Sync(SyncMode.Reliable)] public LightMode Mode;
    /// <summary>What the light casts: a texture as a panorama around it, or an .ies light profile of a real lamp (hanging along the entity's -Y). <see cref="AssetRef.None"/>: none.</summary>
    [Sync(SyncMode.Reliable), AssetType(AssetKind.Texture)] public AssetRef Cookie;
    /// <summary>1 = the lens shows its star and ghosts where a volume has the Lens Flare effect on, 0 = never: for a light without a lamp, that only brightens a place. How they look: the <see cref="MultiEngine.LensFlare"/> component.</summary>
    [Sync(SyncMode.Reliable)] public uint LensFlare;
    /// <summary>How strongly volumetric fog shows the light: 1 = as strong as it is, 0 = not at all. For a light that only brightens a place, or a lamp whose glow in the air is too much. Surfaces are lit as before.</summary>
    [Sync(SyncMode.Reliable)] public float FogIntensity;

    /// <summary>A white light reaching 10 m, without shadows.</summary>
    public PointLight()
    {
        Color = 0xFFFFFFFF;
        Intensity = 1000000.0f;
        Range = 10.0f;
        CastShadows = 0;
        ShadowStrength = 1.0f;
        Mode = LightMode.Live;
        Cookie = AssetRef.None;
        LensFlare = 1;
        FogIntensity = 1.0f;
    }
}

/// <summary>A cone of light along the entity's forward axis (-Z). Angles in radians from the axis.</summary>
[Component("MultiEngine.SpotLight")]
public partial struct SpotLight : IComponent
{
    /// <summary>Color in sRGB, packed as 0xAABBGGRR (red in the lowest byte; alpha unused).</summary>
    [Sync(SyncMode.Reliable)] public Color32 Color;
    /// <summary>Luminous power in lumens (a candle ~13, a 60 W bulb ~800, a street lamp ~20000). In daylight only very strong lights show.</summary>
    [Sync(SyncMode.Reliable)] public float Intensity;
    /// <summary>Distance in meters at which the light has faded out completely.</summary>
    [Sync(SyncMode.Reliable)] public float Range;
    /// <summary>Angle from the axis (radians) inside which the light is at full strength.</summary>
    [Sync(SyncMode.Reliable)] public float InnerAngle;
    /// <summary>Angle from the axis (radians) at which the light has faded out (the cone's edge).</summary>
    [Sync(SyncMode.Reliable)] public float OuterAngle;
    /// <summary>1 = casts shadows, 0 = does not.</summary>
    [Sync(SyncMode.Reliable)] public uint CastShadows;
    /// <summary>How dark its shadows are: 0 = invisible, 1 = full.</summary>
    [Sync(SyncMode.Reliable)] public float ShadowStrength;
    /// <summary>What is baked of it (lightmaps, light probes) and what is drawn every frame.</summary>
    [Sync(SyncMode.Reliable)] public LightMode Mode;
    /// <summary>What the light casts: a texture as a picture over the cone, or an .ies light profile of a real lamp (around the forward axis). <see cref="AssetRef.None"/>: none.</summary>
    [Sync(SyncMode.Reliable), AssetType(AssetKind.Texture)] public AssetRef Cookie;
    /// <summary>1 = the lens shows its star and ghosts where a volume has the Lens Flare effect on, 0 = never: for a light without a lamp, that only brightens a place. How they look: the <see cref="MultiEngine.LensFlare"/> component.</summary>
    [Sync(SyncMode.Reliable)] public uint LensFlare;
    /// <summary>How strongly volumetric fog shows the light: 1 = as strong as it is, 0 = not at all. For a light that only brightens a place, or a lamp whose glow in the air is too much. Surfaces are lit as before.</summary>
    [Sync(SyncMode.Reliable)] public float FogIntensity;

    /// <summary>A white cone of about 20°–30° reaching 15 m, without shadows.</summary>
    public SpotLight()
    {
        Color = 0xFFFFFFFF;
        Intensity = 2500000.0f;
        Range = 15.0f;
        InnerAngle = 0.35f;
        OuterAngle = 0.55f;
        CastShadows = 0;
        ShadowStrength = 1.0f;
        Mode = LightMode.Live;
        Cookie = AssetRef.None;
        LensFlare = 1;
        FogIntensity = 1.0f;
    }
}

/// <summary>The shape of an <see cref="AreaLight"/>.</summary>
public enum AreaLightShape : uint
{
    /// <summary>A rectangle of Width × Height.</summary>
    Rectangle = 0,
    /// <summary>A disc (an ellipse of Width × Height).</summary>
    Disc = 1,
}

/// <summary>Light from a rectangle or disc facing the entity's forward axis (-Z): soft highlights.</summary>
[Component("MultiEngine.AreaLight")]
public partial struct AreaLight : IComponent
{
    /// <summary>Color in sRGB, packed as 0xAABBGGRR (red in the lowest byte; alpha unused).</summary>
    [Sync(SyncMode.Reliable)] public Color32 Color;
    /// <summary>Luminous power in lumens (a candle ~13, a 60 W bulb ~800, a street lamp ~20000). In daylight only very strong lights show.</summary>
    [Sync(SyncMode.Reliable)] public float Intensity;
    /// <summary>Distance in meters at which the light has faded out completely.</summary>
    [Sync(SyncMode.Reliable)] public float Range;
    /// <summary>Width of the rectangle (or the disc's diameter along X), in meters.</summary>
    [Sync(SyncMode.Reliable)] public float Width;
    /// <summary>Height of the rectangle (or the disc's diameter along Y), in meters.</summary>
    [Sync(SyncMode.Reliable)] public float Height;
    /// <summary>A rectangle or a disc.</summary>
    [Sync(SyncMode.Reliable)] public AreaLightShape Shape;
    /// <summary>1 = shines from both sides, 0 = only forward (-Z).</summary>
    [Sync(SyncMode.Reliable)] public uint TwoSided;
    /// <summary>1 = casts shadows (computed from the light's center), 0 = does not.</summary>
    [Sync(SyncMode.Reliable)] public uint CastShadows;
    /// <summary>How dark its shadows are: 0 = invisible, 1 = full.</summary>
    [Sync(SyncMode.Reliable)] public float ShadowStrength;
    /// <summary>What is baked of it (lightmaps, light probes) and what is drawn every frame.</summary>
    [Sync(SyncMode.Reliable)] public LightMode Mode;
    /// <summary>1 = the lens shows its star and ghosts where a volume has the Lens Flare effect on, 0 = never: for a light without a lamp, that only brightens a place. How they look: the <see cref="MultiEngine.LensFlare"/> component.</summary>
    [Sync(SyncMode.Reliable)] public uint LensFlare;
    /// <summary>How strongly volumetric fog shows the light: 1 = as strong as it is, 0 = not at all. For a light that only brightens a place, or a lamp whose glow in the air is too much. Surfaces are lit as before.</summary>
    [Sync(SyncMode.Reliable)] public float FogIntensity;

    /// <summary>A white 2 × 1 m one-sided rectangle reaching 15 m, without shadows.</summary>
    public AreaLight()
    {
        Color = 0xFFFFFFFF;
        Intensity = 300000.0f;
        Range = 15.0f;
        Width = 2.0f;
        Height = 1.0f;
        Shape = AreaLightShape.Rectangle;
        TwoSided = 0;
        CastShadows = 0;
        ShadowStrength = 1.0f;
        Mode = LightMode.Live;
        LensFlare = 1;
        FogIntensity = 1.0f;
    }
}

/// <summary>How a bake of the scene's light treats an entity (<see cref="LightBaking"/>).</summary>
public enum LightBakingMode : uint
{
    /// <summary>Its light is baked into a lightmap; it shadows others and bounces light onto them.</summary>
    Lightmap = 0,
    /// <summary>It shadows and bounces light in the bake, but takes its own light from light probes: small or finely shaped things.</summary>
    Probes = 1,
    /// <summary>The bake does not see it.</summary>
    Excluded = 2,
}

/// <summary>
/// Changes how a bake of the scene's light treats an entity marked Static. Without this component every Static entity
/// with a model gets a lightmap; entities that are not Static are never baked. Read by the editor's bake only, never sent
/// over the network.
/// </summary>
[Component("MultiEngine.LightBaking")]
public partial struct LightBaking : IComponent
{
    /// <summary>A lightmap, light probes, or left out of the bake.</summary>
    public LightBakingMode Mode;
    /// <summary>Times the lightmap texels per meter of the bake's settings: 2 = twice as fine each way, 0.5 = half (big plain walls, far things).</summary>
    public float Resolution;

    /// <summary>A lightmap as fine as the bake's settings say.</summary>
    public LightBaking()
    {
        Mode = LightBakingMode.Lightmap;
        Resolution = 1.0f;
    }
}
