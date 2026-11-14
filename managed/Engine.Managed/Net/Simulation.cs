using System.Numerics;
using MultiEngine.Interop;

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
