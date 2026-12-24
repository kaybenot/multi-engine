using System.Numerics;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>
/// The entity can be in high-fidelity groups: entities that interact or are about to (players in a fight, an enemy
/// and its targets, projectiles simulated on the server). Two such entities closer than the sum of their reaches plus
/// a margin are in one group: recorded into the history (<see cref="History"/>), sent first, and shown by every client
/// with one delay (<see cref="NetView"/>). Entities without it never are, and cost nothing. Server only, never sent.
/// Registered by package me.netcode.
/// </summary>
/// <example><code>World.Add(hero, new NetFidelity { Reach = 3f });   // a sword and a lunge</code></example>
[Component("MultiEngine.NetFidelity")]
public partial struct NetFidelity : IComponent
{
    /// <summary>How far the entity interacts (meters).</summary>
    public float Reach;
}

/// <summary>
/// The shape of an entity in the history: a capsule standing on its position, for <see cref="History.Overlap"/> and
/// <see cref="History.Sweep"/> in the past (simple shapes, no physics). Server only. Registered by package me.netcode.
/// </summary>
[Component("MultiEngine.HistoryShape")]
public partial struct HistoryShape : IComponent
{
    /// <summary>Radius (meters).</summary>
    public float Radius;
    /// <summary>Total height (meters; a sphere when at most twice the radius).</summary>
    public float Height;
    /// <summary>From the entity's position to the capsule's bottom.</summary>
    public Vector3 Offset;
}

/// <summary>How a client shows a high-fidelity group (the server decides).</summary>
public enum ViewTier
{
    /// <summary>Not a group the client sees.</summary>
    None = 0,
    /// <summary>The client may interact with the group soon: the smallest delay that is still smooth.</summary>
    Engaged = 1,
    /// <summary>The client only watches: a bigger delay, so results of interactions arrive before their contacts show.</summary>
    Observing = 2,
}

/// <summary>The time axis of the history: what others saw of an entity, or what its owner saw of it.</summary>
public enum HistoryAxis
{
    /// <summary>The server's time: what everyone else saw of the entity.</summary>
    Server = 0,
    /// <summary>The owner's time: what the player saw of its own entity (its commands up to that time).</summary>
    Owner = 1,
}

/// <summary>An entity's state at a moment in the past (<see cref="History.TryGetState"/>).</summary>
[StructLayout(LayoutKind.Sequential, Size = 56)]
public struct HistoryState
{
    /// <summary>The network time asked for.</summary>
    public long Time;
    /// <summary>Position.</summary>
    public WorldPosition Position;
    /// <summary>Rotation.</summary>
    public Quaternion Rotation;
    /// <summary>Game flags recorded with it.</summary>
    public uint Flags;
    /// <summary>1: a recorded sample (not interpolated between two).</summary>
    public int Exact;
}

/// <summary>What a lag-compensated shot hit (<see cref="History.Raycast"/>).</summary>
[StructLayout(LayoutKind.Sequential, Size = 48)]
public struct PastHit
{
    private uint _entity;
    /// <summary>Where the shot hit.</summary>
    public WorldPosition Point;
    /// <summary>How far from the origin.</summary>
    public float Distance;
    private int _world;
    /// <summary>The network time the hit entity was rewound to (a wall: the shot's time).</summary>
    public long Time;

    /// <summary>The entity hit: one with history (its capsule as the shooter saw it), or the body of the wall.</summary>
    public EntityId Entity => new EntityId(_entity);
    /// <summary>The shot stopped at the physics world (a wall), not at an entity's past capsule.</summary>
    public bool World => _world != 0;
}

/// <summary>
/// High-fidelity groups (server): which entities are grouped, and keeping two of them together for a while
/// (a target lock, an interaction being judged).
/// </summary>
public static unsafe class NetGroups
{
    [DllImport("me.netcode", EntryPoint = "meNetGroupOf")]
    private static extern uint NativeGroupOf(nint host, int isServer, uint entity);
    [DllImport("me.netcode", EntryPoint = "meNetGroupMembers")]
    private static extern uint NativeMembers(nint host, int isServer, uint group, uint* outEntities, uint max);
    [DllImport("me.netcode", EntryPoint = "meNetGroupHint")]
    private static extern void NativeHint(nint host, uint a, uint b, float seconds);

