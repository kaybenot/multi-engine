using System.Collections.Concurrent;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using MultiEngine.Interop;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>Called for each event of type T. The reference is valid only during the call.</summary>
public delegate void EventCallback<T>(in T e) where T : unmanaged, IEvent;

/// <summary>
/// Local events of one world (the server, or one client): systems, UI and engine modules tell
/// each other "this happened" without adding throw-away components to entities.
/// <list type="bullet">
/// <item><b>Emit</b> queues a copy of the event. Nothing runs inside <c>Emit</c>.</item>
/// <item><b>Push</b>: <c>[Handler] void OnX(in MyEvent e)</c> in a system, or <see cref="Subscribe{T}"/>
/// from any object. Handlers run when the event is dispatched: right after the system callback
/// that emitted it returns (and at the end of the frame), in emission order. So a handler may
/// create or destroy entities without breaking <c>ref</c>s the emitting code still holds.</item>
/// <item><b>Pull</b>: <c>foreach (ref readonly var e in Events.Read&lt;MyEvent&gt;())</c> in a system: every
/// event since that system's previous read (events stay readable for this and the next frame).</item>
/// </list>
/// Events never leave their world. To reach the other side, send an RPC (its handler can emit an
/// event there). In the editor, Window > Analysis > Events shows them live.
/// </summary>
public sealed unsafe class EventBus
{
    private readonly void* _world;
    private readonly WorldContext _context;
    private readonly uint* _pending;
    private readonly Dictionary<Type, int> _types = new();
    private readonly HashSet<long> _subscriptions = new();  // router keys owned by this world
    private readonly HashSet<ulong> _readers = new();       // native ids (listed in the editor)

    // Who is running now: the source of emitted events (the editor shows it).
    private GameSystem? _sourceSystem;
    private string? _sourceWhat;
    private byte* _sourceName;

    internal EventBus(void* world, WorldContext context)
    {
        _world = world;
        _context = context;
        _pending = Native.Api->EventPending(world);
    }

    internal void* WorldHandle => _world;

    /// <summary>Queues the event: subscribers run at the next dispatch, readers see it from now on.</summary>
    public void Emit<T>(in T e) where T : unmanaged, IEvent
    {
        int type = TypeIndex<T>();
        T copy = e;  // `e` may be inside a movable object, and the GC may run during the native call
        Native.Api->EventEmit(_world, type, &copy, Source());
    }

    /// <summary>
    /// Calls <paramref name="handler"/> for every T event of this world until the subscription is
    /// disposed. Subscriptions end when the game code is hot-reloaded: subscribe again in
    /// <c>OnReload</c> (or use <c>[Handler]</c> methods in systems, which are bound automatically).
    /// </summary>
    /// <param name="handler">Called with each event, by reference (valid only during the call).</param>
    /// <param name="name">How the editor lists the subscriber (default: the class of the handler).</param>
    /// <returns>Dispose it to stop the calls.</returns>
    public EventSubscription Subscribe<T>(EventCallback<T> handler, string? name = null) where T : unmanaged, IEvent
    {
        ArgumentNullException.ThrowIfNull(handler);
        return SubscribeAs(handler, name ?? DescribeHandler(handler.Method));
    }

    /// <summary>
    /// A reader with its own cursor, for code outside systems (systems use <c>Events.Read&lt;T&gt;()</c>).
    /// Its first <c>Read()</c> returns the events still kept (this and the previous frame).
    /// </summary>
    public EventReader<T> CreateReader<T>(string name) where T : unmanaged, IEvent => new(this, name, skipExisting: false);

    // ------------------------------------------------------------------ engine side

    internal int TypeIndex<T>() where T : unmanaged, IEvent
    {
        if (_types.TryGetValue(typeof(T), out int index)) return index;
        index = EventTypes.Register<T>(_world);
        if (index < 0) throw new InvalidOperationException($"event {T.EventName} could not be registered (see the log above)");
        _types[typeof(T)] = index;
        return index;
    }

    internal EventSubscription SubscribeAs<T>(EventCallback<T> handler, string name) where T : unmanaged, IEvent
    {
        int type = TypeIndex<T>();
        byte* label = Interned.Get(name);
        var entry = new EventRouter.Entry(this, label, name, data => handler(in Unsafe.AsRef<T>(data)));
        long key = EventRouter.Add(entry);
        ulong id = Native.Api->EventSubscribe(_world, type, (delegate* unmanaged<long, void*, void>)&EventRouter.OnEvent, key, label);
        if (id == 0)
        {
            EventRouter.Remove(key);
            throw new InvalidOperationException($"cannot subscribe to {T.EventName}");
        }
        entry.NativeId = id;
        _subscriptions.Add(key);
        return new EventSubscription(this, key);
    }

