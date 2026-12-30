using System.Numerics;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>Where a <see cref="Volume"/> applies.</summary>
public enum VolumeShape : uint
{
    /// <summary>Everywhere.</summary>
    Global = 0,
    /// <summary>Inside a box (the Transform places, rotates and scales it).</summary>
    Box = 1,
    /// <summary>Inside a sphere of radius <see cref="Volume.Size"/>.X.</summary>
    Sphere = 2,
}

/// <summary>
/// Post-processing, sky, fog and clouds for a place, or for everywhere. Built into the engine
/// (C++: me::Volume, same name and layout). The <see cref="Profile"/> (a .volume asset, edited in
/// the inspector) overrides parameters of effects - exposure, tonemapping, bloom, color grading,
/// the sky, fog, clouds, ...; every camera blends the volumes that reach it, lowest
/// <see cref="Priority"/> first, on top of the project's default profile.
/// </summary>
/// <remarks>
/// <para>Volumes are usually ClientOnly scene entities (Entity &gt; Volume in the editor). A
/// volume the server owns is replicated to every client: change its <see cref="Weight"/> on the
/// server for weather everyone sees (a "Storm" profile fading in).</para>
/// <para>For effects of one client only (damage flash, underwater, a menu blur), give the local
/// camera's entity, or any client-side entity, a global Volume with its own profile and animate
/// its weight. To change a profile's values at run time see <see cref="VolumeProfiles"/>.</para>
/// </remarks>
/// <example>
/// <code>
/// // server: a storm rolls in over a minute
/// ref var storm = ref World.Get&lt;Volume&gt;(stormVolume);
/// storm.Weight = MathF.Min(1, storm.Weight + Time.DeltaTime / 60f);
/// </code>
/// </example>
[Component("MultiEngine.Volume")]
public partial struct Volume : IComponent
{
    /// <summary>Global, box or sphere.</summary>
    [Sync(SyncMode.Reliable)] public VolumeShape Shape;
    /// <summary>Box: full size in meters (times the Transform's scale). Sphere: X = radius.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Size;
    /// <summary>Meters outside the shape over which the volume fades out.</summary>
    [Sync(SyncMode.Reliable)] public float BlendDistance;
    /// <summary>How much the volume counts, 0..1.</summary>
    [Sync(SyncMode.Reliable)] public float Weight;
    /// <summary>Higher priorities are applied later (they win where volumes overlap).</summary>
    [Sync(SyncMode.Reliable)] public float Priority;
    /// <summary>The volume profile (.volume).</summary>
    [Sync(SyncMode.Reliable)] [AssetType(AssetKind.VolumeProfile)] public AssetRef Profile;
    /// <summary>Bit mask matched against <see cref="Camera.VolumeLayers"/>.</summary>
    [Sync(SyncMode.Reliable)] public uint Layers;

    /// <summary>A global volume of weight 1 without a profile.</summary>
    public Volume()
    {
        Shape = VolumeShape.Global;
        Size = new Vector3(10, 10, 10);
        BlendDistance = 0;
        Weight = 1;
        Priority = 0;
        Profile = default;
        Layers = 1;
    }
}

/// <summary>
/// A box of volumetric fog: mist in a valley, smoke in a room, dust in a sunbeam. Shown when the
/// camera's volumes enable Fog &gt; Volumetric. Built into the engine (C++: me::LocalFogVolume).
/// </summary>
[Component("MultiEngine.LocalFogVolume")]
public partial struct LocalFogVolume : IComponent
{
    /// <summary>Size of the box in meters (times the Transform's scale).</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Size;
    /// <summary>Color of the light the fog scatters (sRGB, packed as 0xAABBGGRR).</summary>
    [Sync(SyncMode.Reliable)] public Color32 Albedo;
    /// <summary>Meters: at this distance the fog hides about 63% of what is behind. Smaller = thicker.</summary>
    [Sync(SyncMode.Reliable)] public float MeanFreePath;
    /// <summary>Meters inside the box over which the fog fades in (soft edges).</summary>
    [Sync(SyncMode.Reliable)] public float BlendDistance;
    /// <summary>0..1: patchy fog from 3D noise.</summary>
    [Sync(SyncMode.Reliable)] public float NoiseIntensity;
    /// <summary>Size of the patches in meters.</summary>
    [Sync(SyncMode.Reliable)] public float NoiseScale;
    /// <summary>How fast the noise drifts, meters per second.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 NoiseScroll;

