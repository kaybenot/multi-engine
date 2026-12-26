using System.Diagnostics;
using System.Runtime.CompilerServices;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>
/// Heavy work in pieces: a loop that creates a thousand entities, or builds a level, without stopping the picture or the
/// server's ticks. <c>await Work.Yield()</c> after each piece goes on at once while there is time, and in the next frame
/// (server: tick) when this one's is spent.
/// </summary>
/// <remarks>
/// <para>How much time that is: Project Settings &gt; Player &gt; Loading screen, or <see cref="Budget"/>. Behind a loading
/// screen a client takes much more. Several jobs of a world share it, each getting on a piece at a time.</para>
/// <para>A piece is not cut in the middle: keep it to a few milliseconds. Computing that touches neither
/// <see cref="World"/> nor the network can go to another core instead (<c>await Task.Run(...)</c>; in browser builds
/// without threads that stops the page, so prefer pieces there).</para>
/// <para>Code after an <c>await</c> of a world that ended, or that was hot reloaded, never runs.</para>
/// </remarks>
/// <example>
/// <code>
/// await LoadingScreen.Run("@loading.village", async load =&gt;
/// {
///     for (int i = 0; i &lt; houses.Count; i++)
///     {
///         Build(houses[i]);
///         load.Progress = (i + 1f) / houses.Count;
///         await Work.Yield();
///     }
/// });
/// </code>
/// </example>
public static class Work
{
    /// <summary>The end of a piece of work: goes on at once while this frame (tick) has time and nobody else waits,
    /// otherwise when it is this job's turn. Outside of a world's code (inside <c>Task.Run</c>) it does nothing.</summary>
    /// <returns>Something to <c>await</c>.</returns>
    public static YieldAwaitable Yield() => new(WorldContext.Current?.Sync, nextFrame: false);

    /// <summary>Goes on in the next frame (client) or tick (server), whatever time is left in this one.</summary>
    /// <returns>Something to <c>await</c>.</returns>
    /// <example>
    /// <code>
    /// while (!door.IsOpen) await Work.NextFrame();
    /// </code>
    /// </example>
    public static YieldAwaitable NextFrame() => new(WorldContext.Current?.Sync, nextFrame: true);

    /// <summary>
    /// Milliseconds a frame (client) or tick (server) that this world's pieces of work may take. The project's setting until
    /// the game chooses one; 0 goes back to it. The world runs at least one piece a frame.
    /// </summary>
    /// <exception cref="InvalidOperationException">Set outside of a world's code.</exception>
    public static float Budget
    {
        get => WorldContext.Current?.WorkBudget ?? 0f;
        set
        {
            var world = WorldContext.Current ?? throw new InvalidOperationException("Work.Budget belongs to a world: set it in the code of a system");
            world.WorkBudgetChosen = float.IsFinite(value) ? Math.Max(value, 0f) : 0f;
            world.Sync.Pieces.SetBudget(world.WorkBudget);
        }
    }

    /// <summary>What <see cref="Yield"/> and <see cref="NextFrame"/> return: only to be awaited.</summary>
    public readonly struct YieldAwaitable : ICriticalNotifyCompletion
    {
        private readonly WorldSyncContext? _sync;
        private readonly bool _nextFrame;

        internal YieldAwaitable(WorldSyncContext? sync, bool nextFrame)
        {
            _sync = sync;
            _nextFrame = nextFrame;
        }

        /// <summary>For <c>await</c>.</summary>
        public YieldAwaitable GetAwaiter() => this;
        /// <summary>For <c>await</c>: whether the work goes on without waiting.</summary>
        public bool IsCompleted => _sync is null || (!_nextFrame && _sync.Pieces.GoesOn());
        /// <summary>For <c>await</c>.</summary>
        public void GetResult() { }
        /// <summary>For <c>await</c>.</summary>
        public void OnCompleted(Action continuation)
        {
            if (_nextFrame) _sync!.Post(static c => ((Action)c!)(), continuation);
            else _sync!.Pieces.Add(continuation);
        }
        /// <summary>For <c>await</c>.</summary>
        public void UnsafeOnCompleted(Action continuation) => OnCompleted(continuation);
    }
}

/// <summary>The queue behind <see cref="Work.Yield"/>: one per world, on its thread.</summary>
internal sealed class WorkQueue
{
    private const double LongPieceMs = 100.0;

    private readonly Queue<Action> _waiting = new();
    private readonly HashSet<string> _named = new();
    private long _frameStart, _deadline;
    private long _pieceStart;
    private bool _covered;
    private bool _closed;
    private string _running = "";

    public bool HasWork => _waiting.Count > 0;

    /// <summary>A new frame or tick starts: its time for pieces of work.</summary>
    public void BeginFrame(float budgetMs, bool covered)
    {
        _frameStart = _pieceStart = Stopwatch.GetTimestamp();
        SetBudget(budgetMs);
        _covered = covered;
    }

    /// <summary>Counted from the start of this frame.</summary>
    public void SetBudget(float budgetMs) => _deadline = _frameStart + (long)(budgetMs * Stopwatch.Frequency / 1000.0);

    /// <summary>A piece ended: may the same job go on right now?</summary>
    public bool GoesOn()
    {
        long now = PieceEnded();
        return _waiting.Count == 0 && now < _deadline;
    }

    public void Add(Action continuation)
    {
        if (!_closed) _waiting.Enqueue(continuation);
    }

    public void Close()
    {
        _closed = true;
        _waiting.Clear();
    }

    /// <summary>Runs jobs in turn until the time is spent, at least one.</summary>
    public int Run(Action<Exception> onError)
    {
        int ran = 0;
        while (!_closed && _waiting.TryDequeue(out var next))
        {
            _pieceStart = Stopwatch.GetTimestamp();
            _running = NameOf(next);
            try { next(); }
            catch (Exception ex) { onError(ex); }
            ran++;
            if (PieceEnded() >= _deadline) break;
        }
        _running = "";
        return ran;
    }

    // A piece that stopped the loading screen's picture: its job gets a line in the log.
    private long PieceEnded()
    {
        long now = Stopwatch.GetTimestamp();
        double ms = (now - _pieceStart) * 1000.0 / Stopwatch.Frequency;
        _pieceStart = now;
        if (_covered && ms > LongPieceMs && _named.Add(_running))
            Log.Warn($"a piece of work{(_running.Length > 0 ? " of " + _running : "")} took {ms:0} ms while a loading screen was up: the picture stood still. Await Work.Yield() more often.");
        return now;
    }

    // The async method behind a continuation: "Village.Build" (its state machine is a nested type "<Build>d__3").
    private static string NameOf(Action continuation)
    {
        var box = continuation.Target?.GetType();
        if (box is null || !box.IsGenericType) return "";
        foreach (var argument in box.GetGenericArguments())
        {
            int end = argument.Name.IndexOf('>');
            if (argument.Name.StartsWith('<') && end > 1) return $"{argument.DeclaringType?.Name.Split('<')[0]}.{argument.Name[1..end]}";
        }
        return "";
    }
}
