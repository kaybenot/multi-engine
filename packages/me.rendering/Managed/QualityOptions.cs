using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>
/// A value of a quality level (Project Settings &gt; Quality), for <see cref="GraphicsSettings.GetQuality(QualityOption)"/> and
/// <see cref="GraphicsSettings.SetQuality"/>. The names are those of <c>ProjectSettings/Rendering.json</c>. All values are numbers:
/// a switch is 0 or 1, a choice its place in the list named here.
/// </summary>
public enum QualityOption
{
    /// <summary>Switch: bloom, color grading and lens effects.</summary>
    PostProcessing,
    /// <summary>Switch: bloom from half of the resolution, better filtered.</summary>
    HighQualityBloom,
    /// <summary>Precision of color grading: 16, 32 or 64.</summary>
    LutSize,
    /// <summary>An <see cref="AntiAliasingMethod"/> (also <see cref="GraphicsSettings.AntiAliasing"/>).</summary>
    AntiAliasing,
    /// <summary>The size the scene is drawn at: 1 the window's, 0.5 half its width and height. Times <see cref="Camera.RenderScale"/>.</summary>
    RenderScale,
    /// <summary>Sharpening after temporal anti-aliasing, 0..1.</summary>
    TaaSharpness,
    /// <summary>A <see cref="MultiEngine.UpscaleQuality"/> (also <see cref="Upscaling.Quality"/>).</summary>
    UpscaleQuality,
    /// <summary>0..1 (also <see cref="Upscaling.Sharpness"/>).</summary>
    UpscaleSharpness,
    /// <summary>New frames between two drawn ones (also <see cref="Upscaling.GeneratedFrames"/>).</summary>
    GeneratedFrames,
    /// <summary>Switch: fog lit by the sun and lamps, where the map has it.</summary>
    VolumetricFog,
    /// <summary>Pixels under a column of volumetric fog: 8 or 16. Fewer: finer beams, up to four times the time.</summary>
    FogTileSize,
    /// <summary>Layers of volumetric fog from the camera to its end, 16 and more (32 to 128 are usual).</summary>
    FogSlices,
    /// <summary>Volumetric clouds: 0 the flat layer only, 1 low, 2 medium, 3 high.</summary>
    CloudsQuality,
    /// <summary>Oceans and lakes: 0 low, 1 medium, 2 high, 3 ultra.</summary>
    WaterQuality,
    /// <summary>Switch (also <see cref="GraphicsSettings.AmbientOcclusion"/>).</summary>
    AmbientOcclusion,
    /// <summary>A <see cref="ScreenSpaceReflectionsQuality"/> (also <see cref="GraphicsSettings.ScreenSpaceReflections"/>).</summary>
    SsrQuality,
    /// <summary>Switch (also <see cref="GraphicsSettings.DepthOfField"/>).</summary>
    DepthOfField,
    /// <summary>Switch (also <see cref="GraphicsSettings.MotionBlur"/>).</summary>
    MotionBlur,
    /// <summary>Over how many frames the sky's light and reflections are brought up to date, 1 and more.</summary>
    SkyUpdateFrames,
    /// <summary>Steps of a contact shadow's ray; 0 none (<see cref="GraphicsSettings.ContactShadows"/> turns them on).</summary>
    ContactShadowSteps,
    /// <summary>A <see cref="ScreenSpaceGIQuality"/> (also <see cref="GraphicsSettings.ScreenSpaceGI"/>).</summary>
    SsgiQuality,
    /// <summary>A <see cref="MultiEngine.LiveLightQuality"/> (also <see cref="GraphicsSettings.LiveLight"/>).</summary>
    LiveLightQuality,
    /// <summary>A <see cref="SurfaceCacheQuality"/> (also <see cref="GraphicsSettings.SurfaceCache"/>).</summary>
    SurfaceCacheLevel,
    /// <summary>See <see cref="GraphicsSettings.SurfaceCachePatchPixels"/>.</summary>
    SurfaceCachePatchPixels,
    /// <summary>See <see cref="GraphicsSettings.SurfaceCacheRays"/>.</summary>
    SurfaceCacheRays,
    /// <summary>See <see cref="GraphicsSettings.SurfaceCacheFrameRays"/>.</summary>
    SurfaceCacheFrameRays,
    /// <summary>See <see cref="GraphicsSettings.SurfaceCacheFrames"/>.</summary>
    SurfaceCacheFrames,
    /// <summary>See <see cref="GraphicsSettings.SurfaceCacheResolution"/>.</summary>
    SurfaceCacheResolution,
    /// <summary>A <see cref="GlobalIlluminationMethod"/> (also <see cref="GraphicsSettings.GlobalIllumination"/>).</summary>
    GiMethod,
    /// <summary>Places in the world whose light the surface cache and live light keep: a power of two, 1024 and more.</summary>
    LiveLightPlaces,
    /// <summary>How many of those places get new light in a frame, 64 and more.</summary>
    LiveLightUpdates,
    /// <summary>The nearest animated characters that rays of light see.</summary>
    LiveLightCharacters,
    /// <summary>Still objects are joined for rays up to so many triangles; 0: each on its own.</summary>
    LiveLightGroupTriangles,
    /// <summary>Pixels along a side of a reflection probe's cube, a power of two, 16 and more; 0: no reflection probes.</summary>
    ReflectionProbeResolution,
    /// <summary>Sides of reflection probes drawn in a frame while the game runs; 0: only baked probes are shown.</summary>
    ReflectionProbeFaces,
    /// <summary>How many times a frame the picture is copied for what shows through glass.</summary>
    RefractionLayers,
    /// <summary>The most steps the view takes through a relief (also <see cref="GraphicsSettings.ReliefSteps"/>); 0: those surfaces are flat.</summary>
    ReliefSteps,
    /// <summary>Switch: the outline of reliefs (also <see cref="GraphicsSettings.ReliefSilhouettes"/>).</summary>
    ReliefSilhouettes,
    /// <summary>Switch: shadows reliefs throw on themselves (also <see cref="GraphicsSettings.ReliefShadows"/>).</summary>
    ReliefShadows,
    /// <summary>The most decals in a view, the nearest ones; 0: none.</summary>
    MaxDecals,
    /// <summary>Pixels along a side of the decals' pictures, a power of two, 16 and more.</summary>
    DecalResolution,
    /// <summary>Far models are drawn with fewer triangles while their shape changes by less than so many pixels: lower is finer, 0 always the full model.</summary>
    LodPixelError,
    /// <summary>MB of textures on the graphics card, 0: no limit (also <see cref="GraphicsSettings.TextureMemoryMB"/>).</summary>
    TextureMemoryMB,
    /// <summary>The share of their particles visual effects spawn: 1 all, 0.5 half.</summary>
    VfxSpawnScale,
    /// <summary>How far away visual effects still spawn all of them, times the effect's own distance.</summary>
    VfxDistanceScale,
    /// <summary>Living particles of all effects before the farthest ones spawn fewer; 0: no limit.</summary>
    VfxParticleBudget,
    /// <summary>The most lights particles give off in a frame.</summary>
    VfxMaxLights,
}

