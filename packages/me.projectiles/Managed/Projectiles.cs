using System.Numerics;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>A ballistic projectile to start (<see cref="Projectiles.SpawnBallistic"/>).</summary>
[StructLayout(LayoutKind.Sequential, Size = 88)]
public struct BallisticSpec
{
    /// <summary>Where it starts.</summary>
    public WorldPosition Origin;
    /// <summary>Its velocity at the start (m/s).</summary>
    public Vector3 Velocity;
    /// <summary>Gravity (m/s², default (0, -9.81, 0) when left at zero together with <see cref="Drag"/>... set it).</summary>
    public Vector3 Gravity;
    /// <summary>Linear drag (1/s): the velocity loses this fraction per second; 0: none.</summary>
    public float Drag;
    /// <summary>Radius for hits (m).</summary>
    public float Radius;
    /// <summary>Seconds it lives at most.</summary>
    public float MaxLifetime;
    /// <summary>The shooter (left out of its hits).</summary>
    public EntityId Owner;
    /// <summary>Its kind (<c>ProjectileTypes.*</c>).</summary>
    public uint Type;
    /// <summary>The interaction type its hits request (<c>InteractionTypes.*</c>).</summary>
    public uint Interaction;
    /// <summary>Randomness both sides agree on.</summary>
    public uint Seed;
    /// <summary>Network time it starts at: the time of the shooter's input (<see cref="NetTime.None"/>: now).</summary>
    public long Start;
}

/// <summary>A projectile as a client shows it (or the server has it now).</summary>
[StructLayout(LayoutKind.Sequential, Size = 52)]
public struct ProjectileView
{
    /// <summary>Its number (the shooter's predictions: from 0x80000000 until the server's start replaces them).</summary>
    public uint Id;
    /// <summary>Its kind.</summary>
    public uint Type;
    /// <summary>Its owner now (a capture changes it).</summary>
    public EntityId Owner;
    /// <summary>Where it is shown.</summary>
    public WorldPosition Position;
    /// <summary>Its velocity there (for the orientation of its model).</summary>
    public Vector3 Velocity;
    /// <summary>1: it stopped (its end may still be on screen).</summary>
    public uint Ended;
}

/// <summary>A projectile stopped: what it hit (an entity, or none for the world or the end of its time).</summary>
[Event("MultiEngine.ProjectileEnded")]
public partial struct ProjectileEnded : IEvent
{
    /// <summary>Its number.</summary>
    public uint Projectile;
    /// <summary>Its kind.</summary>
    public uint Type;
    /// <summary>Its owner.</summary>
    public EntityId Owner;
    /// <summary>The entity it hit (none: the world or the time ran out).</summary>
    public EntityId Hit;
    /// <summary>Network time it stopped.</summary>
    public long Time;
    /// <summary>Where.</summary>
    public WorldPosition Position;
    /// <summary>1 the world, 2 an entity (an interaction was requested), 3 its time ran out, 4 removed.</summary>
    public byte Reason;
}

/// <summary>
/// Projectiles on known paths (package me.projectiles): a ballistic projectile is sent once when it starts and every
/// machine computes where it is from the time; nothing goes over the network while it flies. It hits the static world
/// on every machine; entities only on the server, where a hit is an interaction request (package me.interactions) with
/// the projectile's id in the payload, judged as the target saw the projectile. In the resolver or the
/// <see cref="InteractionResolved"/> handler the game ends it (<see cref="Remove"/>) or deflects / captures it
/// (<see cref="Redirect"/>: a new course from a time, a new owner).
/// </summary>
/// <example>
/// <code>
/// // server: an arrow from the shooter's input, back-dated to the time it was pressed
/// Projectiles.SpawnBallistic(new BallisticSpec { Origin = bow, Velocity = aim * 40f, Gravity = new(0, -9.81f, 0), Radius = 0.05f,
///     MaxLifetime = 4f, Owner = archer, Type = ProjectileTypes.Arrow, Interaction = InteractionTypes.Shot, Start = input.Time });
/// // a parry deflects it back, now the parrying player's
/// Projectiles.Redirect(id, -velocity, newOwner: defender, at: r.Contact);
/// </code>
/// </example>
public static unsafe class Projectiles
{
    [DllImport("me.projectiles", EntryPoint = "meProjectilesSpawn")]
    private static extern uint NativeSpawn(nint host, int isServer, BallisticSpec* spec);
    [DllImport("me.projectiles", EntryPoint = "meProjectilesRedirect")]
    private static extern int NativeRedirect(nint host, uint id, float* velocity, uint owner, long at);
    [DllImport("me.projectiles", EntryPoint = "meProjectilesRemove")]
    private static extern void NativeRemove(nint host, uint id);
    [DllImport("me.projectiles", EntryPoint = "meProjectilesPosition")]
    private static extern int NativePosition(nint host, int isServer, uint id, long time, float* out6);
    [DllImport("me.projectiles", EntryPoint = "meProjectilesAll")]
    private static extern uint NativeAll(nint host, int isServer, ProjectileView* views, uint max);