    /// <summary>A 10 × 4 × 10 m box of white fog, 20 m mean free path, soft edges.</summary>
    public LocalFogVolume()
    {
        Size = new Vector3(10, 4, 10);
        Albedo = 0xFFFFFFFF;
        MeanFreePath = 20;
        BlendDistance = 2;
        NoiseIntensity = 0;
        NoiseScale = 4;
        NoiseScroll = new Vector3(0.3f, 0, 0.1f);
    }
}

/// <summary>
/// Changes volume profiles at run time (on this process only; the .volume file stays as it is):
/// every Volume that uses the profile sees the new value from the next frame. Parameters are named
/// "effect.parameter" like in the inspector's tooltips and the editor tool render_volume_profile,
/// e.g. "bloom.intensity", "exposure.compensation", "fog.meanFreePath", "clouds.coverage",
/// "colorAdjustments.saturation", "sky.type". Units: EV100, nits, meters, degrees.
/// </summary>
/// <example>
/// <code>
/// // client: the screen goes grey while the player is low on health
/// VolumeProfiles.Set(lowHealthProfile, "colorAdjustments.saturation", -100f * (1 - health / maxHealth));
/// </code>
/// </example>
public static unsafe class VolumeProfiles
{
    [DllImport("me.rendering", EntryPoint = "meVolumeProfileSet")]
    private static extern int NativeSet(ulong profile, byte* parameter, float* values4, int integer, ulong asset);

    [DllImport("me.rendering", EntryPoint = "meVolumeProfileClear")]
    private static extern void NativeClear(ulong profile);

    private static bool Set(AssetRef profile, string parameter, Vector4 values, int integer, ulong asset)
    {
        byte[] name = Encoding.UTF8.GetBytes(parameter + "\0");
        fixed (byte* p = name)
        {
            float* v = stackalloc float[4] { values.X, values.Y, values.Z, values.W };
            return NativeSet(profile.Id, p, v, integer, asset) != 0;
        }
    }

    /// <summary>A number (or a switch: 0 / 1, an enum: its index). False if the parameter does not exist.</summary>
    /// <param name="profile">The profile asset.</param>
    /// <param name="parameter">"effect.parameter", e.g. "bloom.intensity".</param>
    /// <param name="value">The value.</param>
    public static bool Set(AssetRef profile, string parameter, float value) =>
        Set(profile, parameter, new Vector4(value, 0, 0, 0), (int)value, 0);

    /// <summary>A switch ("fog.volumetric") or an on / off parameter.</summary>
    /// <param name="profile">The profile asset.</param>
    /// <param name="parameter">"effect.parameter".</param>
    /// <param name="value">On or off.</param>
    public static bool Set(AssetRef profile, string parameter, bool value) => Set(profile, parameter, value ? 1f : 0f);

    /// <summary>A color (linear RGB) or a vector ("fog.wind").</summary>
    /// <param name="profile">The profile asset.</param>
    /// <param name="parameter">"effect.parameter".</param>
    /// <param name="value">The value.</param>
    public static bool Set(AssetRef profile, string parameter, Vector3 value) =>
        Set(profile, parameter, new Vector4(value, 1), 0, 0);

    /// <summary>A trackball (lift / gamma / gain: rgb color around 1, w = offset) or a 4-component value.</summary>
    /// <param name="profile">The profile asset.</param>
    /// <param name="parameter">"effect.parameter".</param>
    /// <param name="value">The value.</param>
    public static bool Set(AssetRef profile, string parameter, Vector4 value) => Set(profile, parameter, value, 0, 0);

    /// <summary>A texture ("bloom.dirtTexture", "cubemapSky.texture", "clouds.weatherMap") or a lens flare ("lensFlare.look").</summary>
    /// <param name="profile">The profile asset.</param>
    /// <param name="parameter">"effect.parameter".</param>
    /// <param name="texture">The asset.</param>
    public static bool Set(AssetRef profile, string parameter, AssetRef texture) => Set(profile, parameter, Vector4.Zero, 0, texture.Id);

