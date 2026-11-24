using System;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>
/// What happens when a pipeline (a shader compiled for some targets and render state) is needed during gameplay
/// and has not been made yet (<see cref="Graphics.MissingPipelinePolicy"/>). After a warm-up this should not happen;
/// on a new graphics card or driver it can.
/// </summary>
public enum MissingPipelinePolicy
{
    /// <summary>Compile it right away: the picture is correct, the frame may stutter.</summary>
    Wait = 0,
    /// <summary>Compile it in the background: what uses it is not drawn until it is ready (a few frames).</summary>
    SkipUntilReady = 1,
}

/// <summary>
/// What a shader warm-up prepares (<see cref="ShaderWarmup.Begin"/>). Combine with <c>|</c>:
/// <c>WarmupScope.Engine | WarmupScope.Map("Crypt") | WarmupScope.Recorded</c>.
/// </summary>
public readonly struct WarmupScope
{
    internal readonly uint Flags;
    internal readonly string? MapName;

    private WarmupScope(uint flags, string? map)
    {
        Flags = flags;
        MapName = map;
    }

    /// <summary>The engine's own pipelines for the current quality settings (sky, fog, clouds, post-processing, ...).</summary>
    public static WarmupScope Engine => new(1, null);

    /// <summary>The materials, shader graphs and visual effects of the current map (its scenes, cells and prefabs).</summary>
    public static WarmupScope CurrentMap => new(2, "");

    /// <summary>The materials, shader graphs and visual effects of a map of the project (by name, e.g. "Crypt").</summary>
    public static WarmupScope Map(string name) => new(2, name ?? "");

    /// <summary>The pipelines recorded while the game was played in the editor (ProjectSettings/PipelineKeys.txt).</summary>
    public static WarmupScope Recorded => new(4, null);

    /// <summary>Project Settings &gt; Rendering &gt; Shader Warmup &gt; Always Warm (UI, shaders used only from scripts).</summary>
    public static WarmupScope AlwaysWarm => new(8, null);

    /// <summary>Every material loaded so far, again (e.g. after the player changed the anti-aliasing).</summary>
    public static WarmupScope LoadedMaterials => new(16, null);

    /// <summary>Both scopes (a map name of either).</summary>
    public static WarmupScope operator |(WarmupScope a, WarmupScope b) => new(a.Flags | b.Flags, a.MapName ?? b.MapName);
}

/// <summary>A warm-up started with <see cref="ShaderWarmup.Begin"/>.</summary>
public sealed class WarmupHandle
{
    internal readonly ulong Id;
    internal WarmupHandle(ulong id) => Id = id;

    /// <summary>0..1 (1 when done, cancelled, or when nothing was started: no renderer in this process). Never goes back.</summary>
    public float Progress => Id == 0 ? 1.0f : ShaderWarmup.NativeProgress(Id);

    /// <summary>Everything it asked for is compiled (or it was cancelled).</summary>
    public bool IsDone => Progress >= 1.0f;

    /// <summary>Stops asking for more pipelines; those already compiling finish in the background.</summary>
    public void Cancel()
    {
        if (Id != 0) ShaderWarmup.NativeCancel(Id);
    }
}

/// <summary>
/// The shader warm-up: makes the pipelines (shaders compiled by the graphics driver for this GPU) before they are
/// needed, so a new material, effect or shadow cascade does not stutter the first time it shows up. The engine does
/// it by itself as set in Project Settings &gt; Rendering &gt; Shader Warmup (at the first launch, under every map's
/// loading screen); this class lets a game show its own "Preparing shaders" screen or warm up more.
/// On the dedicated server (no graphics) everything here is safe and does nothing.
/// </summary>
/// <example>
/// <code>
/// // a screen of one's own at the first launch (Project Settings: Built-in Screen off)
/// if (ShaderWarmup.IsFirstLaunch &amp;&amp; ShaderWarmup.IsRunning)
///     ShowPreparingScreen(ShaderWarmup.Progress);
///
/// // warm up a level before it is entered
/// WarmupHandle h = ShaderWarmup.Begin(WarmupScope.Map("Crypt"));
/// ...
/// if (h.IsDone) EnterLevel();
/// </code>
/// </example>
public static class ShaderWarmup
{
    [StructLayout(LayoutKind.Sequential)]
    internal struct Status
    {
        public int Running;
        public float Progress;
        public int FirstLaunch;
        public uint Pending;
        public ulong Created;
        public ulong DuringGameplay;
        public ulong CacheHits;
        public ulong CacheMisses;
        public uint CreatedLastFrame;
        public float CreatedLastFrameMs;
        public ulong CacheBytes;
    }

