namespace MultiEngine;

/// <summary>
/// Plays an audio event (an <c>.audioevent</c> of the project's <c>Audio/</c> folder) at the entity,
/// following it while it moves. Put it in a scene, or set it on the
/// server with <see cref="Audio.Play(EntityId, AssetRef, float)"/>: it replicates as a few bytes and
/// every client plays the sound itself (the server never plays anything). C++: me::AudioEmitter
/// (packages/me.audio/include/me/audio/AudioComponents.h), same name and layout.
/// </summary>
[Component("MultiEngine.AudioEmitter")]
public partial struct AudioEmitter : IComponent
{
    /// <summary>The audio event to play (an .audioevent under Audio/Events).</summary>
    [AssetType(AssetKind.AudioEvent)]
    [Sync(SyncMode.Reliable)] public AssetRef Event;
    /// <summary>Multiplies the event's volume (linear: 1 = as designed, 0.5 = half).</summary>
    [Sync(SyncMode.Reliable)] public float Volume;
    /// <summary>Multiplies the event's pitch (2 = an octave up).</summary>
    [Sync(SyncMode.Reliable)] public float Pitch;
    /// <summary>A combination of the Flag... constants: <see cref="FlagPlayOnStart"/>, <see cref="FlagStopped"/>,
    /// <see cref="FlagFinishOnDestroy"/>, <see cref="FlagBakeReflections"/>.</summary>
    [Sync(SyncMode.Reliable)] public uint Flags;
    /// <summary>Changed by <see cref="Audio.Play(EntityId, AssetRef, float)"/> each time, so playing again restarts (looping
    /// events) or adds another sound (one-shots).</summary>
    [Sync(SyncMode.Reliable)] public uint Sequence;
    /// <summary>The server's time (seconds) the emitter was last played at; the server sets it. A client that gets
    /// the entity later plays what is left of the sound: a loop, or the rest of a one-shot that is still under way
    /// (a one-shot that is over is not played again). 0 = not stamped: plays from its start.</summary>
    [Sync(SyncMode.Reliable)] public float PlayedAt;

    /// <summary>Flags bit: plays as soon as a client has the entity (scene load, spawn).</summary>
    public const uint FlagPlayOnStart = 1u << 0;
    /// <summary>Flags bit: set by <see cref="Audio.Stop(EntityId)"/>: nothing plays until the next <c>Audio.Play</c>.</summary>
    public const uint FlagStopped = 1u << 1;
    /// <summary>Flags bit: when the entity goes away its sounds play to their end (default: they fade out).</summary>
    public const uint FlagFinishOnDestroy = 1u << 2;
    /// <summary>Flags bit: the entity never moves, so the editor bakes the reflections of its sounds (events with <i>Own
    /// reflections</i>) into the <see cref="AcousticProbes"/> volumes around it, and none are traced while the game runs.</summary>
    public const uint FlagBakeReflections = 1u << 3;

    /// <summary>No event yet, volume and pitch as designed, plays on start.</summary>
    public AudioEmitter()
    {
        Event = default;
        Volume = 1f;
        Pitch = 1f;
        Flags = FlagPlayOnStart;
        Sequence = 0;
        PlayedAt = 0f;
    }
}

/// <summary>
/// Where the player hears from: put it on the camera entity (client-side, never replicated). With
/// several, the highest <see cref="Priority"/> wins. Without any, the client hears from its camera
/// that draws (the <c>Camera</c> with the highest priority). C++: me::AudioListener.
/// </summary>
[Component("MultiEngine.AudioListener")]
public partial struct AudioListener : IComponent
{
    /// <summary>With several listeners the highest priority is used.</summary>
    public int Priority;

    /// <summary>Priority 0.</summary>
    public AudioListener()
    {
        Priority = 0;
    }
}