    /// <summary>Forgets every run-time change of a profile: back to the file's values.</summary>
    /// <param name="profile">The profile asset.</param>
    public static void Reset(AssetRef profile) => NativeClear(profile.Id);
}

/// <summary>What drawing a frame cost (<see cref="GraphicsSettings.LastFrame"/>).</summary>
/// <param name="GpuMs">GPU milliseconds of the scene, -1 when not measured.</param>
/// <param name="DrawCalls">Draw calls.</param>
/// <param name="Triangles">Triangles drawn.</param>
public readonly record struct FrameStats(float GpuMs, int DrawCalls, long Triangles);

/// <summary>How often the sun's shadow cascades are redrawn (<see cref="GraphicsSettings.CascadeUpdate"/>).</summary>
public enum ShadowCascadeUpdate
{
    /// <summary>Every cascade every frame.</summary>
    EveryFrame = 0,
    /// <summary>The nearest cascade every frame, the farther ones in turn (one per frame).</summary>
    Staggered = 1,
}

/// <summary>Quality of screen-space global illumination (<see cref="GraphicsSettings.ScreenSpaceGI"/>).</summary>
public enum ScreenSpaceGIQuality
{
    /// <summary>Off: the sky's / AmbientLight's ambient light with GTAO.</summary>
    Off = 0,
    /// <summary>A quarter of the resolution in each axis, one direction per pixel.</summary>
    Low = 1,
    /// <summary>As Low with more samples and one more filter step.</summary>
    Medium = 2,
    /// <summary>A quarter of the resolution in each axis, two directions per pixel.</summary>
    High = 3,
    /// <summary>As High at half the resolution in each axis: finer detail for about three times the time.</summary>
    Ultra = 4,
}

/// <summary>Quality of screen-space reflections (<see cref="GraphicsSettings.ScreenSpaceReflections"/>).</summary>
public enum ScreenSpaceReflectionsQuality
{
    /// <summary>Off: reflection probes and the sky.</summary>
    Off = 0,
    /// <summary>A quarter of the resolution in each axis: the least time, soft edges in mirrors and puddles.</summary>
    Low = 1,
    /// <summary>Half the resolution in each axis, half as many steps per ray as High.</summary>
    Medium = 2,
    /// <summary>Half the resolution in each axis, with rays that also find small and thin things.</summary>
    High = 3,
    /// <summary>As High at the full resolution: sharp mirrors, for about four times the time.</summary>
    Ultra = 4,
}

/// <summary>Quality of the surface cache (<see cref="GraphicsSettings.SurfaceCache"/>).</summary>
public enum SurfaceCacheQuality
{
    /// <summary>Off: the next simpler way the map allows lights it.</summary>
    Off = 0,
    /// <summary>As Low with half as many patches brought up to date per frame, looked up at an eighth of the resolution: the cheapest.</summary>
    VeryLow = 1,
    /// <summary>As Medium with at most 8192 patches brought up to date per frame: light settles more slowly, for about half the time.</summary>
    Low = 2,
    /// <summary>Patches of about 48 pixels, 8 rays each per frame, looked up at a quarter of the resolution.</summary>
    Medium = 3,
    /// <summary>Patches of about 32 pixels, 12 rays each per frame.</summary>
    High = 4,
    /// <summary>Patches of about 16 pixels, 24 rays each per frame, looked up at half the resolution: several times the time of Medium.</summary>
    VeryHigh = 5,
}

/// <summary>A way to find the light from the surroundings (<see cref="GraphicsSettings.GlobalIllumination"/>).</summary>
public enum GlobalIlluminationMethod
{
    /// <summary>The way the map chose (its Global Illumination effect, or the effects it turns on).</summary>
    MapChoice = 0,
    /// <summary>Lightmaps, light probes and the sky alone.</summary>
    Baked = 1,
    /// <summary>Light bounced off what is on screen (<see cref="GraphicsSettings.ScreenSpaceGI"/>).</summary>
    ScreenSpace = 2,
    /// <summary>Light kept on patches of the surfaces in view (<see cref="GraphicsSettings.SurfaceCache"/>).</summary>
    SurfaceCache = 3,
    /// <summary>Experimental: rays from the pixels (<see cref="GraphicsSettings.LiveLight"/>); needs a graphics card with ray tracing.</summary>
    RayTraced = 4,
}