    [DllImport("me.rendering", EntryPoint = "meShaderWarmupStatus")]
    private static extern unsafe void NativeStatus(Status* status);

    [DllImport("me.rendering", EntryPoint = "meShaderWarmupBegin")]
    private static extern unsafe ulong NativeBegin(uint scope, byte* map);

    [DllImport("me.rendering", EntryPoint = "meShaderWarmupProgress")]
    internal static extern float NativeProgress(ulong id);

    [DllImport("me.rendering", EntryPoint = "meShaderWarmupCancel")]
    internal static extern void NativeCancel(ulong id);

    [DllImport("me.rendering", EntryPoint = "meShaderWarmupPrewarm")]
    private static extern int NativePrewarm(ulong asset);

    [DllImport("me.rendering", EntryPoint = "meShaderWarmupClearCache")]
    private static extern void NativeClearCache();

    internal static unsafe Status Read()
    {
        Status s;
        NativeStatus(&s);
        return s;
    }

    /// <summary>A warm-up is in progress (the engine's or one started with <see cref="Begin"/>).</summary>
    public static bool IsRunning => Read().Running != 0;

    /// <summary>
    /// 0..1 over the warm-ups started since none was running (1 when none is). Never goes back, also when a step finds more
    /// pipelines to compile or another warm-up is queued: a progress bar can show it as it is.
    /// </summary>
    public static float Progress => Read().Progress;

    /// <summary>
    /// The pipeline cache was empty or could not be used at start: the first launch, a new graphics card or driver,
    /// a new version of the game, or the cache was cleared. The engine's first-launch warm-up runs then.
    /// </summary>
    public static bool IsFirstLaunch => Read().FirstLaunch != 0;

    /// <summary>Pipelines compiling on the background threads right now.</summary>
    public static int PendingPipelines => (int)Read().Pending;

    /// <summary>Starts a warm-up (after the ones in progress). See <see cref="WarmupScope"/>.</summary>
    public static unsafe WarmupHandle Begin(WarmupScope scope)
    {
        byte[] map = Encoding.UTF8.GetBytes((scope.MapName ?? "") + "\0");
        fixed (byte* p = map) return new WarmupHandle(NativeBegin(scope.Flags, p));
    }

    /// <summary>
    /// Warms up one material, shader graph or visual effect (e.g. one only scripts use) with the current settings.
    /// False when it cannot be loaded or there is no renderer.
    /// </summary>
    public static bool Prewarm(AssetRef asset) => NativePrewarm(asset.Id) != 0;

    /// <summary>
    /// Deletes the pipeline cache on disk ("Clear shader cache" in a game's settings): the next start prepares
    /// the shaders again, as on a new graphics card.
    /// </summary>
    public static void ClearCache() => NativeClearCache();
}

/// <summary>Raised in the client's world when a shader warm-up has finished (<see cref="ShaderWarmup"/>).</summary>
[Event("MultiEngine.ShaderWarmupCompleted")]
public partial struct ShaderWarmupCompleted : IEvent
{
    /// <summary>Pipelines made while it ran.</summary>
    public uint Pipelines;
    /// <summary>How long it took (s).</summary>
    public float Seconds;
    /// <summary>1: it was the first-launch warm-up.</summary>
    public uint FirstLaunch;
    /// <summary>1: it was cancelled (<see cref="WarmupHandle.Cancel"/>).</summary>
    public uint Cancelled;
}

/// <summary>Pipelines this client has made (<see cref="Graphics.PipelineStats"/>): what a debug overlay shows.</summary>
/// <param name="Created">Since start.</param>
/// <param name="DuringGameplay">Of them, compiled on the frame's thread while the game was played (each one may have stuttered).</param>
/// <param name="CacheHits">Found in the pipeline cache by the driver (known with Vulkan 1.3).</param>
/// <param name="CacheMisses">Compiled from scratch (known with Vulkan 1.3).</param>
/// <param name="CreatedLastFrame">Made on the frame's thread during the last frame.</param>
/// <param name="CreatedLastFrameMs">What that cost the last frame (ms).</param>
/// <param name="Pending">Compiling in the background now.</param>
/// <param name="CacheBytes">Size of the pipeline cache on disk.</param>
public readonly record struct PipelineStatistics(ulong Created, ulong DuringGameplay, ulong CacheHits, ulong CacheMisses, int CreatedLastFrame,
                                                 float CreatedLastFrameMs, int Pending, ulong CacheBytes);
