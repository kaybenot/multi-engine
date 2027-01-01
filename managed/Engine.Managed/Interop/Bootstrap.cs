using System.Collections.Concurrent;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using MultiEngine.Runtime;

namespace MultiEngine.Interop;

/// <summary>
/// Entry points called by the C++ engine (engine/src/scripting/ManagedModule.cpp).
/// Every export catches all exceptions: an exception crossing into native code would crash the process.
/// </summary>
public static unsafe class Bootstrap
{
    // read from several threads (map instances tick side by side); worlds come and go between ticks
    private static readonly ConcurrentDictionary<long, WorldContext> s_worlds = new();
    private static long s_nextHandle;
    private static string s_directory = "";
    private static GameAssemblySet? s_game;

    // Signature uses void* so this public entry point doesn't expose the internal interop structs.
    /// <summary>Engine internals: called once by the C++ host when the runtime starts. Not for game code.</summary>
    [UnmanagedCallersOnly]
    [System.ComponentModel.EditorBrowsable(System.ComponentModel.EditorBrowsableState.Never)]
    public static int Init(void* nativeApi, byte* gameDirectory, void* managedExports)
    {
        var api = (NativeApi*)nativeApi;
        var exports = (ManagedExports*)managedExports;
        try
        {
            if (api->StructSize != (uint)sizeof(NativeApi) || api->Version != NativeApi.CurrentVersion)
            {
                Console.Error.WriteLine("Engine.Managed: native API mismatch - rebuild the engine and the C# projects together");
                return 2;
            }
            Native.Api = api;
            // Called again when the editor opens another project: drop the previous game code.
            if (s_game is not null)
            {
                foreach (var context in Worlds())
                {
                    context.ClearSystems();
                    context.Shutdown();
                }
                s_worlds.Clear();
                ForgetGameTypes();
                s_game.Unload();
                s_game = null;
            }
            s_directory = Marshal.PtrToStringUTF8((IntPtr)gameDirectory) ?? "";
            Packages.Load(api->PackageAssemblies != null ? Marshal.PtrToStringUTF8((IntPtr)api->PackageAssemblies()) : null);
            s_game = GameAssemblySet.Load(s_directory);
            Packages.TypesLoaded(s_game.Types);

            exports->RegisterTypes = &RegisterTypes;
            exports->CreateServerWorld = &CreateServerWorld;
            exports->CreateClientWorld = &CreateClientWorld;
            exports->DestroyWorld = &DestroyWorld;
            exports->Start = &Start;
            exports->Tick = &Tick;
            exports->PlayerConnected = &PlayerConnected;
            exports->PlayerDisconnected = &PlayerDisconnected;
            exports->Rpc = &Rpc;
            exports->EntitySpawned = &EntitySpawned;
            exports->EntityDespawned = &EntityDespawned;
            exports->ComponentChanged = &ComponentChanged;
            exports->ComponentRemoved = &ComponentRemoved;
            exports->Reload = &Reload;
            exports->Configure = &Configure;
            exports->PackageRequest = &PackageRequest;
            exports->FreeString = &FreeString;
            exports->EditorCall = &EditorCall;
            exports->CreateGlobalWorld = &CreateGlobalWorld;
            exports->PlayerMoved = &PlayerMoved;
            exports->PauseRequested = &PauseRequested;
            exports->Idle = &Idle;
            exports->PerfSample = &PerfSample;

            Log.Info($"C# ready ({RuntimeInformation.FrameworkDescription}): " +
                     string.Join(", ", s_game.Assemblies.Select(a => a.GetName().Name)));
            return 0;
        }
        catch (Exception ex)
        {
            Fail("Init", ex);
            return 1;
        }
    }

    // Once per frame (perf::frame): the C# heap and garbage collections for the performance statistics.
    [UnmanagedCallersOnly]
    private static void PerfSample(double* values)
    {
        try
        {
            values[0] = GC.GetTotalMemory(false);
            values[1] = GC.CollectionCount(0);  // every collection counts generation 0 too
            values[2] = GC.GetTotalPauseDuration().TotalMilliseconds;
            Performance.RaiseSpikes();
        }
        catch (Exception ex)
        {
            Fail("PerfSample", ex);
        }
    }

    [UnmanagedCallersOnly]
    private static int RegisterTypes(void* components, void* rpcs)
    {
        try { return Registration.RegisterAll(s_game!.Types, components, rpcs) ? 1 : 0; }
        catch (Exception ex) { Fail("RegisterTypes", ex); return 0; }
    }

    /// <summary>What the engine tells C# about the process (role, project folder, settings, modules), as JSON. Again after every settings change.</summary>
    [UnmanagedCallersOnly]
    private static void Configure(byte* json)
    {
        try { EngineEnvironment.Apply(Marshal.PtrToStringUTF8((IntPtr)json) ?? "{}"); }
        catch (Exception ex) { Fail("Configure", ex); }
    }

