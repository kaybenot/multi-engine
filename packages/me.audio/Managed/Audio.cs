using System.Numerics;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>
/// Sound for game code, like FMOD's RuntimeManager. What plays are audio events: <c>.audioevent</c>
/// files of the project's <c>Audio/</c> folder (Audio/Events), made in the editor's Audio Designer from
/// the sounds in Audio/Sources. Reference them through the generated <c>AudioEvents</c> class
/// (<c>AudioEvents.Weapons.SwordSwing</c>, from the files in Audio/Events) or with <see cref="AssetRef"/>
/// fields (<c>[AssetType(AssetKind.AudioEvent)]</c>) of your components.
/// </summary>
/// <remarks>
/// <para>Clients play sounds. From a client system use <see cref="PlayOneShot"/> (fire and forget) or
/// <see cref="Start"/> (a sound you keep: change its parameters, stop it). On the server
/// <see cref="PlayOneShot"/> sends the sound to the players in range (unreliably: a lost packet loses the
/// sound, never a late copy of it); <see cref="Play(EntityId, AssetRef, float)"/> / <see cref="Stop(EntityId)"/>
/// set the entity's <see cref="AudioEmitter"/> instead, a sound state that replicates (loops, ambiences,
/// machines: players that come later hear it too).</para>
/// <para>Parameters drive what the event's designer automated: <see cref="AudioInstance.SetParameter"/> on a
/// sound, <see cref="SetParameter(EntityId, string, float)"/> on an emitter (replicates), and
/// <see cref="SetGlobalParameter"/> for every event. Snapshots of Audio/Mixer.json change the mix
/// (<see cref="StartSnapshot"/>: "Underwater", "Pause").</para>
/// </remarks>
/// <example>
/// <code>
/// // a client system
/// Audio.PlayOneShot(AudioEvents.Footsteps, World.Get&lt;Transform&gt;(player).Position);
/// Audio.PlayOneShot(AudioEvents.UI.Click);                       // no position: 2D
/// var engine = Audio.Start(AudioEvents.Car.Engine, carEntity);   // follows the car
/// engine.SetParameter("RPM", rpm);
/// Audio.SetGlobalParameter("TimeOfDay", hours);
/// Audio.StartSnapshot("Underwater");
///
/// // the server
/// Audio.PlayOneShot(AudioEvents.Explosion, position);            // players within 60 m hear it
/// Audio.Play(door, AudioEvents.DoorCreak);                       // the door's emitter, replicated
/// Audio.SetParameter(car, "RPM", rpm);
/// </code>
/// </example>
public static unsafe class Audio
{
    [DllImport("me.audio", EntryPoint = "meAudioPlay")]
    private static extern ulong NativePlay(void* host, int isServer, ulong audioEvent, float* position3, uint attach, float volume, float pitch,
                                           byte** names, float* values, int count);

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

    [DllImport("me.audio", EntryPoint = "meAudioSetParameter")]
    internal static extern void NativeSetParameter(ulong id, byte* name, float value, int immediate);

    [DllImport("me.audio", EntryPoint = "meAudioGetParameter")]
    internal static extern float NativeGetParameter(ulong id, byte* name);

    [DllImport("me.audio", EntryPoint = "meAudioTimelinePosition")]
    internal static extern float NativeTimelinePosition(ulong id);

    [DllImport("me.audio", EntryPoint = "meAudioSetGlobalParameter")]
    private static extern void NativeSetGlobalParameter(void* host, int isServer, byte* name, float value, int immediate);

    [DllImport("me.audio", EntryPoint = "meAudioGetGlobalParameter")]
    private static extern float NativeGetGlobalParameter(byte* name);

    [DllImport("me.audio", EntryPoint = "meAudioSetBusVolume")]
    private static extern void NativeSetBusVolume(void* host, int isServer, byte* bus, float volume);

    [DllImport("me.audio", EntryPoint = "meAudioGetBusVolume")]
    private static extern float NativeGetBusVolume(byte* bus);

    [DllImport("me.audio", EntryPoint = "meAudioStartSnapshot")]
    private static extern void NativeStartSnapshot(void* host, int isServer, byte* name, float intensity);

    [DllImport("me.audio", EntryPoint = "meAudioStopSnapshot")]
    private static extern void NativeStopSnapshot(void* host, int isServer, byte* name);

