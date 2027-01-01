using System.Collections.Concurrent;
using System.Reflection;
using System.Runtime.InteropServices;
using MultiEngine.Interop;

namespace MultiEngine.Runtime;

internal delegate void RawHandler(uint from, ReadOnlySpan<byte> payload);

/// <summary>One world (server or a client) on the C# side: its systems and message handlers.</summary>
internal abstract unsafe class WorldContext
{
    [ThreadStatic] private static WorldContext? s_current;

    /// <summary>The world whose code runs on this thread (CurrentWorld).</summary>
    public static WorldContext? Current => s_current;

    /// <summary>Makes `context` the current world until the scope is disposed (restores the previous one).</summary>
    public static Scope Enter(WorldContext? context)
    {
        var previous = s_current;
        s_current = context;
        return new Scope(previous);
    }

    public readonly struct Scope : IDisposable
    {
        private readonly WorldContext? _previous;
        public Scope(WorldContext? previous) => _previous = previous;
        public void Dispose() => s_current = _previous;
    }

    private readonly Dictionary<Type, object> _services = new();

    /// <summary>MapInstance* / ClientHost* of this world.</summary>
    public abstract nint NativeHost { get; }

    public T Service<T>() where T : class
    {
        if (_services.TryGetValue(typeof(T), out var s)) return (T)s;
        var created = (T)Activator.CreateInstance(typeof(T), nonPublic: true)!;
        _services[typeof(T)] = created;
        return created;
    }

    public readonly World World;
    protected readonly List<GameSystem> Systems = new();
    private readonly Dictionary<uint, List<RawHandler>> _handlers = new();
    private readonly Dictionary<Type, GameSystem> _byType = new();

    public readonly EventBus Events;

    /// <summary>Where the code after an await in this world's systems continues (see WorldSyncContext).</summary>
    public WorldSyncContext Sync { get; private set; } = new();

    private Prefs? _prefs;
    public Prefs Prefs => _prefs ??= PrefsLocation.Open(this);

    protected WorldContext(void* world)
    {
        World = new World(world);
        Events = new EventBus(world, this);
        World.Events = Events;
    }

    public abstract string Name { get; }
    protected abstract Type SystemBase { get; }
    protected abstract void Attach(GameSystem system);
    /// <summary>Whether a system of this type is created in this world at all (server: [OnMaps]).</summary>
    protected virtual bool Accepts(Type systemType) => true;
    /// <summary>Whether a system runs right now (client: [OnMaps] and the map the client is in).</summary>
    internal virtual bool IsActive(GameSystem system) => true;

    /// <summary>The [PredictedStep] methods of the game (null: none).</summary>
    internal PredictionRunner? Prediction;
    /// <summary>The game's [InputValidator] methods (a map instance; null: none).</summary>
    internal InputValidatorRunner? Validators;
    /// <summary>Every type of the game's assemblies (and packages' C#) this world was built from.</summary>
    internal IReadOnlyList<Type> Types = Array.Empty<Type>();

    /// <summary>Instantiates every system of this side and binds its [Handler] methods.</summary>
    /// <param name="allTypes">Every type of the game assemblies.</param>
    /// <param name="reloading">Hot reload: event readers start after what the old systems already saw.</param>
    public void Build(IReadOnlyList<Type> allTypes, bool reloading = false)
    {
        Sync.Close();
        Sync = new WorldSyncContext();
        ReleaseLoadingScreens();
        Systems.Clear();
        _listening.Clear();
        _handlers.Clear();
        _byType.Clear();
        Events.Reset();
        EventTypes.RegisterAll(Events, allTypes);
        // predicted game code ([PredictedStep]) of a map instance or a client
        Prediction = this is ServerContext or ClientContext ? PredictionRunner.Create(NativeHost, this is ServerContext, World, this, allTypes) : null;
        Validators = this is ServerContext ? InputValidatorRunner.Create(allTypes) : null;
        Types = allTypes;
        var types = allTypes
            .Where(t => t.IsClass && !t.IsAbstract && t.IsSubclassOf(SystemBase) && t.GetConstructor(Type.EmptyTypes) != null && Accepts(t))
            .OrderBy(t => t.GetCustomAttribute<UpdateOrderAttribute>()?.Order ?? 0)
            .ThenBy(t => t.FullName, StringComparer.Ordinal);
        foreach (var type in types)
        {
            GameSystem system;
            try { system = (GameSystem)Activator.CreateInstance(type)!; }
            catch (Exception ex) { Log.Error($"[{Name}] cannot create {type.FullName}: {ex.InnerException?.Message ?? ex.Message}"); continue; }
            system.World = World;
            system.Context = this;
            system.Events = new SystemEvents(Events, system, reloading);
            Attach(system);
            Systems.Add(system);
            _byType[type] = system;
            BindHandlers(system);
        }
    }