/// <summary>How the edges of the picture are smoothed (<see cref="GraphicsSettings.AntiAliasing"/>).</summary>
public enum AntiAliasingMethod
{
    /// <summary>Not at all.</summary>
    None = 0,
    /// <summary>A quick filter over the finished picture.</summary>
    Fxaa = 1,
    /// <summary>A better filter over the finished picture.</summary>
    Smaa = 2,
    /// <summary>From many frames: the smoothest, also for shiny surfaces and leaves; a little softer. Upscalers need it.</summary>
    Taa = 3,
    /// <summary>Two samples per pixel: sharp edges without older frames. Shiny surfaces and cut-out leaves stay as they are.</summary>
    Msaa2 = 4,
    /// <summary>Four samples per pixel.</summary>
    Msaa4 = 5,
    /// <summary>Eight samples per pixel, where the graphics card can.</summary>
    Msaa8 = 6,
}

/// <summary>How the lights reach the pixels (<see cref="GraphicsSettings.RenderPath"/>). Both look the same.</summary>
public enum RenderPathMethod
{
    /// <summary>Every surface is lit while it is drawn (Forward+).</summary>
    ClusteredForward = 0,
    /// <summary>Surfaces are drawn first and lit afterwards, each pixel once (package me.render.deferred).</summary>
    Deferred = 1,
}

/// <summary>Quality of live light from ray tracing, which is experimental (<see cref="GraphicsSettings.LiveLight"/>).</summary>
public enum LiveLightQuality
{
    /// <summary>Off: the map's bake, light probes, screen-space GI and reflections.</summary>
    Off = 0,
    /// <summary>A ray per pixel of a quarter of the resolution in each axis.</summary>
    Low = 1,
    /// <summary>A ray per pixel of half the resolution in each axis.</summary>
    Medium = 2,
    /// <summary>As Medium, with four rays where something comes into view.</summary>
    High = 3,
}

/// <summary>The graphics API a player can choose (<see cref="GraphicsSettings.SetApi"/>).</summary>
public enum GraphicsApi
{
    /// <summary>Vulkan, and WebGPU when Vulkan cannot run (the default).</summary>
    Auto = 0,
    /// <summary>Vulkan first (WebGPU still runs when Vulkan cannot).</summary>
    Vulkan = 1,
    /// <summary>WebGPU first (package me.graphics.webgpu; Vulkan still runs when WebGPU cannot).</summary>
    WebGPU = 2,
}

/// <summary>Graphics options a game offers its players.</summary>
public static partial class GraphicsSettings
{
    /// <summary>The prefs key the game client reads at start, before any script runs: "auto", "vulkan" or "webgpu".</summary>
    public const string ApiPrefsKey = "graphics.api";

    [DllImport("me.rendering", EntryPoint = "meRenderingRayTracing")]
    private static extern int NativeRayTracing();
    [DllImport("me.rendering", EntryPoint = "meRenderingSurfaceCache")]
    private static extern int NativeSurfaceCache();

    [DllImport("me.rendering", EntryPoint = "meRenderingRenderPaths")]
    private static extern int NativeRenderPaths();

    [DllImport("me.rendering", EntryPoint = "meRenderingGraphicsApiAvailable")]
    private static extern int NativeApiAvailable(int api);

    /// <summary>
    /// The graphics API the player chose (Settings → Graphics → API in the game's menu), read from the client's
    /// prefs. It applies at the next start: <see cref="Graphics.Backend"/> says what draws now.
    /// </summary>
    /// <param name="prefs">The client's prefs (<c>Prefs</c> in a client system).</param>
    public static GraphicsApi GetApi(Prefs prefs) => prefs.Get(ApiPrefsKey, "auto") switch
    {
        "vulkan" => GraphicsApi.Vulkan,
        "webgpu" => GraphicsApi.WebGPU,
        _ => GraphicsApi.Auto,
    };

