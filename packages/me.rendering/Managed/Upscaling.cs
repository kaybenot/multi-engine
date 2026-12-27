using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>How much smaller than the screen an upscaler's picture is drawn (<see cref="Upscaling.Quality"/>).</summary>
public enum UpscaleQuality
{
    /// <summary>Full size: the upscaler only smooths edges (DLAA, FSR Native AA). The best picture, no frames gained.</summary>
    NativeAA = 0,
    /// <summary>1 / 1.5 of the width and height.</summary>
    Quality = 1,
    /// <summary>1 / 1.7 of the width and height.</summary>
    Balanced = 2,
    /// <summary>Half the width and height.</summary>
    Performance = 3,
    /// <summary>A third of the width and height: for 4K and up.</summary>
    UltraPerformance = 4,
    /// <summary>The render scale of the quality level (Project Settings &gt; Rendering &gt; Quality).</summary>
    Custom = 5,
}

/// <summary>An upscaler or a frame generator of this game build (<see cref="Upscaling.Upscalers"/>).</summary>
/// <param name="Id">What <see cref="Upscaling.Upscaler"/> takes: "dlss", "fsr", "xess".</param>
/// <param name="Name">For a menu: "NVIDIA DLSS".</param>
/// <param name="Available">It runs on this computer.</param>
/// <param name="Reason">Why it does not run ("needs an NVIDIA GeForce RTX graphics card"), empty when it does.</param>
/// <param name="MaxGeneratedFrames">Frame generators: the most new frames between two drawn ones on this graphics card.</param>
public readonly record struct UpscalerInfo(string Id, string Name, bool Available, string Reason, int MaxGeneratedFrames);

/// <summary>
/// Upscaling and frame generation for this player: NVIDIA DLSS, AMD FSR and Intel XeSS (packages me.upscaling.dlss,
/// me.upscaling.fsr and me.upscaling.xess). An upscaler draws the scene smaller and makes the full picture from it and the
/// frames before; frame generation shows new frames between the drawn ones. The project's defaults are in Project Settings
/// &gt; Rendering &gt; Quality; what is set here comes before them until the game ends, so save the player's choice with
/// <c>Prefs</c> and set it again at start.
/// </summary>
/// <example>
/// <code>
/// foreach (UpscalerInfo u in Upscaling.Upscalers)
///     if (u.Available) menu.Add(u.Name, () => Upscaling.Upscaler = u.Id);
/// Upscaling.Quality = UpscaleQuality.Balanced;
/// Upscaling.GeneratedFrames = 1;   // twice the frames
/// </code>
/// </example>
public static class Upscaling
{
    /// <summary>For <see cref="Upscaler"/>: no upscaler, the quality level's anti-aliasing and render scale.</summary>
    public const string None = "";
    /// <summary>For <see cref="Upscaler"/> and <see cref="FrameGenerator"/>: the best one for the player's graphics card.</summary>
    public const string Auto = "auto";

    [DllImport("me.rendering", EntryPoint = "meRenderingGetUpscaling")]
    private static extern float NativeGet(int which);

    [DllImport("me.rendering", EntryPoint = "meRenderingSetUpscaling")]
    private static extern void NativeSet(int which, float value);

    [DllImport("me.rendering", EntryPoint = "meRenderingGetUpscalingName")]
    private static extern unsafe int NativeGetName(int which, byte* output, int size);

    [DllImport("me.rendering", EntryPoint = "meRenderingSetUpscalingName")]
    private static extern unsafe void NativeSetName(int which, byte* name);

    [DllImport("me.rendering", EntryPoint = "meRenderingUpscalingCount")]
    private static extern int NativeCount(int generators);

    [DllImport("me.rendering", EntryPoint = "meRenderingUpscalingText")]
    private static extern unsafe int NativeText(int generators, int index, int text, byte* output, int size);

    [DllImport("me.rendering", EntryPoint = "meRenderingUpscalingState")]
    private static extern int NativeState(int generators, int index);

    [DllImport("me.rendering", EntryPoint = "meRenderingGeneratedFrames")]
    private static extern int NativeGeneratedFrames();

    /// <summary>
    /// The player's upscaler: "dlss", "fsr", "xess", <see cref="Auto"/> or <see cref="None"/>; null = the quality level's.
    /// One that cannot run on the player's computer is replaced by one that can (<see cref="ActiveUpscaler"/>); where none
    /// can, the engine's temporal anti-aliasing scales the picture up.
    /// </summary>
    public static string? Upscaler
    {
        get => GetName(0);
        set => SetName(0, value);
    }