    /// <summary>Starts a ballistic projectile. Server: its number (0: refused). Shooter's client: a prediction shown at
    /// once, replaced by the server's start (the same path) without a visible change.</summary>
    /// <param name="spec">What to start.</param>
    public static uint SpawnBallistic(BallisticSpec spec)
    {
        if (spec.Start == 0) spec.Start = NetTime.None;
        return NativeSpawn(CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, &spec);
    }

    /// <summary>Server: a new course from <paramref name="at"/> (a deflection; a capture with a new owner).</summary>
    /// <param name="id">The projectile.</param>
    /// <param name="velocity">Its new velocity.</param>
    /// <param name="newOwner">Its new owner (none: keeps it).</param>
    /// <param name="at">Network time of the change (<see cref="NetTime.None"/>: now).</param>
    public static bool Redirect(uint id, Vector3 velocity, EntityId newOwner = default, long at = NetTime.None)
    {
        if (!CurrentWorld.IsServer) throw new InvalidOperationException("Projectiles.Redirect is for the server");
        return NativeRedirect(CurrentWorld.NativeHost, id, (float*)&velocity, newOwner.Value, at) != 0;
    }

    /// <summary>Server: ends a projectile now (it hit what the game decided).</summary>
    /// <param name="id">The projectile.</param>
    public static void Remove(uint id)
    {
        if (!CurrentWorld.IsServer) throw new InvalidOperationException("Projectiles.Remove is for the server");
        NativeRemove(CurrentWorld.NativeHost, id);
    }

    /// <summary>Where a projectile is: at <paramref name="time"/> on its path, or (client, time omitted) where it is
    /// shown now.</summary>
    /// <param name="id">The projectile.</param>
    /// <param name="position">Where.</param>
    /// <param name="time">Network time (<see cref="NetTime.None"/>: now / shown).</param>
    public static bool TryGetPosition(uint id, out Vector3 position, long time = NetTime.None)
    {
        WorldPosition p;
        bool found = NativePosition(CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, id, time, (float*)&p) != 0;
        position = p;
        return found;
    }

    /// <summary>Every projectile (client: where it is shown now, to draw it), into <paramref name="output"/>.</summary>
    /// <param name="output">Where to write them.</param>
    /// <returns>How many there are (may be more than fit).</returns>
    public static int All(Span<ProjectileView> output)
    {
        fixed (ProjectileView* o = output) return (int)NativeAll(CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, o, (uint)output.Length);
    }

    /// <summary>The projectile's number in the payload of the interaction its hit requested (a result).</summary>
    /// <param name="r">The interaction's result.</param>
    public static uint FromPayload(in InteractionResolved r) =>
        r.PayloadSize >= 4 ? (uint)(r.Payload[0] | r.Payload[1] << 8 | r.Payload[2] << 16 | r.Payload[3] << 24) : 0;

    /// <summary>The projectile's number in the payload of the interaction its hit requested.</summary>
    /// <param name="ctx">The interaction's context.</param>
    public static uint FromPayload(in InteractionContext ctx)
    {
        var p = ctx.Payload;
        return p.Length >= 4 ? (uint)(p[0] | p[1] << 8 | p[2] << 16 | p[3] << 24) : 0;
    }
}
