namespace MultiEngine;

/// <summary>
/// The sun: light from one direction. Built into the engine (C++: me::DirectionalLight, same name
/// and layout). The entity's Transform aims it (Yaw/Pitch; the light travels along -Z). The
/// renderer uses the first one it finds; shader graphs read it through the Main Light node.
/// Lights reach every client regardless of distance. Only the main light casts shadows
/// (cascaded shadow maps, set up in Project Settings > Rendering).
/// </summary>
[Component("MultiEngine.DirectionalLight")]
public partial struct DirectionalLight : IComponent
{
    [Sync(SyncMode.Reliable)] public uint Color;      // RGBA8 (sRGB)
    [Sync(SyncMode.Reliable)] public float Intensity;
    [Sync(SyncMode.Reliable)] public uint CastShadows;     // 1: casts shadows
    [Sync(SyncMode.Reliable)] public float ShadowStrength; // 0 = none, 1 = full

    public DirectionalLight()
    {
        Color = 0xFFE5F2FF;
        Intensity = 1.0f;
        CastShadows = 1;
        ShadowStrength = 1.0f;
    }
}

/// <summary>Light from everywhere: a sky / horizon / ground gradient (shader graph: Ambient node).</summary>
[Component("MultiEngine.AmbientLight")]
public partial struct AmbientLight : IComponent
{
    [Sync(SyncMode.Reliable)] public uint SkyColor;      // RGBA8 (sRGB)
    [Sync(SyncMode.Reliable)] public uint EquatorColor;
    [Sync(SyncMode.Reliable)] public uint GroundColor;
    [Sync(SyncMode.Reliable)] public float Intensity;

    public AmbientLight()
    {
        SkyColor = 0xFFB99678;
        EquatorColor = 0xFF736E69;
        GroundColor = 0xFF3A4046;
        Intensity = 1.0f;
    }
}

/// <summary>
/// A light shining in all directions from the entity's position, fading out at Range.
/// Shadows are off by default: a shadow-casting point light renders its surroundings 6 times.
/// </summary>
[Component("MultiEngine.PointLight")]
public partial struct PointLight : IComponent
{
    [Sync(SyncMode.Reliable)] public uint Color;      // RGBA8 (sRGB)
    [Sync(SyncMode.Reliable)] public float Intensity;
    [Sync(SyncMode.Reliable)] public float Range;     // meters
    [Sync(SyncMode.Reliable)] public uint CastShadows;
    [Sync(SyncMode.Reliable)] public float ShadowStrength;

    public PointLight()
    {
        Color = 0xFFFFFFFF;
        Intensity = 1.0f;
        Range = 10.0f;
        CastShadows = 0;
        ShadowStrength = 1.0f;
    }
}

/// <summary>A cone of light along the entity's forward axis (-Z). Angles in radians from the axis.</summary>
[Component("MultiEngine.SpotLight")]
public partial struct SpotLight : IComponent
{
    [Sync(SyncMode.Reliable)] public uint Color;
    [Sync(SyncMode.Reliable)] public float Intensity;
    [Sync(SyncMode.Reliable)] public float Range;
    [Sync(SyncMode.Reliable)] public float InnerAngle;
    [Sync(SyncMode.Reliable)] public float OuterAngle;
    [Sync(SyncMode.Reliable)] public uint CastShadows;
    [Sync(SyncMode.Reliable)] public float ShadowStrength;

    public SpotLight()
    {
        Color = 0xFFFFFFFF;
        Intensity = 2.0f;
        Range = 15.0f;
        InnerAngle = 0.35f;
        OuterAngle = 0.55f;
        CastShadows = 0;
        ShadowStrength = 1.0f;
    }
}

/// <summary>Light from a rectangle or disc facing the entity's forward axis (-Z): soft highlights.</summary>
[Component("MultiEngine.AreaLight")]
public partial struct AreaLight : IComponent
{
    [Sync(SyncMode.Reliable)] public uint Color;
    [Sync(SyncMode.Reliable)] public float Intensity;
    [Sync(SyncMode.Reliable)] public float Range;
    [Sync(SyncMode.Reliable)] public float Width;
    [Sync(SyncMode.Reliable)] public float Height;
    [Sync(SyncMode.Reliable)] public uint Shape;      // 0 rectangle, 1 disc
    [Sync(SyncMode.Reliable)] public uint TwoSided;   // 1: both sides
    [Sync(SyncMode.Reliable)] public uint CastShadows; // shadows from the light's center
    [Sync(SyncMode.Reliable)] public float ShadowStrength;

    public AreaLight()
    {
        Color = 0xFFFFFFFF;
        Intensity = 1.0f;
        Range = 15.0f;
        Width = 2.0f;
        Height = 1.0f;
        Shape = 0;
        TwoSided = 0;
        CastShadows = 0;
        ShadowStrength = 1.0f;
    }
}
