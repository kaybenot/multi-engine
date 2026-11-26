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

/// <summary>Per server world: the server's networking, captured by <see cref="AudioServerSystem"/>. Who hears a
/// sound is decided by the netcode (<see cref="ServerNet.SendAround"/>, <see cref="ServerNet.SendNearby"/>).</summary>
internal sealed class AudioServerState
{
    public ServerNet? Net;
}

/// <summary>The server half of <see cref="Audio.PlayOneShot"/>: hands the server's networking to the Audio class.
/// Added by the package; nothing to do in game code.</summary>
public sealed class AudioServerSystem : ServerSystem
{
    /// <inheritdoc/>
    public override void OnStart() => CurrentWorld.Service<AudioServerState>().Net = Net;

    /// <inheritdoc/>
    public override void OnPlayerConnected(Player player) => CurrentWorld.Service<AudioServerState>().Net = Net;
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