    internal void AddReader(int type, string name)
    {
        ulong id = Native.Api->EventAddReader(_world, type, Interned.Get(name));
        if (id != 0) _readers.Add(id);
    }

    internal void Unsubscribe(long key)
    {
        if (!_subscriptions.Remove(key)) return;
        if (EventRouter.Remove(key) is { } entry) Native.Api->EventUnsubscribe(_world, entry.NativeId);
    }

    /// <summary>Hot reload / world end: nothing of the old game code may stay referenced.</summary>
    internal void Reset()
    {
        foreach (long key in _subscriptions)
            if (EventRouter.Remove(key) is { } entry) Native.Api->EventUnsubscribe(_world, entry.NativeId);
        _subscriptions.Clear();
        foreach (ulong id in _readers) Native.Api->EventUnsubscribe(_world, id);
        _readers.Clear();
        _types.Clear();
        ClearSource();
    }

    /// <summary>Runs handlers for what was emitted (cheap when nothing was: no native call).</summary>
    internal void Dispatch()
    {
        if (*_pending != 0) Native.Api->EventDispatch(_world);
    }

    internal void SetSource(GameSystem system, string what)
    {
        _sourceSystem = system;
        _sourceWhat = what;
        _sourceName = null;  // resolved only if something is emitted
    }

    internal void ClearSource()
    {
        _sourceSystem = null;
        _sourceWhat = null;
        _sourceName = null;
    }

    private byte* Source()
    {
        if (_sourceName == null && _sourceSystem != null) _sourceName = WorldContext.ProfileName(_sourceSystem, _sourceWhat ?? "?");
        return _sourceName;
    }

    /// <summary>Called by the router for one subscriber and one event.</summary>
    internal void Invoke(EventRouter.Entry entry, void* data)
    {
        GameSystem? system = _sourceSystem;
        string? what = _sourceWhat;
        byte* name = _sourceName;
        _sourceSystem = null;
        _sourceName = entry.Label;  // what the handler emits comes from the handler
        bool profile = Native.Api->ProfileActive() != 0;
        long allocated = 0;
        if (profile)
        {
            Native.Api->ProfileBegin(entry.Label);
            allocated = GC.GetAllocatedBytesForCurrentThread();
        }
        // the host may dispatch outside game code (e.g. what a package's C++ system emitted after the
        // systems ran, like the animators' events): handlers always run in their own world, and the code
        // after an await in a handler comes back to it (WorldSyncContext), never to a pool thread
        using var scope = WorldContext.Enter(_context);
        using var sync = _context.Sync.Enter();
        try { entry.Raw(data); }
        catch (Exception ex) { _context.ReportError(entry.Name, ex); }
        finally
        {
            if (profile) Native.Api->ProfileEndAlloc(GC.GetAllocatedBytesForCurrentThread() - allocated);
            _sourceSystem = system;
            _sourceWhat = what;
            _sourceName = name;
        }
    }

    internal static string DescribeHandler(System.Reflection.MethodInfo method)
    {
        var type = method.DeclaringType;
        // lambdas live in compiler-generated classes ("<>c", "<>c__DisplayClass0_0"): use the class they are in
        while (type is not null && type.Name.StartsWith('<') && type.DeclaringType is not null) type = type.DeclaringType;
        bool generatedMethod = method.Name.StartsWith('<');
        return type is null ? method.Name : generatedMethod ? type.Name : $"{type.Name}.{method.Name}";
    }
}

/// <summary>The world's events as one system sees them (<see cref="GameSystem.Events"/>).</summary>
public sealed class SystemEvents
{
    private readonly EventBus _bus;
    private readonly GameSystem _system;
    private readonly bool _skipExisting;
    private readonly Dictionary<Type, object> _readers = new();

    internal SystemEvents(EventBus bus, GameSystem system, bool skipExisting)
    {
        _bus = bus;
        _system = system;
        _skipExisting = skipExisting;
    }

    /// <summary>The world's bus (to hand to UI objects that are not systems).</summary>
    public EventBus Bus => _bus;

