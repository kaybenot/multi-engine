using System.Numerics;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>
/// Marks that game code leaves on surfaces while the game runs: bullet holes, blood, footprints, tire tracks.
/// They are no entities, so thousands of them cost little: each player's game keeps its own, and when there are more than
/// Project Settings &gt; Rendering &gt; Placed decals, the oldest fade out.
/// </summary>
/// <remarks>
/// On a client a decal appears on that client only. On the server it is sent to the players within range at that moment; who
/// joins or comes closer later does not get it. What has to be there for everyone is an entity with a <see cref="Decal"/>.
/// </remarks>
/// <example>
/// <code>
/// // client or server: a bullet hole where a ray hit, moving with a door it is on
/// if (Physics.Raycast(muzzle, direction, 100f, out var hit))
///     Decals.Place(fx.BulletHole, hit.Point, hit.Normal, size: 0.12f, attachTo: hit.Entity);
///
/// // blood that dries up after a minute, larger and only on the scenery's layer
/// Decals.Place(new Decal { Material = fx.Blood, Size = new Vector3(1.5f, 1.5f, 0.6f), Layers = 1 },
///              hit.Point, hit.Normal, lifetime: 60, fadeOut: 10);
/// </code>
/// </example>
public static unsafe class Decals
{
    [DllImport("me.rendering", EntryPoint = "meDecalPlace")]
    private static extern ulong NativePlace(void* host, Decal* decal, float* position6, float* rotation4, uint attachedTo, float lifetime, float fadeOut);

    [DllImport("me.rendering", EntryPoint = "meDecalRemove")]
    private static extern int NativeRemove(ulong id);

    [DllImport("me.rendering", EntryPoint = "meDecalClear")]
    private static extern void NativeClear(void* host);

    [DllImport("me.rendering", EntryPoint = "meDecalCount")]
    private static extern int NativeCount(void* host);

    /// <summary>Leaves a square mark on a surface (see <see cref="Place(in Decal, WorldPosition, Vector3, float?, float, float, EntityId, float)"/> for everything else about it).</summary>
    /// <param name="material">What it looks like.</param>
    /// <param name="position">A point on the surface (a raycast's hit).</param>
    /// <param name="normal">Away from the surface there (the hit's normal).</param>
    /// <param name="size">Meters along a side; the box is half as deep.</param>
    /// <param name="rotation">Radians around the normal; null = random, so that repeated marks do not look the same.</param>
    /// <param name="lifetime">Seconds it stays; 0 = until newer ones take its place.</param>
    /// <param name="attachTo">An entity it moves with (it goes when the entity does); none = stays where it is.</param>
    /// <param name="range">Server only: meters around it within which players get it.</param>
    /// <returns>The decal on this client (invalid on the server).</returns>
    public static DecalInstance Place(AssetRef material, WorldPosition position, Vector3 normal, float size = 0.5f, float? rotation = null, float lifetime = 0,
                                      EntityId attachTo = default, float range = 80f) =>
        Place(new Decal { Material = material, Size = new Vector3(size, size, size * 0.5f) }, position, normal, rotation, lifetime, attachTo: attachTo, range: range);

    /// <summary>Leaves a decal on a surface.</summary>
    /// <param name="decal">What it looks like: material, size, color, what it changes, which layers get it.</param>
    /// <param name="position">A point on the surface (a raycast's hit): the middle of the box.</param>
    /// <param name="normal">Away from the surface there (the hit's normal).</param>
    /// <param name="rotation">Radians around the normal (0: the picture's top points up, on floors towards -Z); null = random.</param>
    /// <param name="lifetime">Seconds it stays; 0 = until newer ones take its place.</param>
    /// <param name="fadeOut">Seconds over which it disappears at the end.</param>
    /// <param name="attachTo">An entity it moves with (it goes when the entity does); none = stays where it is.</param>
    /// <param name="range">Server only: meters around it within which players get it.</param>
    /// <returns>The decal on this client (invalid on the server).</returns>
    public static DecalInstance Place(in Decal decal, WorldPosition position, Vector3 normal, float? rotation = null, float lifetime = 0, float fadeOut = 1,
                                      EntityId attachTo = default, float range = 80f)
    {
        if (!CurrentWorld.Exists) return default;
        var world = CurrentWorld.World;
        WorldPosition at = position;
        Quaternion turned = RotationOnto(normal, rotation ?? Random.Shared.NextSingle() * MathF.Tau);
        if (attachTo.IsValid)
        {
            if (!world.IsAlive(attachTo) || !world.Has<Transform>(attachTo)) return default;
            ref readonly var t = ref world.Get<Transform>(attachTo);
            var back = Quaternion.Conjugate(t.Rotation);
            position = Vector3.Transform(position - t.Position, back);
            turned = Quaternion.Normalize(back * turned);
        }
        if (!CurrentWorld.IsServer) return PlaceNative(decal, position, turned, lifetime, fadeOut, attachTo);

        var state = CurrentWorld.Service<DecalServerState>();
        if (state.Net is not { } net) return default;
        var message = new DecalPlacedMessage(decal, position, turned, lifetime, fadeOut, attachTo);
        foreach (var player in state.Players)
        {
            var viewer = net.ViewerOf(player);
            if (viewer.IsValid && world.IsAlive(viewer) && world.Has<Transform>(viewer) &&
                WorldPosition.DistanceSquared(world.Get<Transform>(viewer).Position, at) > range * range)
                continue;
            net.Send(player, message);
        }
        return default;
    }