    /// <summary>The group of an entity (0: none). On a client: the groups as this client shows them.</summary>
    /// <param name="entity">The entity.</param>
    public static uint GroupOf(EntityId entity) => CurrentWorld.NativeHost == 0 ? 0 : NativeGroupOf(CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, entity.Value);

    /// <summary>The members of a group.</summary>
    /// <param name="group">The group (<see cref="GroupOf"/>).</param>
    public static EntityId[] Members(uint group)
    {
        if (CurrentWorld.NativeHost == 0 || group == 0) return Array.Empty<EntityId>();
        uint* buffer = stackalloc uint[64];
        uint n = NativeMembers(CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, group, buffer, 64);
        var result = new EntityId[n];
        if (n > 64)
        {
            var big = new uint[n];
            fixed (uint* b = big) NativeMembers(CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, group, b, n);
            for (int i = 0; i < n; i++) result[i] = new EntityId(big[i]);
        }
        else
            for (int i = 0; i < n; i++) result[i] = new EntityId(buffer[i]);
        return result;
    }

    /// <summary>Server: keeps <paramref name="a"/> and <paramref name="b"/> in one group for <paramref name="seconds"/>
    /// (a target lock: they will interact soon, whatever the distance).</summary>
    /// <param name="a">An entity.</param>
    /// <param name="b">Another one.</param>
    /// <param name="seconds">How long.</param>
    public static void Hint(EntityId a, EntityId b, float seconds = 2f)
    {
        if (!CurrentWorld.IsServer) throw new InvalidOperationException("NetGroups.Hint is for the server");
        NativeHint(CurrentWorld.NativeHost, a.Value, b.Value, seconds);
    }
}

/// <summary>
/// How players see high-fidelity groups: every member of a group with one delay behind the network time
/// (<c>view time = NetTime.Now - delay</c>), per tier (<see cref="ViewTier"/>). On the server: what a player saw
/// (the delay it reported, clamped to what its tier allows) — what judging an interaction "as the player saw it" uses.
/// </summary>
public static unsafe class NetView
{
    [DllImport("me.netcode", EntryPoint = "meNetViewTier")]
    private static extern int NativeTier(nint host, int isServer, uint client, uint group);
    [DllImport("me.netcode", EntryPoint = "meNetViewOffset")]
    private static extern long NativeOffset(nint host, int isServer, uint client, uint group, long time);
    [DllImport("me.netcode", EntryPoint = "meNetJudgeTime")]
    private static extern long NativeJudgeTime(nint host, uint client, uint group, long moment);
    [DllImport("me.netcode", EntryPoint = "meNetViewTimeOf")]
    private static extern long NativeViewTimeOf(nint host, uint entity);

    /// <summary>Server: the tier a player sees a group with. Client: this client's tier of it (player ignored).</summary>
    /// <param name="player">The player (server).</param>
    /// <param name="group">The group.</param>
    public static ViewTier Tier(Player player, uint group) =>
        CurrentWorld.NativeHost == 0 ? ViewTier.None : (ViewTier)NativeTier(CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, player.Id, group);

    /// <summary>Server: the delay the player showed the group with at its network time <paramref name="time"/>. Client:
    /// this client's delay of the group now.</summary>
    /// <param name="player">The player (server).</param>
    /// <param name="group">The group.</param>
    /// <param name="time">The player's network time (server).</param>
    public static long Delay(Player player, uint group, long time) =>
        CurrentWorld.NativeHost == 0 ? 0 : NativeOffset(CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, player.Id, group, time);

    /// <summary>Server: what the player showed of the group at its network time <paramref name="time"/>: the group's time
    /// on its screen then (<c>time - delay</c>).</summary>
    /// <param name="player">The player.</param>
    /// <param name="group">The group.</param>
    /// <param name="time">The player's network time.</param>
    public static long ViewTimeOf(Player player, uint group, long time) => time - Delay(player, group, time);

