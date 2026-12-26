using System.Numerics;
using System.Runtime.InteropServices;
using MultiEngine.Interop;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>A running copy (instance) of a map on the server; ids repeat in no process.</summary>
/// <param name="Value">The id; 0 = none.</param>
public readonly record struct MapInstanceId(uint Value)
{
    /// <summary>No instance.</summary>
    public static MapInstanceId None => default;
    /// <summary>True for a real instance.</summary>
    public bool IsValid => Value != 0;
    /// <summary>"#3".</summary>
    public override string ToString() => "#" + Value;
}

/// <summary>A map instance of the server (<see cref="Maps.Instances"/>, <see cref="CurrentWorld.Instance"/>).</summary>
/// <param name="Map">The map's name (its .map file's name, e.g. "Dungeon_Crypt").</param>
/// <param name="Id">The instance.</param>
/// <param name="Players">Players in it right now.</param>
/// <param name="Locked">Takes no new players (<see cref="Maps.SetLocked"/>).</param>
/// <param name="Group">The party (PerParty maps) or player (Personal maps) it belongs to; 0 = nobody.</param>
public readonly record struct MapInstanceInfo(string Map, MapInstanceId Id, int Players = 0, bool Locked = false, ulong Group = 0)
{
    /// <summary>"Dungeon_Crypt#3": how logs and tools call it.</summary>
    public string Name => $"{Map}#{Id.Value}";
    /// <inheritdoc/>
    public override string ToString() => Name;
}

/// <summary>A place where players appear in a map (Project Settings &gt; Maps &gt; Spawn points).</summary>
/// <param name="Position">Where, in meters.</param>
/// <param name="Yaw">Facing, radians around +Y.</param>
public readonly record struct SpawnPoint(Vector3 Position, float Yaw);

/// <summary>Which instance of a map a player goes to (<see cref="Maps.Transfer"/>).</summary>
public readonly struct InstanceSelector
{
    internal readonly ulong Group;
    internal readonly MapInstanceId Instance;

    private InstanceSelector(ulong group, MapInstanceId instance)
    {
        Group = group;
        Instance = instance;
    }

    /// <summary>As the map's policy decides (Shared: the one; Channels: one that is not full; Personal: the player's own).</summary>
    public static InstanceSelector ByPolicy => default;
    /// <summary>The instance of a party (PerParty maps: everybody with the same party id goes to the same copy).</summary>
    /// <param name="partyId">Your game's id of the party (not 0).</param>
    public static InstanceSelector Party(ulong partyId) => new(partyId, default);
    /// <summary>This running instance (Manual maps, or to join a friend's channel).</summary>
    /// <param name="instance">An instance from <see cref="Maps.Instances"/>.</param>
    public static InstanceSelector Exactly(MapInstanceId instance) => new(0, instance);
}

/// <summary>
/// Maps and their instances on the server. A map is scenes plus how the server runs copies of it (Project
/// Settings &gt; Maps); players are in one map instance at a time, and move between them with
/// <see cref="Transfer"/>: the client loads the new map (a loading screen) and the player's entity goes along.
/// Works in server systems (any map instance) and global systems; on a client, <see cref="Current"/> says where
/// the client is.
/// </summary>
/// <example>
/// <code>
/// // a portal: everybody of the party into the same copy of the crypt, at its entrance
/// [Handler]
/// void OnEnterPortal(Player from, EnterPortal msg)
/// {
///     ulong party = Parties.Of(from);
///     Maps.Transfer(from, "Dungeon_Crypt", InstanceSelector.Party(party), spawnPoint: "Entrance");
/// }
///
/// [Handler]
/// void OnEntered(in PlayerEntered e) =&gt; Log.Info($"{e.Player} entered {Maps.Current}");
/// </code>
/// </example>
public static unsafe class Maps
{
    /// <summary>The map instance of the code running now (a server system's world, or where a client is). None in global systems.</summary>
    public static MapInstanceInfo Current => CurrentWorld.Instance;

    /// <summary>
    /// Moves a player to another map. The player's entity (the one they own and see from, <see cref="ServerNet.SetViewer"/>)
    /// goes along: game code of this map gets <see cref="PlayerLeft"/> while it still exists, the new map gets
    /// <see cref="PlayerEntered"/> with the entity (a new id there), placed at <paramref name="spawnPoint"/>.
    /// Until the client has loaded the map the player is in no instance.
    /// Called from a server system, the move happens after this instance's tick (instances tick side by side):
    /// until then the player is still here.
    /// </summary>
    /// <param name="player">Who.</param>
    /// <param name="map">The map's name (its .map file's name).</param>
    /// <param name="selector">Which instance; by default the map's policy decides.</param>
    /// <param name="spawnPoint">A spawn point of the map; empty: its first one (a map without spawn points: the entity keeps its position).</param>
    /// <returns>False when there is no such player or map, or no instance to go to (a Manual map without an open one;
    /// from a server system this is found out after the tick and logged).</returns>
    /// <exception cref="InvalidOperationException">Not on the server.</exception>
    public static bool Transfer(Player player, string map, InstanceSelector selector = default, string spawnPoint = "")
    {
        void* process = Process;
        using var name = new Utf8String(map ?? "");
        using var spawn = new Utf8String(spawnPoint ?? "");
        return Native.Api->MapsTransfer(process, player.Id, name.Ptr, selector.Group, selector.Instance.Value, spawn.Ptr) != 0;
    }