    /// <summary>
    /// Stores the player's graphics API (saved at once) for the next start of the game; <c>Session.Restart()</c>
    /// starts it again now. It is a preference: when that API cannot run on the computer the game uses the other
    /// one, and <c>--rhi</c> on the command line comes before it. Project Settings → Rendering → Graphics API is the
    /// default.
    /// </summary>
    /// <param name="prefs">The client's prefs (<c>Prefs</c> in a client system).</param>
    /// <param name="api">Auto, Vulkan or WebGPU.</param>
    public static void SetApi(Prefs prefs, GraphicsApi api)
    {
        prefs.Set(ApiPrefsKey, api switch { GraphicsApi.Vulkan => "vulkan", GraphicsApi.WebGPU => "webgpu", _ => "auto" });
        prefs.Save();
    }

    /// <summary>
    /// True when this game build can draw with the API: Vulkan always, WebGPU when the game has the package
    /// me.graphics.webgpu (offer it in a menu only then). False on the dedicated server.
    /// </summary>
    /// <param name="api">Vulkan or WebGPU (Auto: always true on a client).</param>
    public static bool IsApiAvailable(GraphicsApi api) => api == GraphicsApi.Auto ? Graphics.Backend != GraphicsBackend.None : NativeApiAvailable((int)api) != 0;

    [DllImport("me.rendering", EntryPoint = "meRenderingGetQuality")]
    private static extern int NativeGetQuality();

    [DllImport("me.rendering", EntryPoint = "meRenderingSetQuality")]
    private static extern void NativeSetQuality(int level);

    [DllImport("me.rendering", EntryPoint = "meRenderingGetTextureMemory")]
    private static extern int NativeGetTextureMemory();

    [DllImport("me.rendering", EntryPoint = "meRenderingSetTextureMemory")]
    private static extern void NativeSetTextureMemory(int megabytes);

    /// <summary>
    /// How many megabytes of the graphics card's memory textures may take, for a "Texture quality" option in the game's
    /// menu: 0 = as much as there is, null = what the quality level says (Project Settings &gt; Rendering &gt; Quality &gt;
    /// Texture memory). With less than the picture needs textures are a little less sharp, those out of view first.
    /// Without texture streaming (Project Settings &gt; Rendering) it does nothing. <see cref="TextureStreaming"/> says how
    /// much is used.
    /// </summary>
    public static int? TextureMemoryMB
    {
        get => NativeGetTextureMemory() is var mb && mb < 0 ? null : mb;
        set => NativeSetTextureMemory(value is { } mb ? Math.Max(mb, 0) : -1);
    }

    [DllImport("me.rendering", EntryPoint = "meRenderingLastFrame")]
    private static extern unsafe void NativeLastFrame(float* out3);

    [DllImport("me.rendering", EntryPoint = "meRenderingGetShadowOverride")]
    private static extern float NativeGetShadowOverride(int which);

    [DllImport("me.rendering", EntryPoint = "meRenderingSetShadowOverride")]
    private static extern void NativeSetShadowOverride(int which, float value);

    private static bool? GetFlag(int which) { float v = NativeGetShadowOverride(which); return v < 0 ? null : v > 0.5f; }
    private static void SetFlag(int which, bool? value) => NativeSetShadowOverride(which, value is null ? -1f : value.Value ? 1f : 0f);

    /// <summary>
    /// Contact shadows of the sun (short rays through the depth buffer: small sharp shadows where objects touch the
    /// ground) on or off for this player; null = Project Settings &gt; Rendering &gt; Shadows. Their steps come from the
    /// quality level. Costs about 0.1-0.3 ms of GPU time and turns on the depth prepass.
    /// </summary>
    public static bool? ContactShadows
    {
        get => GetFlag(0);
        set => SetFlag(0, value);
    }