    [DllImport("me.audio", EntryPoint = "meAudioSnapshotIntensity")]
    private static extern float NativeSnapshotIntensity(byte* name);

    [DllImport("me.audio", EntryPoint = "meAudioEventInfo")]
    private static extern int NativeEventInfo(ulong audioEvent, int* loop, int* spatial);

    /// <summary>A zero-terminated UTF-8 copy of a string (freed by the caller with Marshal.FreeHGlobal).</summary>
    internal static byte* Utf8(string text)
    {
        int n = Encoding.UTF8.GetByteCount(text);
        byte* p = (byte*)Marshal.AllocHGlobal(n + 1);
        Encoding.UTF8.GetBytes(text, new Span<byte>(p, n));
        p[n] = 0;
        return p;
    }

    private static AudioInstance PlayNative(AssetRef audioEvent, Vector3? position, EntityId follow, float volume, float pitch,
                                            (string Name, float Value)[] parameters)
    {
        int count = parameters.Length;
        byte** names = stackalloc byte*[Math.Max(1, count)];
        float* values = stackalloc float[Math.Max(1, count)];
        try
        {
            for (int i = 0; i < count; i++)
            {
                names[i] = Utf8(parameters[i].Name);
                values[i] = parameters[i].Value;
            }
            float* xyz = stackalloc float[3];
            if (position is Vector3 p) { xyz[0] = p.X; xyz[1] = p.Y; xyz[2] = p.Z; }
            return new AudioInstance(NativePlay((void*)CurrentWorld.NativeHost, 0, audioEvent.Id, position.HasValue ? xyz : null, follow.Value,
                                                volume, pitch, names, values, count));
        }
        finally
        {
            for (int i = 0; i < count; i++) Marshal.FreeHGlobal((nint)names[i]);
        }
    }

    /// <summary>Plays an audio event once and forgets it. On a client it plays there; on the server it is sent
    /// to the players whose viewer (their character) is within <paramref name="range"/> of the position, and each
    /// of them plays it.</summary>
    /// <param name="audioEvent">An .audioevent (Audio/Events), e.g. <c>AudioEvents.Footsteps</c>.</param>
    /// <param name="position">Where it sounds (world space); null = at the listener, heard as 2D (UI). The server
    /// then sends it to every player.</param>
    /// <param name="volume">Multiplies the event's volume.</param>
    /// <param name="pitch">Multiplies the event's pitch.</param>
    /// <param name="range">Server only: meters around the position within which players get the sound.</param>
    /// <param name="parameters">Start values of the event's parameters: <c>("Size", 2f)</c>.</param>
    /// <returns>The sound (invalid on the server, or when nothing plays: a voice limit, the cooldown, no audio device).</returns>
    public static AudioInstance PlayOneShot(AssetRef audioEvent, Vector3? position = null, float volume = 1f, float pitch = 1f, float range = 60f,
                                            params (string Name, float Value)[] parameters)
    {
        if (!CurrentWorld.Exists || !audioEvent.IsValid) return default;
        if (CurrentWorld.IsServer)
        {
            SendFromServer(new AudioPlayMessage(audioEvent, position ?? Vector3.Zero, EntityId.None, volume, pitch, position.HasValue), position, range);
            return default;
        }
        return PlayNative(audioEvent, position, EntityId.None, volume, pitch, parameters);
    }

    /// <summary>Plays an audio event that follows an entity, e.g. an engine loop on a car or a voice line on a
    /// character. On a client keep the returned sound to change its parameters or stop it; it stops by itself
    /// when the entity goes away. On the server it is sent to the players that see the entity (one-shots:
    /// for loops use <see cref="Play(EntityId, AssetRef, float)"/>, which replicates).</summary>
    /// <param name="audioEvent">An .audioevent (Audio/Events).</param>
    /// <param name="follow">The entity it sounds from.</param>
    /// <param name="volume">Multiplies the event's volume.</param>
    /// <param name="pitch">Multiplies the event's pitch.</param>
    /// <param name="parameters">Start values of the event's parameters.</param>
    /// <returns>The sound (invalid on the server, or when nothing plays).</returns>
    public static AudioInstance Start(AssetRef audioEvent, EntityId follow, float volume = 1f, float pitch = 1f, params (string Name, float Value)[] parameters)
    {
        if (!CurrentWorld.Exists || !audioEvent.IsValid) return default;
        if (CurrentWorld.IsServer)
        {
            var state = CurrentWorld.Service<AudioServerState>();
            state.Net?.SendNearby(follow, new AudioPlayMessage(audioEvent, Vector3.Zero, follow, volume, pitch, true));
            return default;
        }
        return PlayNative(audioEvent, null, follow, volume, pitch, parameters);
    }