    /// <summary>Server: when the player saw a moment of the group (the first moment of its clock at which the group's
    /// time on its screen reached <paramref name="moment"/>).</summary>
    /// <param name="player">The player.</param>
    /// <param name="group">The group.</param>
    /// <param name="moment">A network time of the group.</param>
    public static long JudgeTime(Player player, uint group, long moment) =>
        CurrentWorld.NativeHost == 0 ? moment : NativeJudgeTime(CurrentWorld.NativeHost, player.Id, group, moment);

    /// <summary>Client: the time this client shows an entity at (its own: now; members of a group: now minus the group's
    /// delay; others: the interpolation time).</summary>
    /// <param name="entity">The entity.</param>
    public static long ViewTimeOf(EntityId entity) =>
        CurrentWorld.NativeHost == 0 || CurrentWorld.IsServer ? NetTime.Now : NativeViewTimeOf(CurrentWorld.NativeHost, entity.Value);
}

/// <summary>
/// The history of entities in high-fidelity groups and of every entity with a <see cref="HistoryShape"/> (server): where
/// they were at a moment in the past, on the server's axis (what others saw) or the owner's (what the player saw of its
/// own entity), and simple shapes in the past. About a second is kept (Project Settings &gt; Network); recording starts
/// when an entity enters a group (or gets a HistoryShape) and stops a while after it left.
/// <see cref="Raycast"/> is lag compensation for hitscan weapons.
/// </summary>
/// <example>
/// <code>
/// // where was the target when the attacker saw it swing?
/// if (History.TryGetState(target, viewTime, HistoryAxis.Server, out var s)) Log.Info($"{s.Position}");
/// </code>
/// </example>
public static unsafe class History
{
    [DllImport("me.netcode", EntryPoint = "meNetHistoryState")]
    private static extern int NativeState(nint host, uint entity, long time, int axis, HistoryState* state);
    [DllImport("me.netcode", EntryPoint = "meNetHistoryOverlap")]
    private static extern uint NativeOverlap(nint host, float* a, float* b, float radius, long time, int axis, uint ignore, uint* outEntities, uint max);
    [DllImport("me.netcode", EntryPoint = "meNetHistorySweep")]
    private static extern int NativeSweep(nint host, float* from, float* to, float radius, long time, int axis, uint ignore, uint* entity, float* t);
    [DllImport("me.netcode", EntryPoint = "meNetHistoryRaycast")]
    private static extern int NativeRaycast(nint host, uint shooter, long shotTime, long viewTime, float* origin, float* direction, float maxDistance,
                                            float radius, uint ignore, uint worldLayers, PastHit* hit);
    [DllImport("me.netcode", EntryPoint = "meNetHistoryEvent")]
    private static extern void NativeEvent(nint host, uint entity, long time, uint kind, ulong data);

    private static nint Host => CurrentWorld.IsServer && !CurrentWorld.IsGlobal ? CurrentWorld.NativeHost
        : throw new InvalidOperationException("the history is on the server, in a map instance");

    /// <summary>The entity's state at <paramref name="time"/> (interpolated between recorded ticks).</summary>
    /// <param name="entity">The entity.</param>
    /// <param name="time">Network time.</param>
    /// <param name="axis">Whose view.</param>
    /// <param name="state">The state.</param>
    /// <returns>False: the entity has no history (not in a group lately).</returns>
    public static bool TryGetState(EntityId entity, long time, HistoryAxis axis, out HistoryState state)
    {
        state = default;
        fixed (HistoryState* s = &state) return NativeState(Host, entity.Value, time, (int)axis, s) != 0;
    }

    /// <summary>The entities whose history shape touched a capsule (a == b: a sphere) at <paramref name="time"/>.</summary>
    /// <param name="a">One end.</param>
    /// <param name="b">The other end.</param>
    /// <param name="radius">Radius.</param>
    /// <param name="time">Network time.</param>
    /// <param name="axis">Whose view.</param>
    /// <param name="ignore">An entity to leave out (the one asking).</param>
    /// <param name="output">Where to write them (sorted by id).</param>
    /// <returns>How many there are (may be more than fit).</returns>
    public static int Overlap(WorldPosition a, WorldPosition b, float radius, long time, HistoryAxis axis, EntityId ignore, Span<EntityId> output)
    {
        uint* buffer = stackalloc uint[64];
        uint n = NativeOverlap(Host, (float*)&a, (float*)&b, radius, time, (int)axis, ignore.Value, buffer, 64);
        for (int i = 0; i < Math.Min((int)n, Math.Min(64, output.Length)); i++) output[i] = new EntityId(buffer[i]);
        return (int)n;
    }

