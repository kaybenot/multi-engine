using System.Numerics;

namespace MultiEngine;

/// <summary>A sound the server played (<see cref="Audio.PlayOneShot"/> on the server): sent unreliably to the
/// players in range, each client plays it. Engine-internal: game code calls <c>Audio.PlayOneShot</c>.</summary>
/// <param name="Event">The audio event.</param>
/// <param name="Position">Where it sounds (when <paramref name="Positioned"/>).</param>
/// <param name="Follow">An entity it follows instead (EntityId.None = none).</param>
/// <param name="Volume">Multiplies the event's volume.</param>
/// <param name="Pitch">Multiplies the event's pitch.</param>
/// <param name="Positioned">False: 2D, at each listener.</param>
[ClientRpc(Reliable = false)]
public partial record AudioPlayMessage(AssetRef Event, Vector3 Position, EntityId Follow, float Volume, float Pitch, bool Positioned);

/// <summary>Per server world: who is connected (for sounds sent to players in range) and the server's
/// networking, captured by <see cref="AudioServerSystem"/>.</summary>
internal sealed class AudioServerState
{
    public ServerNet? Net;
    public readonly List<Player> Players = new();
}

/// <summary>The server half of <see cref="Audio.PlayOneShot"/>: keeps the list of players so sounds reach only
/// those in range. Added by the package; nothing to do in game code.</summary>
public sealed class AudioServerSystem : ServerSystem
{
    /// <inheritdoc/>
    public override void OnStart() => CurrentWorld.Service<AudioServerState>().Net = Net;

    /// <inheritdoc/>
    public override void OnPlayerConnected(Player player)
    {
        var state = CurrentWorld.Service<AudioServerState>();
        state.Net = Net;
        if (!state.Players.Contains(player)) state.Players.Add(player);
    }

    /// <inheritdoc/>
    public override void OnPlayerDisconnected(Player player) => CurrentWorld.Service<AudioServerState>().Players.Remove(player);
}

/// <summary>The client half of <see cref="Audio.PlayOneShot"/>: plays what the server sent. Added by the
/// package; nothing to do in game code.</summary>
public sealed class AudioClientSystem : ClientSystem
{
    [Handler]
    private void OnPlay(AudioPlayMessage msg)
    {
        if (msg.Follow.IsValid)
        {
            if (World.IsAlive(msg.Follow)) Audio.Start(msg.Event, msg.Follow, msg.Volume, msg.Pitch);
            return;
        }
        Audio.PlayOneShot(msg.Event, msg.Positioned ? msg.Position : null, msg.Volume, msg.Pitch);
    }
}