    /// <summary>
    /// Client: loads what a map needs before the player goes there (while they walk to the door), so that the change of map has
    /// little left to do. In a browser this downloads the map's files first. Of a streaming map only those files.
    /// </summary>
    /// <param name="map">The map's name.</param>
    /// <returns>Keeps the assets in memory: dispose it once the player is there, or turned around.</returns>
    /// <exception cref="InvalidOperationException">Not in a client's code.</exception>
    /// <example>
    /// <code>
    /// _crypt ??= await Maps.PreloadAsync("Dungeon_Crypt");
    /// </code>
    /// </example>
    public static Task<AssetPreload> PreloadAsync(string map)
    {
        if (WorldContext.Current is not ClientContext client)
            throw new InvalidOperationException("Maps.PreloadAsync loads what a player sees: call it in client systems");
        using var name = new Utf8String(map ?? "");
        return LoadingWork.WhenReady(new AssetPreload(Native.Api->PreloadMap((void*)client.NativeHost, name.Ptr)));
    }

    /// <summary>Every map instance of the server, with its player count.</summary>
    /// <exception cref="InvalidOperationException">Not on the server.</exception>
    public static MapInstanceInfo[] Instances
    {
        get
        {
            void* process = Process;
            uint count = Native.Api->MapsInstances(process, null, 0);
            var native = new NativeInstanceInfo[count];
            fixed (NativeInstanceInfo* p = native) count = Math.Min(count, Native.Api->MapsInstances(process, p, count));
            var list = new MapInstanceInfo[count];
            for (int i = 0; i < count; ++i)
            {
                ref var n = ref native[i];
                string mapName;
                fixed (byte* m = n.Map) mapName = Marshal.PtrToStringUTF8((IntPtr)m) ?? "";
                list[i] = new MapInstanceInfo(mapName, new MapInstanceId(n.Id), (int)n.Players, n.Locked != 0, n.Group);
            }
            return list;
        }
    }

    /// <summary>Starts a new instance of a map (Manual maps: an arena for a match). Send players there with <see cref="Transfer"/> and <see cref="InstanceSelector.Exactly"/>.</summary>
    /// <param name="map">The map's name.</param>
    /// <returns>The new instance, or <see cref="MapInstanceId.None"/> for an unknown map. Called from a server system, the
    /// instance starts after this instance's tick (a Transfer there in the same tick is fine).</returns>
    /// <exception cref="InvalidOperationException">Not on the server.</exception>
    public static MapInstanceId Open(string map)
    {
        using var name = new Utf8String(map ?? "");
        return new MapInstanceId(Native.Api->MapsOpen(Process, name.Ptr));
    }

    /// <summary>Closes a map instance; its players are disconnected (move them first). From a server system: after the tick.</summary>
    /// <param name="instance">Which.</param>
    /// <exception cref="InvalidOperationException">Not on the server.</exception>
    public static void Close(MapInstanceId instance) => Native.Api->MapsClose(Process, instance.Value);

    /// <summary>A locked instance takes no new players (its players stay): a match that started, a full raid. From a server system: after the tick.</summary>
    /// <param name="instance">Which.</param>
    /// <param name="locked">Locked or open again.</param>
    /// <exception cref="InvalidOperationException">Not on the server.</exception>
    public static void SetLocked(MapInstanceId instance, bool locked) => Native.Api->MapsSetLocked(Process, instance.Value, locked ? 1 : 0);

    /// <summary>A spawn point of a map (Project Settings &gt; Maps).</summary>
    /// <param name="name">The point's name; empty: the map's first one.</param>
    /// <param name="map">The map; null: the current one.</param>
    /// <returns>Null when the map has no such point.</returns>
    /// <exception cref="InvalidOperationException">Not on the server.</exception>
    public static SpawnPoint? GetSpawnPoint(string name = "", string? map = null)
    {
        void* process = Process;
        using var mapName = new Utf8String(map ?? Current.Map ?? "");
        using var pointName = new Utf8String(name ?? "");
        float* r = stackalloc float[4];
        if (Native.Api->MapsSpawnPoint(process, mapName.Ptr, pointName.Ptr, r) == 0) return null;
        return new SpawnPoint(new Vector3(r[0], r[1], r[2]), r[3]);
    }

