using System.Numerics;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>
/// Sound for game code, like FMOD's RuntimeManager. What plays are audio events: <c>.audioevent</c>
/// files of the project's <c>Audio/</c> folder (Audio/Events), made in the editor's Audio Event
/// inspector from the sounds in Audio/Sources. Reference them with <see cref="AssetRef"/> fields
/// (<c>[AssetType(AssetKind.AudioEvent)]</c>) of your components and drag the event onto the field.
/// </summary>
/// <remarks>
/// <para>Clients play sounds; the server plays nothing. From a client system use
/// <see cref="PlayOneShot"/> (fire and forget) or <see cref="Start"/> (a sound you keep, e.g. an engine
/// loop). From the server use <see cref="Play(EntityId, AssetRef, float)"/> / <see cref="Stop(EntityId)"/>:
/// they set the entity's <see cref="AudioEmitter"/>, which replicates, and every client in range plays it.</para>
/// <para>3D: events with "3D sound" on are heard from where they play, through the entity with an
/// <see cref="AudioListener"/> (else the camera). With the me.audio.steamaudio package, Steam Audio renders
/// them binaurally (HRTF).</para>
/// </remarks>
/// <example>
/// <code>
/// // a client system: footsteps and a UI click
/// Audio.PlayOneShot(steps.Footstep, World.Get&lt;Transform&gt;(player).Position);
/// Audio.PlayOneShot(ui.Click);                      // no position: 2D
/// var engine = Audio.Start(car.EngineLoop, carEntity); // follows the car
/// engine.SetPitch(1f + speed / 40f);
///
/// // the server: a door creaks for everyone near it
/// Audio.Play(door, sounds.DoorOpen);
///
/// // an options menu
/// Audio.SetBusVolume("Music", 0.5f);
/// </code>
/// </example>
public static unsafe class Audio
{
    [DllImport("me.audio", EntryPoint = "meAudioPlay")]
    private static extern ulong NativePlay(void* host, int isServer, ulong audioEvent, float* position3, uint attach, float volume, float pitch);

    [DllImport("me.audio", EntryPoint = "meAudioStop")]
    internal static extern void NativeStop(ulong id, int immediate);

    [DllImport("me.audio", EntryPoint = "meAudioRelease")]
    internal static extern void NativeRelease(ulong id);

    [DllImport("me.audio", EntryPoint = "meAudioIsPlaying")]
    internal static extern int NativeIsPlaying(ulong id);

    [DllImport("me.audio", EntryPoint = "meAudioSetVolume")]
    internal static extern void NativeSetVolume(ulong id, float volume);

    [DllImport("me.audio", EntryPoint = "meAudioSetPitch")]
    internal static extern void NativeSetPitch(ulong id, float pitch);

    [DllImport("me.audio", EntryPoint = "meAudioSetPosition")]
    internal static extern void NativeSetPosition(ulong id, float* position3);

    [DllImport("me.audio", EntryPoint = "meAudioSetBusVolume")]
    private static extern void NativeSetBusVolume(void* host, int isServer, byte* bus, float volume);

    [DllImport("me.audio", EntryPoint = "meAudioGetBusVolume")]
    private static extern float NativeGetBusVolume(byte* bus);

    [DllImport("me.audio", EntryPoint = "meAudioEventInfo")]
    private static extern int NativeEventInfo(ulong audioEvent, int* loop, int* spatial);

    /// <summary>Plays an audio event once and forgets it (client). Does nothing on the server: use
    /// <see cref="Play(EntityId, AssetRef, float)"/> there.</summary>
    /// <param name="audioEvent">An .audioevent (Audio/Events).</param>
    /// <param name="position">Where it sounds (world space); null = at the listener, heard as 2D (UI).</param>
    /// <param name="volume">Multiplies the event's volume.</param>
    /// <param name="pitch">Multiplies the event's pitch.</param>
    /// <returns>The sound (invalid when nothing plays: a voice limit, the cooldown, no audio device).</returns>
    public static AudioInstance PlayOneShot(AssetRef audioEvent, Vector3? position = null, float volume = 1f, float pitch = 1f)
    {
        if (!CurrentWorld.Exists || CurrentWorld.IsServer || !audioEvent.IsValid) return default;
        if (position is Vector3 p)
        {
            float* xyz = stackalloc float[3] { p.X, p.Y, p.Z };
            return new AudioInstance(NativePlay((void*)CurrentWorld.NativeHost, 0, audioEvent.Id, xyz, 0, volume, pitch));
        }
        return new AudioInstance(NativePlay((void*)CurrentWorld.NativeHost, 0, audioEvent.Id, null, 0, volume, pitch));
    }

    /// <summary>Starts an audio event that follows an entity (client), e.g. an engine loop on a car. Keep the
    /// returned sound to change or stop it; it stops by itself when the entity goes away.</summary>
    /// <param name="audioEvent">An .audioevent (Audio/Events).</param>
    /// <param name="follow">The entity it sounds from.</param>
    /// <param name="volume">Multiplies the event's volume.</param>
    /// <param name="pitch">Multiplies the event's pitch.</param>
    /// <returns>The sound (invalid when nothing plays).</returns>
    public static AudioInstance Start(AssetRef audioEvent, EntityId follow, float volume = 1f, float pitch = 1f)
    {
        if (!CurrentWorld.Exists || CurrentWorld.IsServer || !audioEvent.IsValid) return default;
        return new AudioInstance(NativePlay((void*)CurrentWorld.NativeHost, 0, audioEvent.Id, null, follow.Value, volume, pitch));
    }