    /// <summary>A request to a package's C# part (e.g. the editor's database browser): JSON in, JSON out (free it with FreeString). Any thread.</summary>
    [UnmanagedCallersOnly]
    private static byte* PackageRequest(byte* package, byte* json)
    {
        string answer;
        try { answer = Packages.Request(Marshal.PtrToStringUTF8((IntPtr)package) ?? "", Marshal.PtrToStringUTF8((IntPtr)json) ?? "{}"); }
        catch (Exception ex) { answer = "{\"ok\":false,\"error\":" + System.Text.Json.JsonSerializer.Serialize(ex.Message) + "}"; }
        return (byte*)Marshal.StringToCoTaskMemUTF8(answer);
    }

    [UnmanagedCallersOnly]
    private static void FreeString(byte* text) => Marshal.FreeCoTaskMem((IntPtr)text);

    /// <summary>The editor calls a C# editor extension (window, menu item, toolbar, inspector). Main thread.</summary>
    [UnmanagedCallersOnly]
    private static int EditorCall(int op, long a, long b, byte* text)
    {
        try { return Editor.EditorUi.Call(op, a, b, Marshal.PtrToStringUTF8((IntPtr)text) ?? ""); }
        catch (Exception ex) { Fail("EditorCall", ex); return 0; }
    }

    [UnmanagedCallersOnly]
    private static long CreateServerWorld(void* server, void* world)
    {
        try
        {
            var context = new ServerContext(server, world);
            using var scope = WorldContext.Enter(context);
            context.Build(s_game!.Types);
            return Add(context);
        }
        catch (Exception ex) { Fail("CreateServerWorld", ex); return 0; }
    }

    [UnmanagedCallersOnly]
    private static long CreateGlobalWorld(void* process, void* world)
    {
        try
        {
            var context = new GlobalContext(process, world);
            using var scope = WorldContext.Enter(context);
            context.Build(s_game!.Types);
            return Add(context);
        }
        catch (Exception ex) { Fail("CreateGlobalWorld", ex); return 0; }
    }

    [UnmanagedCallersOnly]
    private static void PlayerMoved(long handle, uint client, uint entity, int arrived)
    {
        try
        {
            var context = Get(handle);
            using var scope = WorldContext.Enter(context);
            var player = new Player(client);
            if (arrived != 0)
                context?.ForEach<ServerSystem>(nameof(ServerSystem.OnPlayerArrived), s => s.OnPlayerArrived(player, new EntityId(entity)));
            else
                context?.ForEach<ServerSystem>(nameof(ServerSystem.OnPlayerLeaving), s => s.OnPlayerLeaving(player));
        }
        catch (Exception ex) { Fail("PlayerMoved", ex); }
    }

    [UnmanagedCallersOnly]
    private static void Idle(long handle)
    {
        try
        {
            var context = Get(handle);
            if (context is null) return;
            using var scope = WorldContext.Enter(context);
            context.Update();  // a paused server: code waiting after an await, prefs autosave (no OnTick)
        }
        catch (Exception ex) { Fail("Idle", ex); }
    }

    [UnmanagedCallersOnly]
    private static int PauseRequested(long handle, uint client, int pause)
    {
        try
        {
            var context = Get(handle);
            if (context is null) return -1;
            using var scope = WorldContext.Enter(context);
            bool? verdict = null;
            var player = new Player(client);
            context.ForEach<GlobalSystem>(nameof(GlobalSystem.OnPauseRequested), s => verdict ??= s.OnPauseRequested(player, pause != 0));
            return verdict is null ? -1 : verdict.Value ? 1 : 0;
        }
        catch (Exception ex) { Fail("PauseRequested", ex); return -1; }
    }

    [UnmanagedCallersOnly]
    private static long CreateClientWorld(void* client, void* world, int index)
    {
        try
        {
            var context = new ClientContext(client, world, index);
            using var scope = WorldContext.Enter(context);
            context.Build(s_game!.Types);
            context.ForEach<ClientSystem>(nameof(GameSystem.OnStart), s => s.OnStart());
            return Add(context);
        }
        catch (Exception ex) { Fail("CreateClientWorld", ex); return 0; }
    }

    [UnmanagedCallersOnly]
    private static void DestroyWorld(long handle)
    {
        try
        {
            if (!s_worlds.TryRemove(handle, out var context)) return;
            using var scope = WorldContext.Enter(context);
            context.ForEach<GameSystem>(nameof(GameSystem.OnStop), s => s.OnStop());
            context.ClearSystems();
            context.Shutdown();  // after OnStop: what it saved is written
        }
        catch (Exception ex) { Fail("DestroyWorld", ex); }
    }

