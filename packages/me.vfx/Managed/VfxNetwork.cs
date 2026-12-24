using System.Numerics;

namespace MultiEngine;

/// <summary>An event the server sent to an entity's effect (<see cref="VisualEffects.SendEvent"/> on the server).
/// Engine-internal.</summary>
/// <param name="Entity">The entity with the <see cref="VisualEffect"/>.</param>
/// <param name="Name">The event.</param>
/// <param name="Position">Where (when <paramref name="HasPosition"/>).</param>
/// <param name="HasPosition">False: at the effect.</param>
/// <param name="Color">Source color of the spawned particles.</param>
/// <param name="Velocity">Their source velocity.</param>
/// <param name="Count">Particles to spawn (0: the Event context's count).</param>
[ClientRpc(Reliable = false)]
public partial record VfxEventMessage(EntityId Entity, string Name, WorldPosition Position, bool HasPosition, Vector4 Color,
                                      Vector3 Velocity, uint Count);

/// <summary>A one-shot effect the server played (<see cref="VisualEffects.PlayOneShot"/> on the server). Engine-internal.</summary>
/// <param name="Effect">The effect.</param>
/// <param name="Position">Where (an offset from <paramref name="Follow"/> when it is set).</param>
/// <param name="Rotation">Yaw, pitch, roll (radians).</param>
/// <param name="Scale">Uniform scale.</param>
/// <param name="Follow">The entity it moves with (none: it stays).</param>
/// <param name="Seed">Its random seed (0: each client its own).</param>
/// <param name="Properties">Property values: "Name=1,2,3;Other=4".</param>
[ClientRpc(Reliable = false)]
public partial record VfxOneShotMessage(AssetRef Effect, WorldPosition Position, Vector3 Rotation, float Scale, EntityId Follow, uint Seed, string Properties);

/// <summary>Per server world: the players and the networking (for effects sent to players in range).</summary>
internal sealed class VfxServerState
{
    public ServerNet? Net;
    public readonly List<Player> Players = new();
}

/// <summary>The server half of <see cref="VisualEffects"/>: keeps the list of players so one-shots and events reach
/// only those in range. Added by the package; nothing to do in game code.</summary>
public sealed class VfxServerSystem : ServerSystem
{
    /// <inheritdoc/>
    public override void OnStart() => CurrentWorld.Service<VfxServerState>().Net = Net;

    /// <inheritdoc/>
    public override void OnPlayerConnected(Player player)
    {
        var state = CurrentWorld.Service<VfxServerState>();
        state.Net = Net;
        if (!state.Players.Contains(player)) state.Players.Add(player);
    }

    /// <inheritdoc/>
    public override void OnPlayerDisconnected(Player player) => CurrentWorld.Service<VfxServerState>().Players.Remove(player);
}

/// <summary>The client half of <see cref="VisualEffects"/>: plays what the server sent. Added by the package;
/// nothing to do in game code.</summary>
public sealed class VfxClientSystem : ClientSystem
{
    [Handler]
    private void OnEvent(VfxEventMessage msg)
    {
        if (!World.IsAlive(msg.Entity)) return;
        VisualEffects.SendNative(msg.Entity, 0, msg.Name, msg.HasPosition ? msg.Position : null, msg.Color, msg.Velocity, msg.Count);
    }

    [Handler]
    private void OnOneShot(VfxOneShotMessage msg)
    {
        if (msg.Follow.IsValid && !World.IsAlive(msg.Follow)) return;
        var properties = VisualEffects.Parse(msg.Properties).ToArray();
        VisualEffects.PlayNative(msg.Effect, msg.Position, msg.Rotation, msg.Scale, msg.Follow, msg.Seed, properties);
    }
}