    /// <inheritdoc cref="EventBus.Emit{T}"/>
    public void Emit<T>(in T e) where T : unmanaged, IEvent => _bus.Emit(in e);

    /// <inheritdoc cref="EventBus.Subscribe{T}"/>
    public EventSubscription Subscribe<T>(EventCallback<T> handler, string? name = null) where T : unmanaged, IEvent
    {
        ArgumentNullException.ThrowIfNull(handler);
        return _bus.SubscribeAs(handler, name ?? _system.GetType().Name);
    }

    /// <summary>
    /// T events emitted since this system's previous <c>Read&lt;T&gt;()</c>, oldest first — each one exactly
    /// once, whether the emitter runs before or after this system. Events are kept for this and the
    /// next frame, so read every frame (or tick) to not miss any.
    /// <code>foreach (ref readonly var hit in Events.Read&lt;Hit&gt;()) { ... }</code>
    /// </summary>
    public EventRange<T> Read<T>() where T : unmanaged, IEvent
    {
        if (!_readers.TryGetValue(typeof(T), out var reader))
        {
            // After a hot reload the new system must not get what the old one already handled.
            reader = new EventReader<T>(_bus, $"{_system.GetType().Name} (Read)", _skipExisting);
            _readers[typeof(T)] = reader;
        }
        return ((EventReader<T>)reader).Read();
    }
}

/// <summary>Ends a subscription when disposed.</summary>
public sealed class EventSubscription : IDisposable
{
    private EventBus? _bus;
    private readonly long _key;

    internal EventSubscription(EventBus bus, long key)
    {
        _bus = bus;
        _key = key;
    }

    /// <summary>False once disposed.</summary>
    public bool IsActive => _bus is not null;

    /// <summary>Stops the calls. Safe to call more than once.</summary>
    public void Dispose()
    {
        _bus?.Unsubscribe(_key);
        _bus = null;
    }
}

/// <summary>A cursor over the events of one type: each <see cref="Read"/> returns what is new since the last one.</summary>
public sealed unsafe class EventReader<T> where T : unmanaged, IEvent
{
    private readonly EventChannelView* _channel;
    private ulong _cursor;

    internal EventReader(EventBus bus, string name, bool skipExisting)
    {
        int type = bus.TypeIndex<T>();
        _channel = Native.Api->EventChannel(bus.WorldHandle, type);
        if (_channel == null) throw new InvalidOperationException($"no channel for {T.EventName}");
        _cursor = skipExisting ? _channel->FirstSeq + _channel->Count : _channel->FirstSeq;
        bus.AddReader(type, name);
    }

    /// <summary>True if <see cref="Read"/> would return something.</summary>
    public bool HasNew => _channel->FirstSeq + _channel->Count > Math.Max(_cursor, _channel->FirstSeq);

    /// <summary>Events since the previous call (at most this and the previous frame), oldest first.</summary>
    public EventRange<T> Read()
    {
        ulong first = _channel->FirstSeq;
        ulong end = first + _channel->Count;
        ulong from = Math.Max(_cursor, first);
        _cursor = end;
        if (_channel->Stride != (uint)Unsafe.SizeOf<T>()) return default;  // layout changed by a hot reload
        return new EventRange<T>(_channel, from, end);
    }

    /// <summary>Marks everything emitted so far as read.</summary>
    public void Skip() => _cursor = _channel->FirstSeq + _channel->Count;
}

