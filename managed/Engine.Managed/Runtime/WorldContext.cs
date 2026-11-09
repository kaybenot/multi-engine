using System.Reflection;
using MultiEngine.Interop;

namespace MultiEngine.Runtime;

internal delegate void RawHandler(uint from, ReadOnlySpan<byte> payload);

/// <summary>One world (server or a client) on the C# side: its systems and message handlers.</summary>
internal abstract unsafe class WorldContext
{
    public readonly World World;
    protected readonly List<GameSystem> Systems = new();
    private readonly Dictionary<uint, List<RawHandler>> _handlers = new();
    private readonly Dictionary<Type, GameSystem> _byType = new();

    protected WorldContext(void* world) { World = new World(world); }

    public abstract string Name { get; }
    protected abstract Type SystemBase { get; }
    protected abstract void Attach(GameSystem system);

    /// <summary>Instantiates every system of this side and binds its [Handler] methods.</summary>
    public void Build(IReadOnlyList<Type> allTypes)
    {
        Systems.Clear();
        _handlers.Clear();
        _byType.Clear();
        var types = allTypes
            .Where(t => t.IsClass && !t.IsAbstract && t.IsSubclassOf(SystemBase) && t.GetConstructor(Type.EmptyTypes) != null)
            .OrderBy(t => t.GetCustomAttribute<UpdateOrderAttribute>()?.Order ?? 0)
            .ThenBy(t => t.FullName, StringComparer.Ordinal);
        foreach (var type in types)
        {
            GameSystem system;
            try { system = (GameSystem)Activator.CreateInstance(type)!; }
            catch (Exception ex) { Log.Error($"[{Name}] cannot create {type.FullName}: {ex.InnerException?.Message ?? ex.Message}"); continue; }
            system.World = World;
            system.Context = this;
            Attach(system);
            Systems.Add(system);
            _byType[type] = system;
            BindHandlers(system);
        }
    }

    public void ClearSystems()
    {
        Systems.Clear();
        _handlers.Clear();
        _byType.Clear();
    }

    public T GetSystem<T>() where T : GameSystem =>
        _byType.TryGetValue(typeof(T), out var s) ? (T)s : throw new InvalidOperationException($"no system {typeof(T).Name} in {Name}");

    public void Dispatch(uint from, uint rpcId, ReadOnlySpan<byte> payload)
    {
        if (!_handlers.TryGetValue(rpcId, out var list))
        {
            Log.Warn($"[{Name}] no [Handler] for message {rpcId:x8}");
            return;
        }
        foreach (var handler in list)
        {
            try { handler(from, payload); }
            catch (NetReadException ex) { Log.Warn($"[{Name}] malformed message {rpcId:x8} from {from}: {ex.Message}"); return; }
            catch (Exception ex) { Log.Error($"[{Name}] handler for {rpcId:x8} threw: {ex}"); }
        }
    }

    /// <summary>Runs <paramref name="action"/> for every system; an exception in one system doesn't stop the others.
    /// While the profiler records, every call is a zone named "System.Method".</summary>
    public unsafe void ForEach<TSystem>(string what, Action<TSystem> action) where TSystem : GameSystem
    {
        bool profile = Native.Api->ProfileActive() != 0;
        foreach (var s in Systems)
        {
            if (s is not TSystem typed) continue;
            if (profile) Native.Api->ProfileBegin(ProfileName(s, what));
            try { action(typed); }
            catch (Exception ex) { ReportError(s, what, ex); }
            finally { if (profile) Native.Api->ProfileEnd(); }
        }
    }

    // The same error every tick would flood the console: each one is shown once per world.
    private readonly HashSet<string> _reportedErrors = new();

    private void ReportError(GameSystem system, string what, Exception ex)
    {
        string key = $"{system.GetType().FullName}.{what}:{ex.GetType().FullName}:{ex.Message}";
        if (_reportedErrors.Count < 1000 && _reportedErrors.Add(key))
            Log.Error($"[{Name}] {system.GetType().Name}.{what} threw: {ex}\n(the same error is not shown again)");
    }

    private static readonly Dictionary<(Type, string), IntPtr> s_profileNames = new();

    private static unsafe byte* ProfileName(GameSystem system, string what)
    {
        var key = (system.GetType(), what);
        if (!s_profileNames.TryGetValue(key, out var name))
        {
            using var text = new Utf8String($"{system.GetType().Name}.{what}");
            name = (IntPtr)Native.Api->ProfileName(text.Ptr);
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
                    var (rpcId, handler) = HandlerBinder.Bind(system, method, this is ServerContext);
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

    public readonly Physics Physics;

    public ServerContext(void* server, void* world) : base(world)
    {
        Net = new ServerNet(server);
        Physics = new Physics(server, server: true);
    }

    public override string Name => "server";
    protected override Type SystemBase => typeof(ServerSystem);

    protected override void Attach(GameSystem system)
    {
        ((ServerSystem)system).Net = Net;
        system.Physics = Physics;
    }
}

internal sealed unsafe class ClientContext : WorldContext
{
    public readonly ClientNet Net;
    public readonly Input Input;
    public readonly int Index;

    public readonly Physics Physics;

    public ClientContext(void* client, void* world, int index) : base(world)
    {
        Net = new ClientNet(client, World);
        Physics = new Physics(client, server: false);
        Input = new Input(client);
        Index = index;
    }

    public override string Name => $"client {Index}";
    protected override Type SystemBase => typeof(ClientSystem);

    protected override void Attach(GameSystem system)
    {
        var s = (ClientSystem)system;
        s.Net = Net;
        s.Input = Input;
        s.ClientIndex = Index;
        s.Physics = Physics;
    }
}

/// <summary>Turns a [Handler] method into a raw (bytes in) handler, using the generated Read().</summary>
internal static class HandlerBinder
{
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