    public void ClearSystems()
    {
        Events.Reset();  // subscriptions hold delegates into the game code
        Sync.Close();    // so do pending awaits
        Sync = new WorldSyncContext();
        ReleaseLoadingScreens();  // code after an await would have: it never runs
        _prefs?.ReleaseSections();
        Systems.Clear();
        _listening.Clear();
        _handlers.Clear();
        _byType.Clear();
    }

    /// <summary>Milliseconds that queued pieces of work may take in this tick / frame (<see cref="Work.Budget"/>).</summary>
    internal float WorkBudget => WorkBudgetChosen > 0f ? WorkBudgetChosen : ProjectWorkBudget;
    /// <summary>What the game chose (0: the project's setting).</summary>
    internal float WorkBudgetChosen;
    /// <summary>The project's setting (Player > Loading screen).</summary>
    private protected virtual float ProjectWorkBudget => Native.Api == null || Native.Api->WorkBudget == null ? 4f : Native.Api->WorkBudget(null, null);
    /// <summary>A loading screen covers what this world's player sees.</summary>
    private protected virtual bool CoversPicture => false;
    /// <summary>The holds that code of this world has on loading screens end.</summary>
    private protected virtual void ReleaseLoadingScreens() { }

    /// <summary>Start of every tick / frame: the code waiting after an await, then prefs autosave.</summary>
    public unsafe void Update()
    {
        Sync.Pieces.BeginFrame(WorkBudget, CoversPicture);
        if (Sync.HasWork)
        {
            bool profile = Native.Api->ProfileActive() != 0;
            if (profile) Native.Api->ProfileBegin(Interned.Get("Async continuations"));
            Events.ClearSource();
            try { Sync.Run(ex => ReportError("code after await", ex)); }
            finally
            {
                if (profile) Native.Api->ProfileEnd();
                Events.Dispatch();
            }
        }
        _prefs?.Update();
    }

    /// <summary>The world is being destroyed (after OnStop): nothing continues, prefs and the database are written.</summary>
    public virtual void Shutdown()
    {
        Sync.Close();
        _prefs?.Close();
        using var scope = Enter(this);
        foreach (var service in _services.Values)
        {
            try { (service as IDisposable)?.Dispose(); }
            catch (Exception ex) { ReportError(service.GetType().Name + ".Dispose", ex); }
        }
        _services.Clear();
    }

    public T GetSystem<T>() where T : GameSystem =>
        _byType.TryGetValue(typeof(T), out var s) ? (T)s : throw new InvalidOperationException($"no system {typeof(T).Name} in {Name}");

    /// <summary>True if a system of this world handles the message.</summary>
    public bool HandlesRpc(uint rpcId) => _handlers.ContainsKey(rpcId);

    /// <summary>Whether a message nobody here handles is worth a warning (see GlobalContext, ServerContext).</summary>
    protected virtual bool ReportsUnhandled(uint rpcId) => true;

    public void Dispatch(uint from, uint rpcId, ReadOnlySpan<byte> payload)
    {
        using var sync = Sync.Enter();
        if (!_handlers.TryGetValue(rpcId, out var list))
        {
            if (ReportsUnhandled(rpcId)) Log.Warn($"[{Name}] no [Handler] for message {rpcId:x8}");
            return;
        }
        try
        {
            foreach (var handler in list)
            {
                try { handler(from, payload); }
                catch (NetReadException ex) { Log.Warn($"[{Name}] malformed message {rpcId:x8} from {from}: {ex.Message}"); return; }
                catch (Exception ex) { Log.Error($"[{Name}] handler for {rpcId:x8} threw: {ex}"); }
            }
        }
        finally
        {
            Events.ClearSource();
            Events.Dispatch();
        }
    }