    /// <summary>The rotation of a <see cref="Decal"/> entity (or anything else that looks along -Z) that lies on a surface.</summary>
    /// <param name="normal">Away from the surface.</param>
    /// <param name="rotation">Radians around the normal; 0: the picture's top points up, on floors and ceilings towards -Z.</param>
    /// <returns>The rotation for its <see cref="Transform"/>.</returns>
    public static Quaternion RotationOnto(Vector3 normal, float rotation = 0)
    {
        float length = normal.Length();
        Vector3 z = length > 1e-6f ? normal / length : Vector3.UnitY;
        Vector3 top = MathF.Abs(z.Y) > 0.99f ? -Vector3.UnitZ : Vector3.UnitY;
        Vector3 x = Vector3.Normalize(Vector3.Cross(top, z)), y = Vector3.Cross(z, x);
        var onto = Quaternion.CreateFromRotationMatrix(new Matrix4x4(x.X, x.Y, x.Z, 0, y.X, y.Y, y.Z, 0, z.X, z.Y, z.Z, 0, 0, 0, 0, 1));
        return Quaternion.Normalize(onto * Quaternion.CreateFromAxisAngle(Vector3.UnitZ, rotation));
    }

    /// <summary>Removes every placed decal of this client (a new round). <see cref="Decal"/> entities stay.</summary>
    public static void Clear()
    {
        if (CurrentWorld.Exists && !CurrentWorld.IsServer) NativeClear((void*)CurrentWorld.NativeHost);
    }

    /// <summary>Placed decals of this client (0 on the server).</summary>
    public static int Count => CurrentWorld.Exists && !CurrentWorld.IsServer ? NativeCount((void*)CurrentWorld.NativeHost) : 0;

    internal static DecalInstance PlaceNative(Decal decal, WorldPosition position, Quaternion rotation, float lifetime, float fadeOut, EntityId attachTo) =>
        new(NativePlace((void*)CurrentWorld.NativeHost, &decal, (float*)&position, (float*)&rotation, attachTo.Value, lifetime, fadeOut));

    internal static bool Remove(ulong id) => NativeRemove(id) != 0;
}

/// <summary>A decal placed on this client (<see cref="Decals.Place(AssetRef, WorldPosition, Vector3, float, float?, float, EntityId, float)"/>).</summary>
/// <param name="Id">The decal (0: none).</param>
public readonly record struct DecalInstance(ulong Id)
{
    /// <summary>A real decal (not what the server or a failed call returned).</summary>
    public bool IsValid => Id != 0;
    /// <summary>Takes it away at once.</summary>
    /// <returns>False when it was gone already.</returns>
    public bool Remove() => IsValid && Decals.Remove(Id);
}

/// <summary>A decal the server placed. Engine-internal.</summary>
/// <param name="Decal">What it looks like.</param>
/// <param name="Position">The middle of its box; attached: from the entity, along its axes.</param>
/// <param name="Rotation">Attached: relative to the entity's.</param>
/// <param name="Lifetime">Seconds.</param>
/// <param name="FadeOut">Seconds.</param>
/// <param name="AttachTo">The entity it moves with (none: it stays).</param>
[ClientRpc(Reliable = false)]
public partial record DecalPlacedMessage(Decal Decal, WorldPosition Position, Quaternion Rotation, float Lifetime, float FadeOut, EntityId AttachTo);

/// <summary>Per server world: the players and the networking (for decals sent to players in range).</summary>
internal sealed class DecalServerState
{
    public ServerNet? Net;
    public readonly List<Player> Players = new();
}

/// <summary>The server half of <see cref="Decals"/>: keeps the list of players. Added by the package; nothing to do in game code.</summary>
public sealed class DecalServerSystem : ServerSystem
{
    /// <inheritdoc/>
    public override void OnStart() => CurrentWorld.Service<DecalServerState>().Net = Net;

    /// <inheritdoc/>
    public override void OnPlayerConnected(Player player)
    {
        var state = CurrentWorld.Service<DecalServerState>();
        state.Net = Net;
        if (!state.Players.Contains(player)) state.Players.Add(player);
    }

    /// <inheritdoc/>
    public override void OnPlayerDisconnected(Player player) => CurrentWorld.Service<DecalServerState>().Players.Remove(player);
}

/// <summary>The client half of <see cref="Decals"/>: places what the server sent. Added by the package; nothing to do in game code.</summary>
public sealed class DecalClientSystem : ClientSystem
{
    [Handler]
    private void OnPlaced(DecalPlacedMessage msg)
    {
        if (msg.AttachTo.IsValid && !World.IsAlive(msg.AttachTo)) return;
        Decals.PlaceNative(msg.Decal, msg.Position, msg.Rotation, msg.Lifetime, msg.FadeOut, msg.AttachTo);
    }
}