    [UnmanagedCallersOnly]
    private static int Start(long handle, double budgetMs)
    {
        try
        {
            var context = Get(handle);
            using var scope = WorldContext.Enter(context);
            return context is null || context.StartSystems(budgetMs) ? 1 : 0;
        }
        catch (Exception ex) { Fail("Start", ex); return 1; }
    }

    [UnmanagedCallersOnly]
    private static void Tick(long handle, float dt)
    {
        try
        {
            var context = Get(handle);
            if (context is null) return;
            using var scope = WorldContext.Enter(context);
            context.Update();  // code waiting after an await, prefs autosave
            if (context is ClientContext client)
            {
                client.Input.Update(dt);  // input actions: once, before every system
                client.CheckSession();    // SessionChanged
            }
            context.Validators?.Run();  // the game's [InputValidator]s: before anything reads this tick's inputs
            context.Prediction?.Run();  // predicted game code: the steps due (after the inputs were recorded)
            context.ForEach<GameSystem>(nameof(GameSystem.OnTick), s => s.OnTick(dt));
        }
        catch (Exception ex) { Fail("Tick", ex); }
    }

    [UnmanagedCallersOnly]
    private static void PlayerConnected(long handle, uint client)
    {
        try
        {
            var context = Get(handle);
            using var scope = WorldContext.Enter(context);
            var player = new Player(client);
            if (context is ServerContext)
                context.ForEach<ServerSystem>(nameof(ServerSystem.OnPlayerConnected), s => s.OnPlayerConnected(player));
            else if (context is GlobalContext)
                context.ForEach<GlobalSystem>(nameof(GlobalSystem.OnPlayerConnected), s => s.OnPlayerConnected(player));
            else
                context?.ForEach<ClientSystem>(nameof(ClientSystem.OnConnected), s => s.OnConnected(player));
        }
        catch (Exception ex) { Fail("PlayerConnected", ex); }
    }

    [UnmanagedCallersOnly]
    private static void PlayerDisconnected(long handle, uint client)
    {
        try
        {
            var context = Get(handle);
            using var scope = WorldContext.Enter(context);
            var player = new Player(client);
            if (context is ServerContext)
                context.ForEach<ServerSystem>(nameof(ServerSystem.OnPlayerDisconnected), s => s.OnPlayerDisconnected(player));
            else if (context is GlobalContext)
                context.ForEach<GlobalSystem>(nameof(GlobalSystem.OnPlayerDisconnected), s => s.OnPlayerDisconnected(player));
            else
                context?.ForEach<ClientSystem>(nameof(ClientSystem.OnDisconnected), s => s.OnDisconnected());
        }
        catch (Exception ex) { Fail("PlayerDisconnected", ex); }
    }

    [UnmanagedCallersOnly]
    private static void Rpc(long handle, uint from, uint rpcId, byte* data, int length)
    {
        try
        {
            var context = Get(handle);
            using var scope = WorldContext.Enter(context);
            context?.Dispatch(from, rpcId, new ReadOnlySpan<byte>(data, length));
        }
        catch (Exception ex) { Fail("Rpc", ex); }
    }

    [UnmanagedCallersOnly]
    private static void EntitySpawned(long handle, uint entity)
    {
        try
        {
            var context = Get(handle);
            using var scope = WorldContext.Enter(context);
            if (context is null) return;
            var systems = context.Listening<ClientSystem>(nameof(ClientSystem.OnEntitySpawned), static s => s.OnEntitySpawned);
            if (systems.Length > 0) Tell(context, systems, new EntityId(entity));
        }
        catch (Exception ex) { Fail("EntitySpawned", ex); }

        static void Tell(WorldContext context, GameSystem[] systems, EntityId entity) =>
            context.ForEachOf<ClientSystem>(systems, nameof(ClientSystem.OnEntitySpawned), s => s.OnEntitySpawned(entity));
    }

    [UnmanagedCallersOnly]
    private static void EntityDespawned(long handle, uint entity)
    {
        try
        {
            var context = Get(handle);
            using var scope = WorldContext.Enter(context);
            if (context is null) return;
            var systems = context.Listening<ClientSystem>(nameof(ClientSystem.OnEntityDespawned), static s => s.OnEntityDespawned);
            if (systems.Length > 0) Tell(context, systems, new EntityId(entity));
        }
        catch (Exception ex) { Fail("EntityDespawned", ex); }

        static void Tell(WorldContext context, GameSystem[] systems, EntityId entity) =>
            context.ForEachOf<ClientSystem>(systems, nameof(ClientSystem.OnEntityDespawned), s => s.OnEntityDespawned(entity));
    }