    /// <summary>Runs <paramref name="action"/> for every system; an exception in one system doesn't stop the others.
    /// While the profiler records, every call is a zone named "System.Method".</summary>
    public unsafe void ForEach<TSystem>(string what, Action<TSystem> action) where TSystem : GameSystem
    {
        using var sync = Sync.Enter();
        bool profile = Native.Api->ProfileActive() != 0;
        foreach (var s in Systems) Run(s, what, action, profile);
    }

    private readonly Dictionary<string, GameSystem[]> _listening = new();

    /// <summary>The systems with code of their own for a callback that may come thousands of times a second: a replicated world
    /// has hundreds of changes a tick, and most systems want none of them. Worked out once; empty: nobody needs to be called.</summary>
    /// <param name="what">The callback's name.</param>
    /// <param name="callback">The method, as a delegate of a system: <c>s => s.OnComponentChanged</c>.</param>
    public GameSystem[] Listening<TSystem>(string what, Func<TSystem, Delegate> callback) where TSystem : GameSystem
    {
        if (_listening.TryGetValue(what, out var found)) return found;
        return _listening[what] = Overriding(Systems, callback);
    }

    internal static GameSystem[] Overriding<TSystem>(IEnumerable<GameSystem> systems, Func<TSystem, Delegate> callback) where TSystem : GameSystem =>
        systems.Where(s => s is TSystem typed && callback(typed).Method.DeclaringType != typeof(TSystem)).ToArray();

    /// <summary>As <see cref="ForEach"/>, for the systems <see cref="Listening"/> gave.</summary>
    public unsafe void ForEachOf<TSystem>(GameSystem[] systems, string what, Action<TSystem> action) where TSystem : GameSystem
    {
        using var sync = Sync.Enter();
        bool profile = Native.Api->ProfileActive() != 0;
        foreach (var s in systems) Run(s, what, action, profile);
    }

    private unsafe void Run<TSystem>(GameSystem s, string what, Action<TSystem> action, bool profile) where TSystem : GameSystem
    {
        if (s is not TSystem typed || !IsActive(s)) return;
        long allocated = 0;
        if (profile)
        {
            Native.Api->ProfileBegin(ProfileName(s, what));
            allocated = GC.GetAllocatedBytesForCurrentThread();
        }
        Events.SetSource(s, what);
        try { action(typed); }
        catch (Exception ex) { ReportError(s, what, ex); }
        finally
        {
            // the zone ends with what the system allocated (GC Alloc in the profiler)
            if (profile) Native.Api->ProfileEndAlloc(GC.GetAllocatedBytesForCurrentThread() - allocated);
            Events.ClearSource();
        }
        // Event handlers run right after the system that emitted the events.
        Events.Dispatch();
    }

    private int _started;  // systems whose OnStart ran

    /// <summary>OnStart of the systems, one after another, until <paramref name="budgetMs"/> have passed (0: all of them).
    /// True when every one ran; otherwise it goes on with the next call.</summary>
    public unsafe bool StartSystems(double budgetMs)
    {
        using var sync = Sync.Enter();
        bool profile = Native.Api->ProfileActive() != 0;
        long from = System.Diagnostics.Stopwatch.GetTimestamp();
        while (_started < Systems.Count)
        {
            Run<GameSystem>(Systems[_started++], nameof(GameSystem.OnStart), s => s.OnStart(), profile);
            if (budgetMs > 0 && _started < Systems.Count && System.Diagnostics.Stopwatch.GetElapsedTime(from).TotalMilliseconds >= budgetMs) return false;
        }
        return true;
    }

    // The same error every tick would flood the console: each one is shown once per world.
    private readonly HashSet<string> _reportedErrors = new();

    private void ReportError(GameSystem system, string what, Exception ex) => ReportError($"{system.GetType().Name}.{what}", ex);

