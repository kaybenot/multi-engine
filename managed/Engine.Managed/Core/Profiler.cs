using MultiEngine.Interop;

namespace MultiEngine;

/// <summary>
/// Times parts of your own code in the Profiler (Window &gt; Analysis &gt; Profiler, package
/// me.profiler), next to the engine's zones. Every system's OnTick, handlers and events are
/// already timed by the engine; use this for the parts inside them.
/// </summary>
/// <remarks>
/// Costs one check while nothing is recording. Zones nest: a zone opened inside another shows
/// up under it in the timeline and the hierarchy.
/// </remarks>
/// <example>
/// <code>
/// public override void OnTick(float dt)
/// {
///     using (Profiler.Zone("Pathfinding"))
///         UpdatePaths();
///     using var _ = Profiler.Zone("Combat");   // until the end of the method
///     ResolveHits();
/// }
/// </code>
/// </example>
public static unsafe class Profiler
{
    /// <summary>True while the profiler records (e.g. to skip collecting expensive statistics otherwise).</summary>
    public static bool IsRecording => Native.Api != null && Native.Api->ProfileActive() != 0;

    /// <summary>Starts a timed zone; disposing the result ends it.</summary>
    /// <param name="name">Shown in the profiler. Use a fixed text (not one built every call): each distinct name is kept for the rest of the process.</param>
    /// <returns>The zone: dispose it (<c>using</c>) to end it.</returns>
    public static ProfilerZone Zone(string name)
    {
        if (!IsRecording) return default;
        Native.Api->ProfileBegin(Interned.Get(name));
        return new ProfilerZone(true);
    }
}

/// <summary>A zone started by <see cref="Profiler.Zone"/>; ends when disposed.</summary>
public readonly struct ProfilerZone : IDisposable
{
    private readonly bool _open;
    internal ProfilerZone(bool open) => _open = open;

    /// <summary>Ends the zone.</summary>
    public unsafe void Dispose()
    {
        if (_open && Native.Api != null) Native.Api->ProfileEnd();
    }
}