/// <summary>
/// Events read in place (no copies). An element stays valid until another event of the same type
/// is emitted, so don't keep the <c>ref</c>s; emitting while iterating is fine.
/// </summary>
public readonly unsafe ref struct EventRange<T> where T : unmanaged, IEvent
{
    private readonly EventChannelView* _channel;
    private readonly ulong _from;
    private readonly ulong _to;

    internal EventRange(EventChannelView* channel, ulong from, ulong to)
    {
        _channel = channel;
        _from = from;
        _to = to;
    }

    /// <summary>How many events the range covers (some may have been dropped since, see the remarks of <see cref="EventBus"/>).</summary>
    public int Count => _to > _from ? (int)(_to - _from) : 0;
    /// <summary>True when there is nothing to read.</summary>
    public bool IsEmpty => Count == 0;

    /// <summary>For <c>foreach (ref readonly var e in range)</c>.</summary>
    public Enumerator GetEnumerator() => new(_channel, _from, _to);

    /// <summary>Copies the events into an array (allocates; for keeping them past the frame).</summary>
    public T[] ToArray()
    {
        var result = new List<T>(Count);
        foreach (ref readonly var e in this) result.Add(e);
        return result.ToArray();
    }

    /// <summary>Walks the events in place, oldest first.</summary>
    public ref struct Enumerator
    {
        private readonly EventChannelView* _channel;
        private readonly ulong _end;
        private ulong _next;
        private ulong _current;

        internal Enumerator(EventChannelView* channel, ulong from, ulong to)
        {
            _channel = channel;
            _next = from;
            _end = to;
            _current = 0;
        }

        /// <summary>Advances to the next event; false at the end.</summary>
        public bool MoveNext()
        {
            if (_channel == null) return false;
            if (_next < _channel->FirstSeq) _next = _channel->FirstSeq;  // dropped meanwhile
            if (_next >= _end || _next >= _channel->FirstSeq + _channel->Count) return false;
            _current = _next++;
            return true;
        }

        // Re-reads the channel every time: emitting during the loop may have moved the storage.
        /// <summary>The current event, by reference (valid until another event of this type is emitted).</summary>
        public readonly ref readonly T Current =>
            ref Unsafe.AsRef<T>(_channel->Data + (long)(_current - _channel->FirstSeq) * Unsafe.SizeOf<T>());
    }
}

/// <summary>Routes native subscriber calls to C# delegates.</summary>
internal static unsafe class EventRouter
{
    internal delegate void RawEvent(void* data);

    internal sealed class Entry
    {
        public readonly EventBus Bus;
        public readonly byte* Label;  // interned "Class.Method": editor list, profiler zone, event source
        public readonly string Name;
        public readonly RawEvent Raw;
        public ulong NativeId;

        public Entry(EventBus bus, byte* label, string name, RawEvent raw)
        {
            Bus = bus;
            Label = label;
            Name = name;
            Raw = raw;
        }
    }

    // (map instances tick on several threads: subscribing in one while another dispatches)
    private static readonly ConcurrentDictionary<long, Entry> s_entries = new();
    private static long s_next;

    public static long Add(Entry entry)
    {
        long key = Interlocked.Increment(ref s_next);
        s_entries[key] = entry;
        return key;
    }

    public static Entry? Remove(long key) => s_entries.TryRemove(key, out var entry) ? entry : null;

    [UnmanagedCallersOnly]
    internal static void OnEvent(long key, void* data)
    {
        try
        {
            if (s_entries.TryGetValue(key, out var entry)) entry.Bus.Invoke(entry, data);
        }
        catch (Exception ex)
        {
            try { Log.Error($"C# event handler: {ex}"); }
            catch { /* never let anything escape into native code */ }
        }
    }
}

/// <summary>Registers [Event] structs with a world's native bus.</summary>
internal static unsafe class EventTypes
{
    public static IEnumerable<Type> In(IReadOnlyList<Type> types) =>
        types.Where(t => t.IsValueType && !t.IsGenericTypeDefinition && typeof(IEvent).IsAssignableFrom(t));

    public static int Register<T>(void* world) where T : unmanaged, IEvent
    {
        using var fields = new NativeFields(T.GetFieldLayout());
        using var name = new Utf8String(T.EventName);
        T defaults = new T();
        fixed (NativeFieldDesc* p = fields.Descs)
            return Native.Api->EventRegister(world, name.Ptr, (uint)Unsafe.SizeOf<T>(), p, (uint)fields.Descs.Length, &defaults);
    }

    /// <summary>Makes every event type of the game known up front, so the editor lists them before the first one is emitted.</summary>
    public static void RegisterAll(EventBus bus, IReadOnlyList<Type> types)
    {
        var touch = typeof(EventTypes).GetMethod(nameof(Touch), System.Reflection.BindingFlags.Static | System.Reflection.BindingFlags.NonPublic)!;
        foreach (var type in In(types))
        {
            try { touch.MakeGenericMethod(type).Invoke(null, new object[] { bus }); }
            catch (Exception ex) { Log.Error($"event {type.FullName}: {ex.InnerException?.Message ?? ex.Message}"); }
        }
    }

    private static void Touch<T>(EventBus bus) where T : unmanaged, IEvent => bus.TypeIndex<T>();
}