    private static void SendFromServer(AudioPlayMessage message, Vector3? position, float range)
    {
        var state = CurrentWorld.Service<AudioServerState>();
        if (state.Net is not { } net) return;
        if (position is not Vector3 at)
        {
            net.Broadcast(message);
            return;
        }
        var world = CurrentWorld.World;
        float range2 = range * range;
        foreach (var player in state.Players)
        {
            var viewer = net.ViewerOf(player);
            // players without a viewer see everything: they get every sound
            if (viewer.IsValid && world.IsAlive(viewer) && world.Has<Transform>(viewer) &&
                Vector3.DistanceSquared(world.Get<Transform>(viewer).Position, at) > range2)
                continue;
            net.Send(player, message);
        }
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

    /// <summary>Sets a parameter of an entity's emitter event (adds <see cref="AudioParameters"/> if needed): on
    /// the server it replicates. Up to <see cref="AudioParameters.Slots"/> names per entity.</summary>
    /// <param name="entity">The entity with the <see cref="AudioEmitter"/>.</param>
    /// <param name="name">The parameter's name, as in the event ("RPM").</param>
    /// <param name="value">The value.</param>
    /// <exception cref="InvalidOperationException">All slots are taken by other names.</exception>
    public static void SetParameter(EntityId entity, string name, float value)
    {
        var world = CurrentWorld.World;
        ref var p = ref world.Has<AudioParameters>(entity) ? ref world.Get<AudioParameters>(entity) : ref world.Add(entity, new AudioParameters());
        uint hash = AudioParameters.Hash(name);
        fixed (uint* names = &p.Name0)
        fixed (float* values = &p.Value0)
        {
            for (int i = 0; i < AudioParameters.Slots; i++)
                if (names[i] == hash) { if (values[i] != value) values[i] = value; return; }
            for (int i = 0; i < AudioParameters.Slots; i++)
                if (names[i] == 0) { names[i] = hash; values[i] = value; return; }
        }
        throw new InvalidOperationException($"entity {entity.Value} already has {AudioParameters.Slots} audio parameters; '{name}' does not fit");
    }

    /// <summary>Sets a global parameter (audio.project.json, or any name): every event that uses it follows (client).</summary>
    /// <param name="name">"TimeOfDay", "Health", ...</param>
    /// <param name="value">The value (clamped to its range).</param>
    /// <param name="immediate">True: no seek speed, the value jumps.</param>
    public static void SetGlobalParameter(string name, float value, bool immediate = false)
    {
        if (!CurrentWorld.Exists || CurrentWorld.IsServer) return;
        byte* n = Utf8(name);
        try { NativeSetGlobalParameter((void*)CurrentWorld.NativeHost, 0, n, value, immediate ? 1 : 0); }
        finally { Marshal.FreeHGlobal((nint)n); }
    }

    /// <summary>A global parameter's value now (seeking towards what was set).</summary>
    /// <param name="name">The parameter's name.</param>
    /// <returns>The value (0 when never set).</returns>
    public static float GetGlobalParameter(string name)
    {
        byte* n = Utf8(name);
        try { return NativeGetGlobalParameter(n); }
        finally { Marshal.FreeHGlobal((nint)n); }
    }

    /// <summary>Sets the volume of a bus of Audio/Mixer.json (client), e.g. from an options menu.</summary>
    /// <param name="bus">"Music", "SFX", ... or "Master".</param>
    /// <param name="volume">Linear: 1 = as designed, 0 = silent.</param>
    public static void SetBusVolume(string bus, float volume)
    {
        if (!CurrentWorld.Exists || CurrentWorld.IsServer) return;
        byte* n = Utf8(bus);
        try { NativeSetBusVolume((void*)CurrentWorld.NativeHost, 0, n, volume); }
        finally { Marshal.FreeHGlobal((nint)n); }
    }

    /// <summary>The volume set with <see cref="SetBusVolume"/> (1 when never set).</summary>
    /// <param name="bus">"Music", "SFX", ... or "Master".</param>
    /// <returns>The linear volume.</returns>
    public static float GetBusVolume(string bus)
    {
        byte* n = Utf8(bus);
        try { return NativeGetBusVolume(n); }
        finally { Marshal.FreeHGlobal((nint)n); }
    }

    /// <summary>Blends in a snapshot of Audio/Mixer.json (client): its bus volumes and filters, over its fade-in.</summary>
    /// <param name="name">"Underwater", "Pause", ...</param>
    /// <param name="intensity">0..1: how much of it (e.g. how deep under water).</param>
    public static void StartSnapshot(string name, float intensity = 1f)
    {
        if (!CurrentWorld.Exists || CurrentWorld.IsServer) return;
        byte* n = Utf8(name);
        try { NativeStartSnapshot((void*)CurrentWorld.NativeHost, 0, n, intensity); }
        finally { Marshal.FreeHGlobal((nint)n); }
    }

    /// <summary>Blends a snapshot out over its fade-out.</summary>
    /// <param name="name">The snapshot.</param>
    public static void StopSnapshot(string name)
    {
        if (!CurrentWorld.Exists || CurrentWorld.IsServer) return;
        byte* n = Utf8(name);
        try { NativeStopSnapshot((void*)CurrentWorld.NativeHost, 0, n); }
        finally { Marshal.FreeHGlobal((nint)n); }
    }

    /// <summary>How much of a snapshot is in the mix now (0 = off, 1 = full).</summary>
    /// <param name="name">The snapshot.</param>
    /// <returns>Its intensity.</returns>
    public static float SnapshotIntensity(string name)
    {
        byte* n = Utf8(name);
        try { return NativeSnapshotIntensity(n); }
        finally { Marshal.FreeHGlobal((nint)n); }
    }

    /// <summary>True if the asset is an audio event that plays until stopped (a loop region or a looping
    /// instrument). Works on clients (the server has no Audio/ folder).</summary>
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
    /// <summary>Where its playhead is on the event's timeline, in seconds (-1 when it is not playing).</summary>
    public float TimelinePosition => Id != 0 ? Audio.NativeTimelinePosition(Id) : -1f;

    /// <summary>Stops it with the event's fade-out.</summary>
    /// <param name="immediate">True: at once, without the fade.</param>
    public void Stop(bool immediate = false) { if (Id != 0) Audio.NativeStop(Id, immediate ? 1 : 0); }
    /// <summary>Lets it end: the playhead leaves the loop region, looping instruments end after this round.</summary>
    public void Release() { if (Id != 0) Audio.NativeRelease(Id); }
    /// <summary>Multiplies the event's volume (linear).</summary>
    /// <param name="volume">1 = as designed.</param>
    public void SetVolume(float volume) { if (Id != 0) Audio.NativeSetVolume(Id, volume); }
    /// <summary>Multiplies the event's pitch.</summary>
    /// <param name="pitch">1 = as designed, 2 = an octave up.</param>
    public void SetPitch(float pitch) { if (Id != 0) Audio.NativeSetPitch(Id, pitch); }

    /// <summary>Sets one of the event's parameters (or a global one of that name): automation and trigger
    /// conditions follow, with the parameter's seek speed.</summary>
    /// <param name="name">The parameter's name, as in the event ("RPM").</param>
    /// <param name="value">The value (clamped to its range).</param>
    /// <param name="immediate">True: no seek speed, the value jumps.</param>
    public unsafe void SetParameter(string name, float value, bool immediate = false)
    {
        if (Id == 0) return;
        byte* n = Audio.Utf8(name);
        try { Audio.NativeSetParameter(Id, n, value, immediate ? 1 : 0); }
        finally { Marshal.FreeHGlobal((nint)n); }
    }

    /// <summary>A parameter's value now (seeking towards what was set).</summary>
    /// <param name="name">The parameter's name.</param>
    /// <returns>The value.</returns>
    public unsafe float GetParameter(string name)
    {
        if (Id == 0) return 0f;
        byte* n = Audio.Utf8(name);
        try { return Audio.NativeGetParameter(Id, n); }
        finally { Marshal.FreeHGlobal((nint)n); }
    }

    /// <summary>Moves a sound that does not follow an entity.</summary>
    /// <param name="position">World position.</param>
    public unsafe void SetPosition(Vector3 position)
    {
        if (Id == 0) return;
        float* xyz = stackalloc float[3] { position.X, position.Y, position.Z };
        Audio.NativeSetPosition(Id, xyz);
    }
}