    /// <summary>The first entity a moving sphere touched at <paramref name="time"/>.</summary>
    /// <param name="from">Start.</param>
    /// <param name="to">End.</param>
    /// <param name="radius">Radius.</param>
    /// <param name="time">Network time.</param>
    /// <param name="axis">Whose view.</param>
    /// <param name="ignore">An entity to leave out.</param>
    /// <param name="hit">The entity.</param>
    /// <param name="fraction">How far along (0..1).</param>
    public static bool Sweep(WorldPosition from, WorldPosition to, float radius, long time, HistoryAxis axis, EntityId ignore, out EntityId hit, out float fraction)
    {
        uint e;
        float t;
        bool found = NativeSweep(Host, (float*)&from, (float*)&to, radius, time, (int)axis, ignore.Value, &e, &t) != 0;
        hit = new EntityId(e);
        fraction = t;
        return found;
    }

    /// <summary>
    /// Lag compensation for a hitscan shot: what it hit as the shooter saw the world. Every entity with a
    /// <see cref="HistoryShape"/> is where the shooter's client showed it when it fired (a group member: by the delay the
    /// shooter reported for its group; any other: at <paramref name="viewTime"/>), limited by the shooter's measured lag and
    /// by Project Settings &gt; Network &gt; Security &gt; Max rewind. Walls (the physics world as it is now) stop the shot.
    /// </summary>
    /// <param name="shooter">The player who fired.</param>
    /// <param name="shotTime">The player's network time when it fired (an input's time, or what its client sent).</param>
    /// <param name="viewTime">What its client sent: <see cref="NetView.ViewTimeOf(EntityId)"/> of a remote entity when it fired
    /// (0: the server's estimate).</param>
    /// <param name="origin">Where the shot starts.</param>
    /// <param name="direction">Its direction.</param>
    /// <param name="maxDistance">Range (meters).</param>
    /// <param name="hit">What it hit.</param>
    /// <param name="ignore">An entity to leave out (the shooter's own).</param>
    /// <param name="radius">More than 0: a thick shot (a sphere moving along the ray).</param>
    /// <param name="worldLayers">Physics layers that stop the shot (0: none).</param>
    /// <returns>False: nothing within range.</returns>
    /// <example>
    /// <code>
    /// // client: the shot with its times
    /// Net.Send(new Fire { Origin = eye, Direction = aim, ShotTime = NetTime.Now, ViewTime = NetView.ViewTimeOf(anyRemoteEntity) });
    /// // server
    /// if (History.Raycast(player, msg.ShotTime, msg.ViewTime, msg.Origin, msg.Direction, 80f, out var hit, ignore: shooterEntity) &amp;&amp; !hit.World)
    ///     Damage(hit.Entity, 25);
    /// </code>
    /// </example>
    public static bool Raycast(Player shooter, long shotTime, long viewTime, WorldPosition origin, Vector3 direction, float maxDistance, out PastHit hit,
                               EntityId ignore = default, float radius = 0f, uint worldLayers = uint.MaxValue)
    {
        hit = default;
        fixed (PastHit* h = &hit)
            return NativeRaycast(Host, shooter.Id, shotTime, viewTime, (float*)&origin, (float*)&direction, maxDistance, radius, ignore.Value,
                                 worldLayers, h) != 0;
    }

    /// <summary>Adds an event to the entity's timeline (game code: "staggered at"), shown by the Interaction Debugger.</summary>
    /// <param name="entity">The entity.</param>
    /// <param name="time">Network time.</param>
    /// <param name="kind">Game code: what.</param>
    /// <param name="data">Game code: details.</param>
    public static void AddEvent(EntityId entity, long time, uint kind, ulong data = 0) => NativeEvent(Host, entity.Value, time, kind, data);
}
