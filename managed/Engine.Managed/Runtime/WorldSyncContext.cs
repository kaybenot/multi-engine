using System.Collections.Concurrent;

namespace MultiEngine.Runtime;

/// <summary>
/// Makes <c>await</c> in gameplay code come back to the world's thread. Every call into a
/// world's systems runs with this context installed, so the code after an <c>await</c> (for
/// example <c>await Db.LoadAsync&lt;T&gt;(key)</c>) is queued here and runs at the start of the
/// world's next tick (server) or frame (client), on the main thread, where the world, the
/// network API and the database may be used.
/// </summary>
/// <remarks>
/// Continuations of a world that stopped, or of game code that was hot reloaded, are dropped:
/// they belong to code that no longer runs (and would keep the old assemblies loaded).
/// </remarks>
internal sealed class WorldSyncContext : SynchronizationContext
{
    private readonly ConcurrentQueue<(SendOrPostCallback Callback, object? State)> _queue = new();
    private readonly int _threadId = Environment.CurrentManagedThreadId;
    private volatile bool _closed;

    /// <summary>The pieces of work that wait for time (<see cref="Work.Yield"/>), on the world's thread.</summary>
    internal readonly WorkQueue Pieces = new();

    public bool HasWork => !_queue.IsEmpty || Pieces.HasWork;

    public override void Post(SendOrPostCallback d, object? state)
    {
        if (!_closed) _queue.Enqueue((d, state));
    }

    public override void Send(SendOrPostCallback d, object? state)
    {
        if (Environment.CurrentManagedThreadId == _threadId)
        {
            d(state);
            return;
        }
        throw new InvalidOperationException("synchronous calls into a world from another thread are not supported");
    }

    public override SynchronizationContext CreateCopy() => this;

    /// <summary>World stopped or code reloaded: nothing queued (or queued later) runs any more.</summary>
    public void Close()
    {
        _closed = true;
        _queue.Clear();
        Pieces.Close();
    }

    /// <summary>Runs what was queued before this call. What gets queued meanwhile waits for the next tick.</summary>
    public int Run(Action<Exception> onError)
    {
        int count = _queue.Count;
        int ran = 0;
        using var scope = Enter();
        for (int i = 0; i < count && !_closed && _queue.TryDequeue(out var item); i++)
        {
            try { item.Callback(item.State); }
            catch (Exception ex) { onError(ex); }
            ran++;
        }
        ran += Pieces.Run(onError);
        return ran;
    }

    /// <summary>Installs this context on the current thread until the scope is disposed.</summary>
    public Scope Enter()
    {
        var previous = Current;
        SetSynchronizationContext(this);
        return new Scope(previous);
    }

    public readonly struct Scope : IDisposable
    {
        private readonly SynchronizationContext? _previous;
        public Scope(SynchronizationContext? previous) { _previous = previous; }
        public void Dispose() => SetSynchronizationContext(_previous);
    }
}