    internal void ReportError(string where, Exception ex)
    {
        string key = $"{where}:{ex.GetType().FullName}:{ex.Message}";
        if (_reportedErrors.Count < 1000 && _reportedErrors.Add(key))
            Log.Error($"[{Name}] {where} threw: {ex}\n(the same error is not shown again)");
    }

    // (map instances tick on several threads)
    private static readonly ConcurrentDictionary<(Type, string), IntPtr> s_profileNames = new();

    /// <summary>Hot reload: the cache holds game types, which would keep the old assemblies loaded.</summary>
    public static void ClearNameCache() => s_profileNames.Clear();

    /// <summary>Interned "System.Method": profiler zone and source of the events it emits.</summary>
    internal static unsafe byte* ProfileName(GameSystem system, string what)
    {
        var key = (system.GetType(), what);
        if (!s_profileNames.TryGetValue(key, out var name))
        {
            using var text = new Utf8String($"{system.GetType().Name}.{what}");
            name = (IntPtr)Native.Api->ProfileName(text.Ptr);  // interned natively: the same pointer for the same text
            s_profileNames[key] = name;
        }
        return (byte*)name;
    }

    private void BindHandlers(GameSystem system)
    {
        const BindingFlags flags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
        for (var type = system.GetType(); type != null && type != typeof(object); type = type.BaseType)
        {
            foreach (var method in type.GetMethods(flags | BindingFlags.DeclaredOnly))
            {
                if (method.GetCustomAttribute<HandlerAttribute>() is null) continue;
                try
                {
                    if (HandlerBinder.EventTypeOf(method) is { } eventType)
                    {
                        HandlerBinder.BindEvent(system, method, eventType, Events);
                        continue;
                    }
                    var (rpcId, raw) = HandlerBinder.Bind(system, method, this is ServerContext or GlobalContext);
                    string what = method.Name;
                    RawHandler handler = (from, payload) =>
                    {
                        if (!IsActive(system)) return;  // [OnMaps] on a client in another map
                        Events.SetSource(system, what);  // events emitted by the handler come from it
                        raw(from, payload);
                    };
                    if (!_handlers.TryGetValue(rpcId, out var list)) _handlers[rpcId] = list = new List<RawHandler>();
                    list.Add(handler);
                }
                catch (Exception ex)
                {
                    Log.Error($"[{Name}] {type.Name}.{method.Name}: {ex.InnerException?.Message ?? ex.Message}");
                }
            }
        }
    }
}

internal sealed unsafe class ServerContext : WorldContext
{
    public readonly ServerNet Net;
    private readonly void* _server;
    /// <summary>The process the instance runs in (me::IInstanceHost*): maps, other instances.</summary>
    public readonly void* Process;
    public readonly string Map;
    public readonly uint InstanceId;

    public ServerContext(void* server, void* world) : base(world)
    {
        _server = server;
        Net = new ServerNet(server, World);
        Process = Native.Api->ServerProcess(server);
        uint instance = 0;
        Map = Marshal.PtrToStringUTF8((IntPtr)Native.Api->ServerMap(server, &instance)) ?? "";
        InstanceId = instance;
    }

    public override nint NativeHost => (nint)_server;
    private protected override float ProjectWorkBudget => Native.Api->WorkBudget(null, _server);
    private protected override void ReleaseLoadingScreens() => Native.Api->ServerLoadingChange(_server, 0, (int)LoadingChange.ReleaseAll, 0f, null);

    /// <summary>"Dungeon#2": the map and the instance (logs, the profiler).</summary>
    public override string Name => Map.Length > 0 ? $"{Map}#{InstanceId}" : "server";
    protected override Type SystemBase => typeof(ServerSystem);
    protected override bool Accepts(Type systemType) => OnMapsAttribute.Allows(systemType, Map);

    // a message the process's global code handles is not unhandled (chat, parties)
    protected override bool ReportsUnhandled(uint rpcId) => GlobalContext.Current?.HandlesRpc(rpcId) != true;

    protected override void Attach(GameSystem system)
    {
        ((ServerSystem)system).Net = Net;
    }
}