    /// <summary>
    /// Ambient occlusion (soft darkening in corners and creases) on or off for this player; null = the quality level's
    /// setting. The map says how strong it is: at intensity 0 there is none. It works with the sky's light, bakes, the
    /// surface cache and ray traced light. Screen-space global illumination finds the same darkening itself, so there this
    /// changes nothing.
    /// </summary>
    public static bool? AmbientOcclusion
    {
        get => GetFlag(10);
        set => SetFlag(10, value);
    }

    /// <summary>
    /// Silhouettes of reliefs (materials with the Shader Graph node Parallax Occlusion Mapping: bricks, stones, bark) on or off
    /// for this player; null = the quality level's setting, which on Low and Medium is off. With them the bumps stand out at the
    /// edge of curved surfaces and in shadows too; without them the surfaces look as deep, but their outline is the mesh's, and
    /// they cost less.
    /// </summary>
    public static bool? ReliefSilhouettes
    {
        get => GetFlag(20);
        set => SetFlag(20, value);
    }

    /// <summary>
    /// Shadows of the main light that reliefs throw on themselves on or off for this player; null = the quality level's setting,
    /// which on Low is off.
    /// </summary>
    public static bool? ReliefShadows
    {
        get => GetFlag(21);
        set => SetFlag(21, value);
    }

    /// <summary>
    /// How many steps the view takes through a relief at most, for this player: more look finer at flat angles and cost more
    /// (Low 8, Medium 16, High 32, Ultra 64). 0 = no relief, those surfaces are flat; null = the quality level's setting.
    /// </summary>
    public static int? ReliefSteps { get => GetNumber(19); set => SetNumber(19, value); }

    /// <summary>
    /// Depth of field (blur in front of and behind the focus) on or off for this player; null = the quality level's
    /// setting, which on Low is off. It shows where the map turns it on (the Depth Of Field effect of volumes).
    /// </summary>
    public static bool? DepthOfField
    {
        get => GetFlag(11);
        set => SetFlag(11, value);
    }

    /// <summary>
    /// Motion blur on or off for this player; null = the quality level's setting, which on Low is off. It shows where the
    /// map turns it on (the Motion Blur effect of volumes). Some players get sick of it: offer this in the game's menu.
    /// </summary>
    public static bool? MotionBlur
    {
        get => GetFlag(12);
        set => SetFlag(12, value);
    }

    /// <summary>
    /// How often the sun's shadow cascades are redrawn for this player; null = the project's setting.
    /// <see cref="ShadowCascadeUpdate.Staggered"/> draws the nearest cascade every frame and the farther ones in turn
    /// (cheaper; far shadows of moving objects lag a frame or two).
    /// </summary>
    public static ShadowCascadeUpdate? CascadeUpdate
    {
        get { float v = NativeGetShadowOverride(1); return v < 0 ? null : (ShadowCascadeUpdate)(int)(v + 0.5f); }
        set => NativeSetShadowOverride(1, value is null ? -1f : (float)(int)value.Value);
    }

    /// <summary>Cascades fitted to the depth the camera sees (sharper shadows) for this player; null = the project's setting.</summary>
    public static bool? FitShadowsToDepth
    {
        get => GetFlag(2);
        set => SetFlag(2, value);
    }

    /// <summary>
    /// Degrees: the sun direction of the shadows follows the sun in steps of this angle (0: every frame); null = the
    /// project's setting. Steps keep shadow edges still under a slowly turning sun (a day cycle).
    /// </summary>
    public static float? SunDirectionStep
    {
        get { float v = NativeGetShadowOverride(3); return v < 0 ? null : v; }
        set => NativeSetShadowOverride(3, value is null ? -1f : System.Math.Max(value.Value, 0f));
    }

    /// <summary>
    /// Screen-space global illumination (light bounced off what is on screen; replaces ambient occlusion) for this
    /// player: <see cref="ScreenSpaceGIQuality.Off"/> turns it off, Low to Ultra choose its quality; null = the
    /// quality level's setting. It only runs where the map's environment turns it on (the Screen Space GI effect of
    /// volumes). Costs about 0.3-1 ms of GPU time at 1080p (Low-High).
    /// </summary>
    public static ScreenSpaceGIQuality? ScreenSpaceGI
    {
        get { float v = NativeGetShadowOverride(4); return v < 0 ? null : (ScreenSpaceGIQuality)(int)(v + 0.5f); }
        set => NativeSetShadowOverride(4, value is null ? -1f : (float)(int)value.Value);
    }

