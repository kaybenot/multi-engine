using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>
/// Base for all gameplay code. Systems are created automatically (one instance per world)
/// for every non-abstract subclass found in Game.*.dll.
///
/// Keep game state in components, not in system fields: systems are re-created on hot reload,
/// and only component data survives.
/// </summary>
/// <remarks>
/// Derive from <see cref="ServerSystem"/> (authoritative game logic) or <see cref="ClientSystem"/>
/// (presentation, input). The engine sets <see cref="World"/>, <see cref="Physics"/>,
/// <see cref="Events"/> and Net after constructing the system, so use them from
/// <see cref="OnStart"/> on, never in a constructor (rule ME106). Systems run one after another on
/// one thread, ordered by <see cref="UpdateOrderAttribute"/>.
/// </remarks>
public abstract class GameSystem
{
    /// <summary>The entities and components of this system's world (the server's, or one client's).</summary>
    public World World { get; internal set; } = null!;
    /// <summary>Raycasts (both sides) and forces (server). Bodies come from Collider / RigidBody components.</summary>
    public Physics Physics { get; internal set; } = null!;
    /// <summary>
    /// Local events: <c>Events.Emit(new ItemPicked(...))</c>, <c>foreach (ref readonly var e in Events.Read&lt;ItemPicked&gt;())</c>,
    /// or a <c>[Handler] void OnItemPicked(in ItemPicked e)</c> method. See <see cref="EventBus"/>.
    /// </summary>
    public SystemEvents Events { get; internal set; } = null!;
    internal WorldContext Context { get; set; } = null!;

    /// <summary>Another system of the same world (one instance per type), e.g. to call a helper method on it.</summary>
    /// <typeparam name="T">The system's class.</typeparam>
    /// <exception cref="InvalidOperationException">No such system in this world.</exception>
    public T GetSystem<T>() where T : GameSystem => Context.GetSystem<T>();

    /// <summary>Once, when the world starts (server: before anyone connects).</summary>
    public virtual void OnStart() { }
    /// <summary>After a hot reload re-created this system (instead of OnStart).</summary>
    public virtual void OnReload() { }
    /// <summary>Server: every fixed tick. Client: every frame.</summary>
    public virtual void OnTick(float dt) { }
    /// <summary>When the world stops (end of play mode, server shutdown).</summary>
    public virtual void OnStop() { }
}

/// <summary>Gameplay that runs on the (authoritative) server.</summary>
/// <example>
/// <code>
/// public sealed class SpawnSystem : ServerSystem
/// {
///     public override void OnPlayerConnected(Player player)
///     {
///         var hero = World.Create();
///         World.Add(hero, new Transform { Position = new Vector3(0, 1, 0), Scale = Vector3.One });
///         World.Add&lt;Health&gt;(hero);
///         World.SetOwner(hero, player);
///         Net.SetViewer(player, hero);
///     }
/// }
/// </code>
/// </example>
public abstract class ServerSystem : GameSystem
{
    /// <summary>Sending messages to clients and choosing what each player sees.</summary>
    public ServerNet Net { get; internal set; } = null!;

    /// <summary>A player joined: typically create their character, <see cref="World.SetOwner"/> it and <see cref="ServerNet.SetViewer"/>.</summary>
    /// <param name="player">The new connection.</param>
    public virtual void OnPlayerConnected(Player player) { }
    /// <summary>A player left (or timed out). Their entities stay until you destroy them.</summary>
    /// <param name="player">The connection that ended.</param>
    public virtual void OnPlayerDisconnected(Player player) { }
}

/// <summary>Gameplay that runs on a client: presentation, input, UI.</summary>
public abstract class ClientSystem : GameSystem
{
    /// <summary>Sending messages to the server, ownership and smoothed positions.</summary>
    public ClientNet Net { get; internal set; } = null!;
    /// <summary>Keyboard / mouse of this client's player (all zero when it has no focus).</summary>
    public Input Input { get; internal set; } = null!;
    /// <summary>Which client of the play session this is (0, 1, ...). Handy for debugging.</summary>
    public int ClientIndex { get; internal set; }

    /// <summary>Connected to the server.</summary>
    /// <param name="self">This client, as the server knows it (also <see cref="ClientNet.Self"/>).</param>
    public virtual void OnConnected(Player self) { }
    /// <summary>The connection ended (kicked, server stopped, timeout).</summary>
    public virtual void OnDisconnected() { }
    /// <summary>An entity became visible to this client (created on the server, or came into range); its replicated components are already there.</summary>
    /// <param name="entity">The entity (same id as on the server).</param>
    public virtual void OnEntitySpawned(EntityId entity) { }
    /// <summary>Called before the entity disappears, so its components can still be read.</summary>
    public virtual void OnEntityDespawned(EntityId entity) { }
    /// <summary>A replicated component was added or updated. <paramref name="fieldMask"/> bit i = field i changed.</summary>
    public virtual void OnComponentChanged(EntityId entity, ComponentType type, ulong fieldMask) { }
    /// <summary>A replicated component was removed from an entity on the server.</summary>
    /// <param name="entity">The entity.</param>
    /// <param name="type">Which component: test with <c>type.Is&lt;Health&gt;()</c>.</param>
    public virtual void OnComponentRemoved(EntityId entity, ComponentType type) { }
}