/// <summary>Global game code of a server process (GlobalSystem): every player, every map, a world of its own that is never replicated.</summary>
internal sealed unsafe class GlobalContext : WorldContext
{
    public readonly GlobalNet Net;
    /// <summary>me::IInstanceHost*: the process.</summary>
    public readonly void* Process;

    public GlobalContext(void* process, void* world) : base(world)
    {
        Process = process;
        Net = new GlobalNet(process);
        Current = this;
    }

    /// <summary>No map instance: packages' native calls get no host here.</summary>
    public override nint NativeHost => 0;
    public override string Name => "global";

    /// <summary>The global game code of this server process (RPCs reach it before the map instance, on the same thread).</summary>
    internal static new GlobalContext? Current;

    // it hears every message of every player: most of them are for the map instances
    protected override bool ReportsUnhandled(uint rpcId) => false;

    public override void Shutdown()
    {
        if (Current == this) Current = null;
        base.Shutdown();
    }
    protected override Type SystemBase => typeof(GlobalSystem);

    protected override void Attach(GameSystem system)
    {
        ((GlobalSystem)system).Net = Net;
    }
}

internal sealed unsafe class ClientContext : WorldContext
{
    public readonly ClientNet Net;
    public readonly Input Input;
    public readonly int Index;
    private readonly void* _client;

    public ClientContext(void* client, void* world, int index) : base(world)
    {
        _client = client;
        Net = new ClientNet(client, World);
        Input = new Input(client, this);
        Index = index;
        _session = (SessionMode)Native.Api->SessionGetMode(client);  // what OnStart sees
    }

    private SessionMode _session;

    /// <summary>Start of a frame: SessionChanged for the client's systems when Session.Mode changed (the menu went into a game).</summary>
    internal void CheckSession()
    {
        var mode = (SessionMode)Native.Api->SessionGetMode(_client);
        if (mode == _session) return;
        var previous = _session;
        _session = mode;
        Events.ClearSource();
        Events.Emit(new SessionChanged { Mode = mode, Previous = previous });
        Events.Dispatch();
    }

    public override string Name => $"client {Index}";
    public override nint NativeHost => (nint)_client;
    private protected override float ProjectWorkBudget => Native.Api->WorkBudget(_client, null);
    private protected override void ReleaseLoadingScreens() => Native.Api->LoadingChange(_client, 0, (int)LoadingChange.ReleaseAll, 0f, null);
    private protected override bool CoversPicture
    {
        get
        {
            NativeLoadingState state;
            Native.Api->LoadingState(_client, &state, null, 0);
            return state.Covered != 0;
        }
    }
    protected override Type SystemBase => typeof(ClientSystem);

    // The map the client is in (the server moves it): systems with [OnMaps] run only in their maps.
    private uint _mapEpoch = uint.MaxValue;
    private string _map = "";
    private uint _instance;
    private readonly Dictionary<Type, bool> _activeTypes = new();

    public string Map
    {
        get
        {
            RefreshMap();
            return _map;
        }
    }

    public uint InstanceId
    {
        get
        {
            RefreshMap();
            return _instance;
        }
    }

    private void RefreshMap()
    {
        byte* map = null;
        uint instance = 0;
        uint epoch = Native.Api->ClientMap(_client, &map, &instance);
        if (epoch == _mapEpoch) return;
        _mapEpoch = epoch;
        _map = Marshal.PtrToStringUTF8((IntPtr)map) ?? "";
        _instance = instance;
        _activeTypes.Clear();
    }

    internal override bool IsActive(GameSystem system)
    {
        RefreshMap();
        var type = system.GetType();
        if (!_activeTypes.TryGetValue(type, out bool active))
            _activeTypes[type] = active = OnMapsAttribute.Allows(type, _map);
        return active;
    }

    protected override void Attach(GameSystem system)
    {
        var s = (ClientSystem)system;
        s.Net = Net;
        s.Input = Input;
        s.ClientIndex = Index;
    }
}

/// <summary>Turns a [Handler] method into a raw (bytes in) handler, using the generated Read(), or into an event subscription.</summary>
internal static class HandlerBinder
{
    /// <summary>The event type of <c>void Name(in TEvent e)</c> / <c>void Name(TEvent e)</c>, or null.</summary>
    public static Type? EventTypeOf(MethodInfo method)
    {
        var parameters = method.GetParameters();
        if (parameters.Length != 1) return null;
        var type = parameters[0].ParameterType;
        if (type.IsByRef) type = type.GetElementType()!;
        return type.IsValueType && typeof(IEvent).IsAssignableFrom(type) ? type : null;
    }

