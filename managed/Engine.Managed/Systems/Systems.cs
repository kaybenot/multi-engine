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
/// (presentation, input). The engine sets <see cref="World"/>,
/// <see cref="Events"/>, <see cref="Prefs"/> and Net after constructing the system, so use them (and the
/// static APIs of packages such as <c>Physics</c> and <c>Db</c>, which act on the current world) from
/// <see cref="OnStart"/> on, never in a constructor (rule ME106). Systems run one after another on
/// one thread, ordered by <see cref="UpdateOrderAttribute"/>.
/// <para>Systems may use <c>async</c> / <c>await</c> (e.g. to load from the database: <c>await Db.LoadAsync&lt;T&gt;(key)</c>): the code after
/// an <c>await</c> continues on the world's thread at the start of the next tick (server) or frame (client),
/// so it can use the world as usual. It does not continue if the world stops or the code is hot reloaded meanwhile.</para>
/// </remarks>
public abstract class GameSystem
{
    /// <summary>The entities and components of this system's world (the server's, or one client's).</summary>
    public World World { get; internal set; } = null!;
    /// <summary>
    /// Local events: <c>Events.Emit(new ItemPicked(...))</c>, <c>foreach (ref readonly var e in Events.Read&lt;ItemPicked&gt;())</c>,
    /// or a <c>[Handler] void OnItemPicked(in ItemPicked e)</c> method. See <see cref="EventBus"/>.
    /// </summary>
    public SystemEvents Events { get; internal set; } = null!;
    /// <summary>
    /// Local settings of this world that survive restarts (volume, key bindings, last server):
    /// <c>Prefs.Get("volume", 0.8f)</c>, <c>Prefs.Set("volume", 0.5f)</c>, <c>Prefs.Section&lt;GraphicsSettings&gt;()</c>.
    /// On a client they are the player's settings; see <see cref="MultiEngine.Prefs"/> for where they are stored.
    /// </summary>
    public Prefs Prefs => Context.Prefs;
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

/// <summary>
/// Gameplay that runs on the (authoritative) server: one instance of every server system per map instance
/// (each map instance is a world of its own). <see cref="OnMapsAttribute"/> keeps a system to some maps.
/// </summary>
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
    /// <summary>A player came from another map (<see cref="Maps.Transfer"/>) with their entity, already in this world (instead of <see cref="OnPlayerConnected"/>).</summary>
    /// <param name="player">Who.</param>
    /// <param name="entity">Their entity here (a new id), or EntityId.None if they had none.</param>
    public virtual void OnPlayerArrived(Player player, EntityId entity) { }
    /// <summary>A player is going to another map: their entity still exists (save what should not travel); it goes along right after.</summary>
    /// <param name="player">Who.</param>
    public virtual void OnPlayerLeaving(Player player) { }
}

/// <summary>
/// Game code of the whole server process rather than of one map: chat, parties, matchmaking, moving
/// players between maps (<see cref="Maps.Transfer"/>). One instance per server, whatever the number of map
/// instances. It hears about every player (<see cref="OnPlayerConnected"/> when they join the game, before they
/// are in a map) and every message a client sends (<c>[Handler]</c> methods; the player's map instance gets the
/// message too).
/// </summary>
/// <remarks>
/// Its <see cref="GameSystem.World"/> belongs to the process and is never replicated: keep state shared by
/// global systems there (party lists, queues). Entities of maps are not in it.
/// </remarks>
/// <example>
/// <code>
/// public sealed class ChatSystem : GlobalSystem
/// {
///     [Handler]
///     void OnSay(Player from, SayRequest msg)
///     {
///         foreach (var player in Net.Players) Net.Send(player, new ChatLine(from, msg.Text));  // every map
///     }
/// }
/// </code>
/// </example>
public abstract class GlobalSystem : GameSystem
{
    /// <summary>Messages to players wherever they are, and the list of players.</summary>
    public GlobalNet Net { get; internal set; } = null!;

    /// <summary>A player joined the game (before they enter their first map).</summary>
    /// <param name="player">The new connection.</param>
    public virtual void OnPlayerConnected(Player player) { }
    /// <summary>A player left the game.</summary>
    /// <param name="player">The connection that ended.</param>
    public virtual void OnPlayerDisconnected(Player player) { }

    /// <summary>
    /// A player asks to pause or resume the server (<see cref="Session.RequestPause"/>). Return true to do it,
    /// false to refuse, null to leave it to the next global system and finally to the engine's rule: yes for
    /// the host of a local game (<see cref="GlobalNet.IsHost"/>), no for friends in it and on a dedicated server.
    /// Runs even while the server is paused.
    /// </summary>
    /// <param name="player">Who asks.</param>
    /// <param name="pause">True: pause; false: resume.</param>
    /// <returns>Yes, no, or no opinion (null).</returns>
    /// <example>
    /// <code>
    /// public override bool? OnPauseRequested(Player player, bool pause) =&gt;
    ///     Net.IsLocal || Net.Players.Length == 1;   // friends may pause too; on a server whoever plays alone
    /// </code>
    /// </example>
    public virtual bool? OnPauseRequested(Player player, bool pause) => null;
}

/// <summary>Gameplay that runs on a client: presentation, input, UI.</summary>
public abstract class ClientSystem : GameSystem
{
    /// <summary>Sending messages to the server, ownership and smoothed positions.</summary>
    public ClientNet Net { get; internal set; } = null!;
    /// <summary>
    /// Input of this client's player: <c>Input.Action("Jump").Triggered</c>, <c>Input.Action("Move").Vector</c>
    /// (actions are set up in Project Settings > Input), and the devices themselves. All zero without focus.
    /// </summary>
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
    /// <summary>A replicated component was added or updated. <paramref name="fieldMask"/> bit i = field i changed.
    /// Comes very often in a busy world: systems without this method cost nothing, one that has it should return early for types it does not want.</summary>
    public virtual void OnComponentChanged(EntityId entity, ComponentType type, ulong fieldMask) { }
    /// <summary>A replicated component was removed from an entity on the server.</summary>
    /// <param name="entity">The entity.</param>
    /// <param name="type">Which component: test with <c>type.Is&lt;Health&gt;()</c>.</param>
    public virtual void OnComponentRemoved(EntityId entity, ComponentType type) { }
}