public static partial class GraphicsSettings
{
    [DllImport("me.rendering", EntryPoint = "meRenderingQualityLevelCount")]
    private static extern int NativeQualityLevelCount();

    [DllImport("me.rendering", EntryPoint = "meRenderingCurrentQuality")]
    private static extern int NativeCurrentQuality();

    [DllImport("me.rendering", EntryPoint = "meRenderingQualityLevelName")]
    private static extern unsafe int NativeQualityLevelName(int level, byte* output, int size);

    [DllImport("me.rendering", EntryPoint = "meRenderingQualityValue")]
    private static extern unsafe int NativeQualityValue(byte* name, int level, float* output);

    [DllImport("me.rendering", EntryPoint = "meRenderingQualityChoice")]
    private static extern unsafe float NativeQualityChoice(byte* name);

    [DllImport("me.rendering", EntryPoint = "meRenderingSetQualityChoice")]
    private static extern unsafe int NativeSetQualityChoice(byte* name, float* value);

    [DllImport("me.rendering", EntryPoint = "meRenderingResetQualityChoices")]
    private static extern void NativeResetQualityChoices();

    /// <summary>
    /// The names of the project's quality levels (Project Settings &gt; Quality), in the order of <see cref="QualityLevel"/>:
    /// Low, Medium, High, Ultra unless the project changed them.
    /// </summary>
    public static unsafe IReadOnlyList<string> QualityLevelNames
    {
        get
        {
            var names = new string[NativeQualityLevelCount()];
            for (int i = 0; i < names.Length; i++)
            {
                var text = new byte[NativeQualityLevelName(i, null, 0) + 1];
                fixed (byte* p = text) NativeQualityLevelName(i, p, text.Length);
                names[i] = Encoding.UTF8.GetString(text, 0, text.Length - 1);
            }
            return names;
        }
    }