    public static void BindEvent(GameSystem system, MethodInfo method, Type eventType, EventBus bus)
    {
        if (method.ReturnType != typeof(void)) throw new InvalidOperationException("handlers must return void");
        if (method.GetParameters()[0].IsOut) throw new InvalidOperationException("event handlers take the event as `in TEvent e`");
        var binder = typeof(HandlerBinder).GetMethod(nameof(BindEventOf), BindingFlags.Static | BindingFlags.NonPublic)!;
        binder.MakeGenericMethod(eventType).Invoke(null, new object[] { system, method, bus });
    }

    private static void BindEventOf<T>(GameSystem system, MethodInfo method, EventBus bus) where T : unmanaged, IEvent
    {
        EventCallback<T> inner;
        if (method.GetParameters()[0].ParameterType.IsByRef)
        {
            inner = method.CreateDelegate<EventCallback<T>>(system);
        }
        else
        {
            var byValue = method.CreateDelegate<Action<T>>(system);
            inner = (in T e) => byValue(e);
        }
        EventCallback<T> callback = (in T e) =>
        {
            if (system.Context.IsActive(system)) inner(in e);  // [OnMaps] on a client in another map
        };
        bus.SubscribeAs(callback, $"{system.GetType().Name}.{method.Name}");
    }

    public static (uint RpcId, RawHandler Handler) Bind(GameSystem system, MethodInfo method, bool server)
    {
        var parameters = method.GetParameters();
        Type messageType;
        if (server)
        {
            if (parameters.Length != 2 || parameters[0].ParameterType != typeof(Player))
                throw new InvalidOperationException("server handlers must look like: void Name(Player from, TMessage message)");
            messageType = parameters[1].ParameterType;
        }
        else
        {
            if (parameters.Length != 1)
                throw new InvalidOperationException("client handlers must look like: void Name(TMessage message)");
            messageType = parameters[0].ParameterType;
        }
        if (method.ReturnType != typeof(void)) throw new InvalidOperationException("handlers must return void");

        var contract = typeof(IRpcMessage<>).MakeGenericType(messageType);
        if (!contract.IsAssignableFrom(messageType))
            throw new InvalidOperationException($"{messageType.Name} is not a message (add [ServerRpc] or [ClientRpc] and make it partial)");

        var binder = typeof(HandlerBinder).GetMethod(server ? nameof(BindServer) : nameof(BindClient), BindingFlags.Static | BindingFlags.NonPublic)!;
        return ((uint, RawHandler))binder.MakeGenericMethod(messageType).Invoke(null, new object[] { system, method })!;
    }

    private static (uint, RawHandler) BindServer<TMessage>(GameSystem system, MethodInfo method) where TMessage : IRpcMessage<TMessage>
    {
        if (TMessage.RpcDirection != RpcDirection.ToServer)
            throw new InvalidOperationException($"{TMessage.RpcName} is a [ClientRpc]; the server cannot receive it");
        var call = method.CreateDelegate<Action<Player, TMessage>>(system);
        RawHandler handler = (from, payload) =>
        {
            var reader = new NetReader(payload);
            var message = TMessage.Read(ref reader);
            call(new Player(from), message);
        };
        return (TMessage.RpcId, handler);
    }

    private static (uint, RawHandler) BindClient<TMessage>(GameSystem system, MethodInfo method) where TMessage : IRpcMessage<TMessage>
    {
        if (TMessage.RpcDirection != RpcDirection.ToClient)
            throw new InvalidOperationException($"{TMessage.RpcName} is a [ServerRpc]; clients cannot receive it");
        var call = method.CreateDelegate<Action<TMessage>>(system);
        RawHandler handler = (from, payload) =>
        {
            var reader = new NetReader(payload);
            call(TMessage.Read(ref reader));
        };
        return (TMessage.RpcId, handler);
    }
}
