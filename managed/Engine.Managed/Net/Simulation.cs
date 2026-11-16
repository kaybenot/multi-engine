using System.Numerics;
using MultiEngine.Interop;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>How much of the server's attention a place gets (<see cref="Simulation"/>).</summary>
public enum SimulationLod
{
    /// <summary>A player sees it: simulate fully, every tick.</summary>
    Near = 0,
    /// <summary>Awake, but no player sees it: simulate less often (<see cref="Simulation.ShouldTick"/>).</summary>
    Far = 1,
    /// <summary>No player anywhere near: do not simulate. <see cref="CellWoke"/> tells when it wakes up.</summary>
    Asleep = 2,
}

/// <summary>
/// Sleeping parts of the world. The server divides the world into cells (Project Settings &gt; Network
/// &gt; Simulation cell size): a cell is awake while a player is near, and falls asleep a few seconds
/// after the last one left. NPC characters in sleeping cells stand still by themselves; your systems
/// skip work there with <see cref="ShouldTick"/>, and catch up in a <see cref="CellWoke"/> handler.
/// Keep timers as timestamps (<c>readyAt = Net.Tick + n</c>) instead of counting them down every
/// tick: they then need no catching up at all. On clients everything is <see cref="SimulationLod.Near"/>.
/// </summary>
/// <example>
/// <code>
/// public override void OnTick(float dt)
/// {
///     foreach (var npc in World.Query&lt;Wanderer&gt;())
///     {
///         if (!Simulation.ShouldTick(npc)) continue;   // asleep, or far and not its turn
///         Think(npc);
///     }
/// }
///
/// [Handler]
/// void OnWoke(in CellWoke e) =&gt; RespawnLootIn(e.Center, e.SleptSeconds);
/// </code>
/// </example>
public static unsafe class Simulation
{
    /// <summary>
    /// The whole server stands still: no ticks of map instances or global game code (systems, physics,
    /// animations), <see cref="ServerNet.Tick"/> does not advance. Handlers of messages still run and what
    /// they send goes out, so a paused game can be resumed. Clients keep drawing and running their code (menus);
    /// their interpolation and the prediction of their character stop too (<see cref="ClientNet.ServerPaused"/>).
    /// </summary>
    /// <remarks>
    /// Set it on the server (server or global systems): a change made while map instances tick takes effect after
    /// the tick. Clients ask with <see cref="Session.RequestPause"/>; on a client this property tells whether the
    /// server is paused and cannot be set.
    /// </remarks>
    /// <exception cref="InvalidOperationException">Set on a client.</exception>
    /// <example>
    /// <code>
    /// [Handler]
    /// void OnAdminPause(Player from, AdminPause msg)
    /// {
    ///     if (IsAdmin(from)) Simulation.Paused = msg.Paused;
    /// }
    /// </code>
    /// </example>
    public static bool Paused
    {
        get => WorldContext.Current is ClientContext client
            ? Native.Api->ClientServerPaused((void*)client.NativeHost) != 0
            : Native.Api->ProcessPaused(Process()) != 0;
        set => Native.Api->ProcessSetPaused(Process(), value ? 1 : 0);
    }

    /// <summary>
    /// How fast the server's simulation runs: 1 = real time, 0.5 = slow motion, 2 = twice as fast (0 to 100).
    /// It scales the dt of server and global systems, of package systems (animation) and of physics; the tick
    /// rate stays, so clients interpolate as usual, and players' own characters keep their normal speed (their
    /// movement is predicted on the client). Set on the server; a client reads the server's value.
    /// </summary>
    /// <exception cref="InvalidOperationException">Set on a client.</exception>
    /// <example>
    /// <code>
    /// Simulation.TimeScale = 0.25f;   // bullet time for everything but the players
    /// </code>
    /// </example>
    public static float TimeScale
    {
        get => WorldContext.Current is ClientContext client
            ? Native.Api->ClientServerTimeScale((void*)client.NativeHost)
            : Native.Api->ProcessTimeScale(Process());
        set => Native.Api->ProcessSetTimeScale(Process(), value);
    }