    /// <summary>The quality level in use, never -1: <see cref="QualityLevel"/>, or the project's default level when the game chose none.</summary>
    public static int CurrentQualityLevel => NativeCurrentQuality();

    /// <summary>
    /// What the game draws with now: the value of the quality level in use, or the player's choice. A graphics card or a camera
    /// that cannot do it (<see cref="Graphics.Tier"/>, <see cref="Camera.Effects"/>) gets less.
    /// </summary>
    /// <param name="option">The value to read.</param>
    public static float GetQuality(QualityOption option) => ReadQuality(option, -1);

    /// <summary>What the project has for a quality level, whatever the player chose: to show what picking the level would change.</summary>
    /// <param name="option">The value to read.</param>
    /// <param name="level">An index into <see cref="QualityLevelNames"/>.</param>
    public static float GetQuality(QualityOption option, int level)
    {
        ArgumentOutOfRangeException.ThrowIfNegative(level);
        return ReadQuality(option, level);
    }

    /// <summary>The player's choice of one value (<see cref="SetQuality"/> or the property that sets the same); null: the quality level's.</summary>
    /// <param name="option">The value to read.</param>
    public static unsafe float? GetQualityChoice(QualityOption option)
    {
        fixed (byte* name = QualityName(option)) return NativeQualityChoice(name) is var value && value < 0 ? null : value;
    }

    /// <summary>
    /// Changes one value of the quality level for this player, from the next frame on; null = the level's again. A quality level
    /// changes many values at once, so a graphics menu that lets the player pick a level and then change single things reaches all
    /// of them this way. The choice stays when the level changes (<see cref="ResetQuality"/>), and is not saved: keep it with
    /// <c>Prefs</c> and set it again at start. A value the renderer cannot take becomes the nearest one it can.
    /// </summary>
    /// <param name="option">The value to change.</param>
    /// <param name="value">The new value, 0 or more, or null.</param>
    /// <example>
    /// <code>
    /// // picking a level: everything as the level has it
    /// GraphicsSettings.ResetQuality();
    /// GraphicsSettings.QualityLevel = level;
    /// // "Particles" in the menu
    /// particles.Value = GraphicsSettings.GetQuality(QualityOption.VfxSpawnScale);
    /// GraphicsSettings.SetQuality(QualityOption.VfxSpawnScale, 0.75f);
    /// </code>
    /// </example>
    public static unsafe void SetQuality(QualityOption option, float? value)
    {
        float number = value ?? 0;
        if (!float.IsFinite(number) || number < 0) throw new ArgumentOutOfRangeException(nameof(value), value, "0 or more, or null");
        fixed (byte* name = QualityName(option)) NativeSetQualityChoice(name, value is null ? null : &number);
    }

    /// <summary>
    /// Forgets every choice of the player that stands above the quality level: those of <see cref="SetQuality"/>, of the properties
    /// here that say "null = the quality level's setting", and of <see cref="Upscaling"/>. The shadow settings and
    /// <see cref="RenderPath"/>, which belong to the project and not to a level, stay.
    /// </summary>
    public static void ResetQuality() => NativeResetQualityChoices();

    private static unsafe float ReadQuality(QualityOption option, int level)
    {
        float value;
        fixed (byte* name = QualityName(option))
            if (NativeQualityValue(name, level, &value) == 0) throw new ArgumentOutOfRangeException(nameof(level), level, "no such quality level");
        return value;
    }

    // The enum's names are the keys of Rendering.json with a capital first letter.
    private static byte[] QualityName(QualityOption option)
    {
        if (!Enum.IsDefined(option)) throw new ArgumentOutOfRangeException(nameof(option), option, "no such value");
        byte[] name = Encoding.UTF8.GetBytes(option + "\0");
        name[0] = (byte)char.ToLowerInvariant((char)name[0]);
        return name;
    }
}