    /// <summary>How small the upscaler's picture is drawn; null = the quality level's setting.</summary>
    public static UpscaleQuality? Quality
    {
        get { float v = NativeGet(0); return v < 0 ? null : (UpscaleQuality)(int)(v + 0.5f); }
        set => NativeSet(0, value is null ? -1f : (float)(int)value.Value);
    }

    /// <summary>Extra sharpening, 0..1, for upscalers that have it (FSR); null = the quality level's setting.</summary>
    public static float? Sharpness
    {
        get { float v = NativeGet(1); return v < 0 ? null : v; }
        set => NativeSet(1, value is null ? -1f : System.Math.Clamp(value.Value, 0f, 1f));
    }

    /// <summary>
    /// New frames shown between two drawn ones: 0 off, 1 twice the frame rate, 2 and 3 more on graphics cards that can
    /// (<see cref="UpscalerInfo.MaxGeneratedFrames"/>); null = the quality level's setting. Input is still read once per
    /// drawn frame, so it is for games that already draw about 60 frames a second. It works in game builds, not in the
    /// editor, and turning it on or off makes the window's pictures anew (a short stutter).
    /// </summary>
    public static int? GeneratedFrames
    {
        get { float v = NativeGet(2); return v < 0 ? null : (int)(v + 0.5f); }
        set => NativeSet(2, value is null ? -1f : System.Math.Max(value.Value, 0));
    }

    /// <summary>Who generates the frames: "dlss", "fsr" or <see cref="Auto"/>; null = the quality level's setting.</summary>
    public static string? FrameGenerator
    {
        get => GetName(1);
        set => SetName(1, value);
    }

    /// <summary>The upscaler that draws now, empty when none does.</summary>
    public static string ActiveUpscaler => GetName(2) ?? "";

    /// <summary>The frame generator at work now, empty when none is.</summary>
    public static string ActiveFrameGenerator => GetName(3) ?? "";

    /// <summary>
    /// Why the frames asked for with <see cref="GeneratedFrames"/> are not generated, in words for the player: nothing on
    /// this computer can, the library did not start, a split screen. Empty when they are, or when none are asked for.
    /// </summary>
    public static string FrameGenerationProblem => GetName(4) ?? "";

    /// <summary>
    /// New frames per drawn frame now. The frame rate the player sees is the drawn one times this plus one; what the
    /// display really got is <see cref="Stat.ShownFps"/>.
    /// </summary>
    public static int ActiveGeneratedFrames => NativeGeneratedFrames();

    /// <summary>The upscalers of this game build, those that cannot run on this computer with the reason.</summary>
    public static UpscalerInfo[] Upscalers => List(0);

    /// <summary>The frame generators of this game build, those that cannot run on this computer with the reason.</summary>
    public static UpscalerInfo[] FrameGenerators => List(1);

    private static UpscalerInfo[] List(int generators)
    {
        var list = new UpscalerInfo[NativeCount(generators)];
        for (int i = 0; i < list.Length; i++)
        {
            int state = NativeState(generators, i);
            list[i] = new UpscalerInfo(Text(generators, i, 0), Text(generators, i, 1), state >= 0, Text(generators, i, 2), System.Math.Max(state, 0));
        }
        return list;
    }

    private static unsafe string Text(int generators, int index, int text)
    {
        byte[] buffer = new byte[Math.Max(NativeText(generators, index, text, null, 0), 0) + 1];
        fixed (byte* p = buffer) NativeText(generators, index, text, p, buffer.Length);
        return Encoding.UTF8.GetString(buffer, 0, buffer.Length - 1);
    }

    private static unsafe string? GetName(int which)
    {
        int length = NativeGetName(which, null, 0);
        if (length < 0) return null;
        byte[] buffer = new byte[length + 1];
        fixed (byte* p = buffer) NativeGetName(which, p, buffer.Length);
        return Encoding.UTF8.GetString(buffer, 0, length);
    }

    private static unsafe void SetName(int which, string? name)
    {
        if (name is null)
        {
            NativeSetName(which, null);
            return;
        }
        byte[] buffer = Encoding.UTF8.GetBytes(name + "\0");
        fixed (byte* p = buffer) NativeSetName(which, p);
    }
}