    private static void* Process => WorldContext.Current switch
    {
        ServerContext s => s.Process,
        GlobalContext g => g.Process,
        _ => throw new InvalidOperationException("maps and their instances are run by the server: use this in server or global systems"),
    };
}

/// <summary>
/// Keeps a system to some maps: a server system is created only in instances of those maps, a client system
/// runs only while its client is in one of them. Patterns may use <c>*</c> (any text) and <c>?</c> (one character).
/// </summary>
/// <example>
/// <code>
/// [OnMaps("Dungeon_*")]
/// public sealed class TrapSystem : ServerSystem { ... }   // only in dungeons
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Class, Inherited = true)]
public sealed class OnMapsAttribute : Attribute
{
    /// <summary>The map name patterns.</summary>
    public string[] Patterns { get; }

    /// <summary>Keeps the system to maps whose name matches one of <paramref name="patterns"/>.</summary>
    /// <param name="patterns">Map names, with <c>*</c> and <c>?</c> wildcards.</param>
    public OnMapsAttribute(params string[] patterns) => Patterns = patterns ?? Array.Empty<string>();

    /// <summary>Whether <paramref name="map"/> matches one of the patterns.</summary>
    /// <param name="map">A map's name.</param>
    public bool Matches(string map) => Patterns.Any(p => Wildcard(p, map ?? ""));

    internal static bool Allows(Type systemType, string map)
    {
        var attribute = (OnMapsAttribute?)GetCustomAttribute(systemType, typeof(OnMapsAttribute), inherit: true);
        return attribute is null || attribute.Matches(map);
    }

    private static bool Wildcard(string pattern, string text)
    {
        int p = 0, t = 0, star = -1, mark = 0;
        while (t < text.Length)
        {
            if (p < pattern.Length && (pattern[p] == '?' || char.ToLowerInvariant(pattern[p]) == char.ToLowerInvariant(text[t])))
            {
                ++p;
                ++t;
            }
            else if (p < pattern.Length && pattern[p] == '*')
            {
                star = p++;
                mark = t;
            }
            else if (star >= 0)
            {
                p = star + 1;
                t = ++mark;
            }
            else
            {
                return false;
            }
        }
        while (p < pattern.Length && pattern[p] == '*') ++p;
        return p == pattern.Length;
    }
}

/// <summary>A player entered this map instance: joined the game here, or came from another map (<see cref="Maps.Transfer"/>).</summary>
/// <example>
/// <code>
/// [Handler]
/// void OnEntered(in PlayerEntered e)
/// {
///     if (e.Transferred) World.Get&lt;Health&gt;(e.Entity).Current = World.Get&lt;Health&gt;(e.Entity).Max;  // healed on arrival
/// }
/// </code>
/// </example>
[Event("MultiEngine.PlayerEntered")]
public partial struct PlayerEntered : IEvent
{
    /// <summary>Who.</summary>
    public Player Player;
    /// <summary>The player's entity (the viewer); for a new player the one game code created in OnPlayerConnected, if any.</summary>
    public EntityId Entity;
    /// <summary>Came from another map instance (false: joined the game).</summary>
    public bool Transferred;
}

/// <summary>
/// A player left this map instance: left the game, or went to another map. Events are handled later in the
/// tick, when a moving player's entity is already gone (it went along): to look at it before it leaves, override
/// <see cref="ServerSystem.OnPlayerLeaving"/>.
/// </summary>
[Event("MultiEngine.PlayerLeft")]
public partial struct PlayerLeft : IEvent
{
    /// <summary>Who.</summary>
    public Player Player;
    /// <summary>Left the game (false: went to another map instance).</summary>
    public bool Disconnected;
}

/// <summary>
/// The player sees this map now: the loading screen after they came into this instance is gone. It comes once for every
/// arrival, after <see cref="PlayerEntered"/>. A match that waits for everybody starts here.
/// </summary>
/// <remarks>The player's client says so, or the time limit of the project has passed (Player &gt; Loading screen &gt;
/// Loading timeout), so a cheater can lie about it: give nobody anything for loading slowly.</remarks>
/// <example>
/// <code>
/// [Handler]
/// void OnLoaded(in PlayerLoaded e)
/// {
///     if (++ready == Maps.Current.Players) StartMatch();
/// }
/// </code>
/// </example>
[Event("MultiEngine.PlayerLoaded")]
public partial struct PlayerLoaded : IEvent
{
    /// <summary>Who.</summary>
    public Player Player;
}

/// <summary>Client: the server moved this client to another map instance. Everything from the old one is gone, the new map's own entities (camera, decoration) are loaded.</summary>
[Event("MultiEngine.MapChanged")]
public partial struct MapChanged : IEvent
{
    /// <summary>The map's name.</summary>
    public FixedString64 Map;
    /// <summary>The instance.</summary>
    public uint Instance;
}
