using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>
/// Base for all gameplay code. Systems are created automatically (one instance per world)
/// for every non-abstract subclass found in Game.*.dll.
///
/// Keep game state in components, not in system fields: systems are re-created on hot reload,
/// and only component data survives.
/// </summary>
public abstract class GameSystem
{
    public World World { get; internal set; } = null!;
    /// <summary>Raycasts (both sides) and forces (server). Bodies come from Collider / RigidBody components.</summary>
    public Physics Physics { get; internal set; } = null!;
    /// <summary>
    /// Local events: <c>Events.Emit(new ItemPicked(...))</c>, <c>foreach (ref readonly var e in Events.Read&lt;ItemPicked&gt;())</c>,
    /// or a <c>[Handler] void OnItemPicked(in ItemPicked e)</c> method. See <see cref="EventBus"/>.
    /// </summary>
    public SystemEvents Events { get; internal set; } = null!;
    internal WorldContext Context { get; set; } = null!;

    public T GetSystem<T>() where T : GameSystem => Context.GetSystem<T>();

    /// <summary>Once, when the world starts (server: before anyone connects).</summary>
    public virtual void OnStart() { }
    /// <summary>After a hot reload re-created this system (instead of OnStart).</summary>
    public virtual void OnReload() { }
    /// <summary>Server: every fixed tick. Client: every frame.</summary>
    public virtual void OnTick(float dt) { }
    public virtual void OnStop() { }
}

/// <summary>Gameplay that runs on the (authoritative) server.</summary>
public abstract class ServerSystem : GameSystem
{
    public ServerNet Net { get; internal set; } = null!;

    public virtual void OnPlayerConnected(Player player) { }
    public virtual void OnPlayerDisconnected(Player player) { }
}

/// <summary>Gameplay that runs on a client: presentation, input, UI.</summary>
public abstract class ClientSystem : GameSystem
{
    public ClientNet Net { get; internal set; } = null!;
    /// <summary>Keyboard / mouse of this client's player (all zero when it has no focus).</summary>
    public Input Input { get; internal set; } = null!;
    /// <summary>Which client of the play session this is (0, 1, ...). Handy for debugging.</summary>
    public int ClientIndex { get; internal set; }

    public virtual void OnConnected(Player self) { }
    public virtual void OnDisconnected() { }
    public virtual void OnEntitySpawned(EntityId entity) { }
    /// <summary>Called before the entity disappears, so its components can still be read.</summary>
    public virtual void OnEntityDespawned(EntityId entity) { }
    /// <summary>A replicated component was added or updated. <paramref name="fieldMask"/> bit i = field i changed.</summary>
    public virtual void OnComponentChanged(EntityId entity, ComponentType type, ulong fieldMask) { }
    public virtual void OnComponentRemoved(EntityId entity, ComponentType type) { }
}