    /// <summary>
    /// Screen-space reflections (wet roads, floors and metal reflect what is on screen) for this player:
    /// <see cref="ScreenSpaceReflectionsQuality.Off"/> turns them off, Low to Ultra choose their quality; null = the quality
    /// level's setting. They only run where the map's environment turns them on (the Screen Space Reflections effect of
    /// volumes). What is not on screen comes from reflection probes and the sky.
    /// </summary>
    public static ScreenSpaceReflectionsQuality? ScreenSpaceReflections
    {
        get { float v = NativeGetShadowOverride(18); return v < 0 ? null : (ScreenSpaceReflectionsQuality)(int)(v + 0.5f); }
        set => NativeSetShadowOverride(18, value is null ? -1f : (float)(int)value.Value);
    }

    /// <summary>
    /// Live light from ray tracing for this player: <see cref="LiveLightQuality.Off"/> turns it off, Low / Medium / High
    /// choose its quality; null = the quality level's setting. It only runs where the map's environment turns it on (the
    /// Live Light effect of volumes) and the graphics card can (<see cref="LiveLightSupported"/>). Experimental: dark halls can
    /// come out too dark and their light can shift slowly; <see cref="SurfaceCache"/> is the calmer choice.
    /// </summary>
    public static LiveLightQuality? LiveLight
    {
        get { float v = NativeGetShadowOverride(5); return v < 0 ? null : (LiveLightQuality)(int)(v + 0.5f); }
        set => NativeSetShadowOverride(5, value is null ? -1f : (float)(int)value.Value);
    }

    /// <summary>The graphics card has what <see cref="LiveLight"/> needs (ray tracing units, a driver that offers them).</summary>
    public static bool LiveLightSupported => NativeRayTracing() != 0;

    /// <summary>
    /// How maps with global illumination are lit for this player; null = the quality level's setting,
    /// <see cref="GlobalIlluminationMethod.MapChoice"/> = what the map chose. Maps without global illumination stay as they
    /// are. Where the graphics card cannot do the chosen way (<see cref="LiveLightSupported"/>,
    /// <see cref="SurfaceCacheSupported"/>) or its quality is off, the next simpler one runs: ray traced, surface cache,
    /// screen space, baked.
    /// </summary>
    public static GlobalIlluminationMethod? GlobalIllumination
    {
        get { float v = NativeGetShadowOverride(7); return v < 0 ? null : (GlobalIlluminationMethod)(int)(v + 0.5f); }
        set => NativeSetShadowOverride(7, value is null ? -1f : (float)(int)value.Value);
    }

    /// <summary>
    /// The surface cache (light kept on patches of the surfaces in view, brought up to date with a few rays each per frame)
    /// for this player: <see cref="SurfaceCacheQuality.Off"/> turns it off, Very Low to Very High choose its quality; null =
    /// the quality level's setting. It only runs where the map or <see cref="GlobalIllumination"/> choose it.
    /// </summary>
    public static SurfaceCacheQuality? SurfaceCache
    {
        get { float v = NativeGetShadowOverride(6); return v < 0 ? null : (SurfaceCacheQuality)(int)(v + 0.5f); }
        set => NativeSetShadowOverride(6, value is null ? -1f : (float)(int)value.Value);
    }

    /// <summary>
    /// How many pixels of a 1080p picture a patch of the surface cache covers along a side (up to medium 48, high 32, very high 16):
    /// larger patches are fewer, cost less and give softer light. 0 = its quality's, null = the quality level's setting.
    /// </summary>
    public static int? SurfaceCachePatchPixels { get => GetNumber(13); set => SetNumber(13, value); }

    /// <summary>
    /// Rays of a patch of the surface cache per frame (up to medium 8, high 12, very high 24): fewer cost less and settle more
    /// slowly. 0 = its quality's, null = the quality level's setting.
    /// </summary>
    public static int? SurfaceCacheRays { get => GetNumber(14); set => SetNumber(14, value); }