    /// <summary>Plays an entity's <see cref="AudioEmitter"/> (adding one if needed): on the server it replicates
    /// and every client plays it; on a client only that client hears it. A looping event restarts, a one-shot
    /// plays once more.</summary>
    /// <param name="entity">The entity the sound comes from.</param>
    /// <param name="audioEvent">The event to play; none = the emitter's own.</param>
    /// <param name="volume">Multiplies the event's volume.</param>
    public static void Play(EntityId entity, AssetRef audioEvent = default, float volume = 1f)
    {
        var world = CurrentWorld.World;
        // a new emitter plays on start (once: its sequence is where clients begin counting)
        ref var emitter = ref world.Has<AudioEmitter>(entity) ? ref world.Get<AudioEmitter>(entity) : ref world.Add(entity, new AudioEmitter());
        if (audioEvent.IsValid) emitter.Event = audioEvent;
        emitter.Volume = volume;
        emitter.Flags &= ~AudioEmitter.FlagStopped;
        emitter.Sequence++;
    }

    /// <summary>Stops the sounds of an entity's <see cref="AudioEmitter"/> (with the event's fade-out) until the
    /// next <see cref="Play(EntityId, AssetRef, float)"/>. Server or client.</summary>
    /// <param name="entity">An entity with an AudioEmitter.</param>
    public static void Stop(EntityId entity)
    {
        var world = CurrentWorld.World;
        if (!world.Has<AudioEmitter>(entity)) return;
        world.Get<AudioEmitter>(entity).Flags |= AudioEmitter.FlagStopped;
    }

    /// <summary>Sets the volume of a bus of Audio/Mixer.json (client), e.g. from an options menu.</summary>
    /// <param name="bus">"Music", "SFX", ... or "Master".</param>
    /// <param name="volume">Linear: 1 = as designed, 0 = silent.</param>
    public static void SetBusVolume(string bus, float volume)
    {
        if (!CurrentWorld.Exists || CurrentWorld.IsServer) return;
        byte* name = stackalloc byte[Encoding.UTF8.GetByteCount(bus) + 1];
        int n = Encoding.UTF8.GetBytes(bus, new Span<byte>(name, Encoding.UTF8.GetByteCount(bus)));
        name[n] = 0;
        NativeSetBusVolume((void*)CurrentWorld.NativeHost, 0, name, volume);
    }

    /// <summary>The volume set with <see cref="SetBusVolume"/> (1 when never set).</summary>
    /// <param name="bus">"Music", "SFX", ... or "Master".</param>
    /// <returns>The linear volume.</returns>
    public static float GetBusVolume(string bus)
    {
        byte* name = stackalloc byte[Encoding.UTF8.GetByteCount(bus) + 1];
        int n = Encoding.UTF8.GetBytes(bus, new Span<byte>(name, Encoding.UTF8.GetByteCount(bus)));
        name[n] = 0;
        return NativeGetBusVolume(name);
    }

    /// <summary>True if the asset is an audio event that loops (works on clients; the server has no Audio/ folder).</summary>
    /// <param name="audioEvent">An .audioevent.</param>
    /// <returns>Whether it loops.</returns>
    public static bool IsLooping(AssetRef audioEvent)
    {
        int loop = 0, spatial = 0;
        return NativeEventInfo(audioEvent.Id, &loop, &spatial) == 1 && loop != 0;
    }
}

/// <summary>A sound started with <see cref="Audio.PlayOneShot"/> or <see cref="Audio.Start"/> (client).
/// Methods do nothing once it has finished.</summary>
/// <param name="Id">The engine's id of the sound; 0 = none.</param>
public readonly record struct AudioInstance(ulong Id)
{
    /// <summary>True if something started (it may have finished since: see <see cref="IsPlaying"/>).</summary>
    public bool IsValid => Id != 0;
    /// <summary>True while it plays (false after it ended or was stopped).</summary>
    public bool IsPlaying => Id != 0 && Audio.NativeIsPlaying(Id) != 0;

    /// <summary>Stops it with the event's fade-out.</summary>
    /// <param name="immediate">True: at once, without the fade.</param>
    public void Stop(bool immediate = false) { if (Id != 0) Audio.NativeStop(Id, immediate ? 1 : 0); }
    /// <summary>A looping sound plays to the end of its current round, then stops.</summary>
    public void Release() { if (Id != 0) Audio.NativeRelease(Id); }
    /// <summary>Multiplies the event's volume (linear).</summary>
    /// <param name="volume">1 = as designed.</param>
    public void SetVolume(float volume) { if (Id != 0) Audio.NativeSetVolume(Id, volume); }
    /// <summary>Multiplies the event's pitch.</summary>
    /// <param name="pitch">1 = as designed, 2 = an octave up.</param>
    public void SetPitch(float pitch) { if (Id != 0) Audio.NativeSetPitch(Id, pitch); }
    /// <summary>Moves a sound that does not follow an entity.</summary>
    /// <param name="position">World position.</param>
    public unsafe void SetPosition(Vector3 position)
    {
        if (Id == 0) return;
        float* xyz = stackalloc float[3] { position.X, position.Y, position.Z };
        Audio.NativeSetPosition(Id, xyz);
    }
}