    [UnmanagedCallersOnly]
    private static void ComponentChanged(long handle, uint entity, ushort component, ulong mask)
    {
        try
        {
            var context = Get(handle);
            if (context is null) return;
            var systems = context.Listening<ClientSystem>(nameof(ClientSystem.OnComponentChanged), static s => s.OnComponentChanged);
            if (systems.Length == 0) return;
            using var scope = WorldContext.Enter(context);
            Tell(context, systems, new EntityId(entity), new ComponentType(component, context.World.Handle), mask);
        }
        catch (Exception ex) { Fail("ComponentChanged", ex); }

        // (apart: what the lambda holds is only made when somebody is told)
        static void Tell(WorldContext context, GameSystem[] systems, EntityId entity, ComponentType type, ulong mask) =>
            context.ForEachOf<ClientSystem>(systems, nameof(ClientSystem.OnComponentChanged), s => s.OnComponentChanged(entity, type, mask));
    }

    [UnmanagedCallersOnly]
    private static void ComponentRemoved(long handle, uint entity, ushort component)
    {
        try
        {
            var context = Get(handle);
            if (context is null) return;
            var systems = context.Listening<ClientSystem>(nameof(ClientSystem.OnComponentRemoved), static s => s.OnComponentRemoved);
            if (systems.Length == 0) return;
            using var scope = WorldContext.Enter(context);
            Tell(context, systems, new EntityId(entity), new ComponentType(component, context.World.Handle));
        }
        catch (Exception ex) { Fail("ComponentRemoved", ex); }

        // (apart: what the lambda holds is only made when somebody is told)
        static void Tell(WorldContext context, GameSystem[] systems, EntityId entity, ComponentType type) =>
            context.ForEachOf<ClientSystem>(systems, nameof(ClientSystem.OnComponentRemoved), s => s.OnComponentRemoved(entity, type));
    }

    /// <summary>
    /// Hot reload: load the freshly built Game.*.dll next to the running ones, and if component and
    /// message definitions are unchanged, swap them in and re-create all systems. World data
    /// (native memory) is untouched. Returns 1 on success.
    /// </summary>
    [UnmanagedCallersOnly]
    private static int Reload(int allowSchemaChange)
    {
        try
        {
            var oldCode = SwapGameCode(allowSchemaChange != 0);
            if (oldCode is null) return 0;
            // The old assemblies can only be collected once nothing references them any more.
            for (int i = 0; i < 10 && oldCode.IsAlive; i++)
            {
                GC.Collect();
                GC.WaitForPendingFinalizers();
            }
            Log.Info(oldCode.IsAlive
                ? "hot reload: done (old code is still referenced somewhere - a static field holding game objects?)"
                : "hot reload: done");
            return 1;
        }
        catch (Exception ex) { Fail("Reload", ex); return 0; }
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static WeakReference? SwapGameCode(bool allowSchemaChange)
    {
        var fresh = GameAssemblySet.Load(s_directory);
        bool schemaChanged = Registration.Fingerprint(fresh.Types) != Registration.Fingerprint(s_game!.Types);
        // With live worlds the component memory layout must not change under them.
        if (schemaChanged && (!allowSchemaChange || s_worlds.Count > 0))
        {
            Log.Error("hot reload: components or messages changed - stop play mode to apply them (code kept as it was)");
            fresh.Unload();
            return null;
        }

        foreach (var context in Worlds()) context.ClearSystems();
        ForgetGameTypes();
        var oldCode = s_game.Unload();
        s_game = fresh;

        Packages.TypesLoaded(fresh.Types);
        foreach (var context in Worlds())
        {
            using var scope = WorldContext.Enter(context);
            context.Build(fresh.Types, reloading: true);
            context.ForEach<GameSystem>(nameof(GameSystem.OnReload), s => s.OnReload());
        }
        return oldCode;
    }

    /// <summary>Caches that hold game types would keep the old game assemblies loaded.</summary>
    private static void ForgetGameTypes()
    {
        Packages.TypesUnloading();
        ComponentTypes.Reset();
        WorldContext.ClearNameCache();
        EngineJson.Reset();
    }

    private static long Add(WorldContext context)
    {
        long handle = Interlocked.Increment(ref s_nextHandle);
        s_worlds[handle] = context;
        return handle;
    }

    private static WorldContext? Get(long handle) => s_worlds.TryGetValue(handle, out var c) ? c : null;

    /// <summary>A live world (play mode server or client), for editor tools that run inside one.</summary>
    internal static WorldContext? FindWorld(Func<WorldContext, bool> match) => Worlds().FirstOrDefault(match);

    /// <summary>Every world, oldest first.</summary>
    private static IEnumerable<WorldContext> Worlds() => s_worlds.OrderBy(p => p.Key).Select(p => p.Value);

    private static void Fail(string where, Exception ex)
    {
        try { Log.Error($"C# {where}: {ex}"); }
        catch { /* never let anything escape into native code */ }
    }
}
