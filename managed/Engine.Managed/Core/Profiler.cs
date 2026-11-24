using System.Collections.Concurrent;
using System.Runtime.CompilerServices;
using System.Text;
using MultiEngine.Interop;

namespace MultiEngine;

/// <summary>
/// Times parts of your own code in the Profiler (Window &gt; Analysis &gt; Profiler, package
/// me.profiler), next to the engine's zones. Every system's OnTick, handlers and events are
/// already timed by the engine (with the C# memory they allocate); use this for the parts inside them.
/// </summary>
/// <remarks>
/// Costs one check while nothing is recording. Zones nest: a zone opened inside another shows up
/// under it in the timeline and the hierarchy. The profiler shows where each zone is (file and line,
/// a click opens the script) and the C# memory allocated inside it (the "GC Alloc" column).
/// </remarks>
/// <example>
/// <code>
/// public override void OnTick(float dt)
/// {
///     using (Profiler.Zone("Pathfinding"))
///         UpdatePaths();
///     using (Profiler.Zone("Load level").Arg(levelName))   // a text shown with the zone
///         LoadLevel(levelName);
///     using (Profiler.Zone("Spawn").Arg(count))            // a number
///         Spawn(count);
///     using var _ = Profiler.Zone("Combat");               // until the end of the method
///     ResolveHits();
/// }
/// </code>
/// </example>
public static unsafe class Profiler
{
    /// <summary>True while the profiler records (or a <c>Performance.Watch</c> listens): e.g. to skip
    /// collecting expensive statistics otherwise.</summary>
    public static bool IsRecording => Native.Api != null && Native.Api->ProfileActive() != 0;

    private readonly record struct SiteKey(string Name, string File, int Line);
    private static readonly ConcurrentDictionary<SiteKey, IntPtr> Sites = new();

    /// <summary>Starts a timed zone; disposing the result ends it.</summary>
    /// <param name="name">Shown in the profiler. Use a fixed text (not one built every call): each distinct name is kept for the rest of the process.</param>
    /// <param name="file">Filled in by the compiler: where the zone is.</param>
    /// <param name="line">Filled in by the compiler.</param>
    /// <param name="member">Filled in by the compiler: the method.</param>
    /// <returns>The zone: dispose it (<c>using</c>) to end it. <see cref="ProfilerZone.Arg(string)"/> adds a text or a number to it.</returns>
    public static ProfilerZone Zone(string name, [CallerFilePath] string file = "", [CallerLineNumber] int line = 0, [CallerMemberName] string member = "")
    {
        if (!IsRecording) return default;
        var site = Sites.GetOrAdd(new SiteKey(name, file, line), static (k, m) => MakeSite(k, m), member);
        Native.Api->ProfileBeginSite((void*)site);
        return new ProfilerZone(true, GC.GetAllocatedBytesForCurrentThread());
    }

    /// <summary>A value over time in the profiler's counters (and its graph), e.g. how many agents path.</summary>
    /// <param name="name">A fixed text: each distinct name is kept for the rest of the process.</param>
    /// <param name="value">The value in this frame.</param>
    public static void Counter(string name, double value)
    {
        if (!IsRecording) return;
        Native.Api->ProfileCounter(Interned.Get(name), value);
    }

    /// <summary>Engine internals: the zone deep profiling puts at the start of every method of the game's scripts
    /// (the Profiler window's "Deep C# profiling" rebuilds them with it). Not for game code.</summary>
    /// <param name="site">The method's site, made at the first call while recording.</param>
    /// <param name="name">"Type.Method".</param>
    /// <param name="file">The script.</param>
    /// <param name="line">The method's line.</param>
    /// <returns>The zone, ended when disposed.</returns>
    [System.ComponentModel.EditorBrowsable(System.ComponentModel.EditorBrowsableState.Never)]
    public static ProfilerZone Deep(ref nint site, string name, string file, int line)
    {
        if (Native.Api == null || Native.Api->ProfileActive() == 0) return default;
        if (site == 0) site = Sites.GetOrAdd(new SiteKey(name, file, line), static (k, m) => MakeSite(k, m), name);
        Native.Api->ProfileBeginSite((void*)site);
        return new ProfilerZone(true, GC.GetAllocatedBytesForCurrentThread());
    }

    private static IntPtr MakeSite(SiteKey k, string member)
    {
        Span<byte> n = stackalloc byte[256], f = stackalloc byte[512], m = stackalloc byte[256];
        fixed (byte* pn = Utf8(k.Name, n), pf = Utf8(k.File, f), pm = Utf8(member, m))
            return (IntPtr)Native.Api->ProfileSite(pn, pf, k.Line, pm);
    }

    // a zero-terminated UTF-8 copy (on the stack when it fits)
    private static Span<byte> Utf8(string text, Span<byte> buffer)
    {
        int bytes = Encoding.UTF8.GetByteCount(text);
        if (bytes + 1 > buffer.Length) buffer = new byte[bytes + 1];
        int n = Encoding.UTF8.GetBytes(text, buffer);
        buffer[n] = 0;
        return buffer[..(n + 1)];
    }

    internal static void ArgText(string text)
    {
        Span<byte> buffer = stackalloc byte[256];
        fixed (byte* p = Utf8(text, buffer)) Native.Api->ProfileArgText(p);
    }

    internal static void ArgValue(double value) => Native.Api->ProfileArgValue(value);

    internal static void End(long allocatedAtStart) =>
        Native.Api->ProfileEndAlloc(GC.GetAllocatedBytesForCurrentThread() - allocatedAtStart);
}

/// <summary>A zone started by <see cref="Profiler.Zone"/>; ends when disposed.</summary>
public readonly struct ProfilerZone : IDisposable
{
    private readonly bool _open;
    private readonly long _allocated;  // GC.GetAllocatedBytesForCurrentThread() when it started
    internal ProfilerZone(bool open, long allocated)
    {
        _open = open;
        _allocated = allocated;
    }

    /// <summary>Adds a text to the zone (an asset's name, a state): shown in the profiler with it. Copied only while recording.</summary>
    /// <param name="text">The text.</param>
    /// <returns>The same zone (for <c>using</c>).</returns>
    public unsafe ProfilerZone Arg(string text)
    {
        if (_open && Native.Api != null) Profiler.ArgText(text);
        return this;
    }

    /// <summary>Adds a number to the zone (how many entities, bytes): shown in the profiler with it.</summary>
    /// <param name="value">The number.</param>
    /// <returns>The same zone (for <c>using</c>).</returns>
    public unsafe ProfilerZone Arg(double value)
    {
        if (_open && Native.Api != null) Profiler.ArgValue(value);
        return this;
    }

    /// <summary>Ends the zone (with the C# memory allocated inside it).</summary>
    public unsafe void Dispose()
    {
        if (_open && Native.Api != null) Profiler.End(_allocated);
    }
}