    private static void* Process() => WorldContext.Current switch
    {
        ServerContext s => s.Process,
        GlobalContext g => g.Process,
        ClientContext => throw new InvalidOperationException("only the server pauses or scales the simulation: a client asks with Session.RequestPause"),
        _ => throw new InvalidOperationException("no world is running here: use this from systems (OnStart, OnTick, handlers)"),
    };

    /// <summary>The level of detail at a position.</summary>
    /// <param name="position">A world position.</param>
    public static SimulationLod LodAt(Vector3 position) => Query(position, out _);

    /// <summary>The level of detail where the entity is (<see cref="SimulationLod.Near"/> without a Transform).</summary>
    /// <param name="entity">An entity of the current world.</param>
    public static SimulationLod Lod(EntityId entity)
    {
        ref var t = ref CurrentWorld.World.TryGetRef<Transform>(entity);
        return System.Runtime.CompilerServices.Unsafe.IsNullRef(ref t) ? SimulationLod.Near : Query(t.Position, out _);
    }

    /// <summary>False where the entity's cell sleeps.</summary>
    /// <param name="entity">An entity of the current world.</param>
    public static bool IsAwake(EntityId entity) => Lod(entity) != SimulationLod.Asleep;

    /// <summary>
    /// Whether to update the entity this tick: always where a player sees it, every few ticks where
    /// none does (Project Settings &gt; Network &gt; Far tick interval, spread over entities so the work
    /// does not come in bursts), never where its cell sleeps.
    /// </summary>
    /// <param name="entity">An entity of the current world.</param>
    public static bool ShouldTick(EntityId entity)
    {
        ref var t = ref CurrentWorld.World.TryGetRef<Transform>(entity);
        if (System.Runtime.CompilerServices.Unsafe.IsNullRef(ref t)) return true;
        var lod = Query(t.Position, out uint interval);
        if (lod == SimulationLod.Near) return true;
        if (lod == SimulationLod.Asleep) return false;
        uint tick = Native.Api->ServerTick((void*)CurrentWorld.NativeHost);
        return (tick + entity.Value) % Math.Max(interval, 1u) == 0;
    }

    /// <summary>Server: how many simulation cells of this map instance are awake now (a debug overlay; 0 on clients).</summary>
    public static int AwakeCells => CurrentWorld.IsServer ? (int)Native.Api->ServerAwakeCells((void*)CurrentWorld.NativeHost) : 0;

    /// <summary>Server: how long this map instance's tick takes, in milliseconds, smoothed over about a second (0 on clients).</summary>
    public static float TickMs => CurrentWorld.IsServer ? Native.Api->ServerTickMs((void*)CurrentWorld.NativeHost) : 0f;

    private static SimulationLod Query(Vector3 position, out uint farTickInterval)
    {
        farTickInterval = 1;
        if (!CurrentWorld.IsServer) return SimulationLod.Near;
        float* p = stackalloc float[3] { position.X, position.Y, position.Z };
        uint interval = 1;
        int lod = Native.Api->ServerSimulationLod((void*)CurrentWorld.NativeHost, p, &interval);
        farTickInterval = interval;
        return (SimulationLod)lod;
    }
}

/// <summary>
/// A sleeping cell of the server's world woke up: a player came near (<see cref="Simulation"/>).
/// Catch up there what should have happened meanwhile (respawns, growth, production).
/// </summary>
[Event("MultiEngine.CellWoke")]
public partial struct CellWoke : IEvent
{
    /// <summary>The cell's X index (position.X / cell size, rounded down).</summary>
    public int CellX;
    /// <summary>The cell's Z index.</summary>
    public int CellZ;
    /// <summary>The cell's center (Y = 0).</summary>
    public Vector3 Center;
    /// <summary>How long it slept (since the server started, if it never was awake).</summary>
    public float SleptSeconds;
}
