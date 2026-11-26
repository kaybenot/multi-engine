using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>
/// The world whose game code is running right now (the server's, or one client's): what static
/// APIs of packages use to know where they are, e.g. <c>Physics.Raycast</c> or <c>Db.Save</c>.
/// Set while the engine calls into systems (OnStart, OnTick, handlers, code after an await, ...).
/// </summary>
/// <example>
/// A package's static API with state per world:
/// <code>
/// public static class Inventory
/// {
///     public static void Give(EntityId player, string item) =&gt; CurrentWorld.Service&lt;InventoryState&gt;().Give(player, item);
/// }
/// </code>
/// </example>
public static unsafe class CurrentWorld
{
    private static WorldContext Context =>
        WorldContext.Current ?? throw new InvalidOperationException(
            "no world is running here: use this from systems (OnStart, OnTick, handlers), not from constructors or other threads");

    /// <summary>True while game code of a world runs on this thread.</summary>
    public static bool Exists => WorldContext.Current is not null;
    /// <summary>Server-side code: a map instance's world or global game code (false: a client's).</summary>
    public static bool IsServer => Context is ServerContext or GlobalContext;
    /// <summary>Global game code of the server process (<see cref="GlobalSystem"/>): no map instance.</summary>
    public static bool IsGlobal => Context is GlobalContext;
    /// <summary>
    /// The map instance this world is (server), or the client is in (client; the server moves it, see <see cref="MapChanged"/>).
    /// Empty (<c>Map == ""</c>) in global code and on a client before it entered a map.
    /// </summary>
    public static MapInstanceInfo Instance => Context switch
    {
        ServerContext s => new MapInstanceInfo(s.Map, new MapInstanceId(s.InstanceId)),
        ClientContext c => new MapInstanceInfo(c.Map, new MapInstanceId(c.InstanceId)),
        _ => new MapInstanceInfo("", MapInstanceId.None),
    };
    /// <summary>The entities and components of the current world.</summary>
    public static World World => Context.World;
    /// <summary>The map instance ("Dungeon#2"), "global" or "client 0", "client 1", ... (for log messages).</summary>
    public static string Name => Context.Name;
    /// <summary>Every type of the game's code this world runs (Game.*.dll and the packages' C#), as loaded now (after a
    /// hot reload: the new ones). For packages that find the game's methods by attribute (resolvers, rules).</summary>
    public static IReadOnlyList<Type> GameTypes => Context.Types;
    /// <summary>The native host of the world for packages' C++ code: <c>me::MapInstance*</c> on the server (one running copy of a map), <c>me::ClientHost*</c> on a client, 0 in global code.</summary>
    public static nint NativeHost => Context.NativeHost;

    /// <summary>
    /// A per-world object of a package (created on first use, one per world). When the world stops,
    /// it is disposed if it implements <see cref="IDisposable"/>.
    /// </summary>
    /// <typeparam name="T">A class with a parameterless constructor (may be internal).</typeparam>
    /// <returns>The current world's instance.</returns>
    public static T Service<T>() where T : class => Context.Service<T>();
}