    /// <summary>
    /// The most rays all patches of the surface cache shoot in a frame (up to medium 32,000, high 64,000, very high 160,000; at
    /// most 262,144): the upper end of its cost while the camera moves. 0 = its quality's, null = the quality level's setting.
    /// </summary>
    public static int? SurfaceCacheFrameRays { get => GetNumber(15); set => SetNumber(15, value); }

    /// <summary>
    /// Pixels look up the surface cache at 1 / so much of the resolution: 1, 2, 4 or 8 (very low and low 8, medium and high 4, very high 2).
    /// 0 = its quality's, null = the quality level's setting.
    /// </summary>
    public static int? SurfaceCacheResolution { get => GetNumber(16); set => SetNumber(16, value); }

    /// <summary>
    /// Over how many frames the surface cache works out new light: 1 (every quality but very low) or 2 (very low): half of the work a
    /// frame, and light follows changes and a moving camera half as fast. 0 = its quality's, null = the quality level's setting.
    /// </summary>
    public static int? SurfaceCacheFrames { get => GetNumber(17); set => SetNumber(17, value); }

    private static int? GetNumber(int which) { float v = NativeGetShadowOverride(which); return v < 0 ? null : (int)(v + 0.5f); }
    private static void SetNumber(int which, int? value) => NativeSetShadowOverride(which, value is null ? -1f : Math.Max(value.Value, 0));

    /// <summary>The graphics card has what <see cref="SurfaceCache"/> needs. It does not need ray tracing units, but is faster with them.</summary>
    public static bool SurfaceCacheSupported => NativeSurfaceCache() != 0;

    /// <summary>
    /// How edges are smoothed for this player; null = the quality level's setting. It changes in the next frame. An upscaler
    /// (<see cref="Upscaling.Upscaler"/>) smooths them itself and only runs with <see cref="AntiAliasingMethod.Taa"/>.
    /// Cameras without <see cref="CameraEffects.AntiAliasing"/> get FXAA in place of TAA and MSAA.
    /// </summary>
    public static AntiAliasingMethod? AntiAliasing
    {
        get { float v = NativeGetShadowOverride(8); return v < 0 ? null : (AntiAliasingMethod)(int)(v + 0.5f); }
        set => NativeSetShadowOverride(8, value is null ? -1f : (float)(int)value.Value);
    }

    /// <summary>
    /// How the lights reach the pixels for this player; null = Project Settings &gt; Rendering &gt; Render path. It changes in the
    /// next frame; the first change can take a moment, because the driver prepares shaders for it. Where the chosen path is
    /// not there (<see cref="IsRenderPathAvailable"/>) the scene is drawn with clustered forward.
    /// </summary>
    public static RenderPathMethod? RenderPath
    {
        get { float v = NativeGetShadowOverride(9); return v < 0 ? null : (RenderPathMethod)(int)(v + 0.5f); }
        set => NativeSetShadowOverride(9, value is null ? -1f : (float)(int)value.Value);
    }

    /// <summary>
    /// True when this game can draw with the path: clustered forward always, deferred when the project has the package
    /// me.render.deferred and the graphics card can do it. Known from the first frame on; false on a dedicated server.
    /// </summary>
    /// <param name="path">The path to ask for.</param>
    public static bool IsRenderPathAvailable(RenderPathMethod path) => (NativeRenderPaths() >> (int)path & 1) != 0;

    /// <summary>
    /// The quality level the client renders with: an index into Project Settings &gt; Quality
    /// (by default Low, Medium, High, Ultra). -1 = the project's default level. Save the player's
    /// choice with <c>Prefs</c> and set it again at start.
    /// </summary>
    public static int QualityLevel
    {
        get => NativeGetQuality();
        set => NativeSetQuality(value);
    }

    /// <summary>What drawing the last frame cost on this client (a debug overlay, e.g. F3): GPU time of the scene
    /// (shadows included; a few frames old, -1 when the GPU cannot measure it), draw calls and triangles.</summary>
    public static unsafe FrameStats LastFrame
    {
        get
        {
            float* v = stackalloc float[3];
            NativeLastFrame(v);
            return new FrameStats(v[0], (int)v[1], (long)v[2]);
        }
    }
}
