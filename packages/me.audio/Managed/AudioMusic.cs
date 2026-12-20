using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>Where a musical jump lands in time (transitions, stingers, the music player).</summary>
public enum Quantize
{
    /// <summary>At once (after the next mixing block).</summary>
    Now = 0,
    /// <summary>On the next beat.</summary>
    Beat = 1,
    /// <summary>On the next bar line.</summary>
    Bar = 2,
    /// <summary>At the end of the section the playhead is in.</summary>
    SectionEnd = 3,
    /// <summary>On the next marker.</summary>
    Marker = 4,
}

/// <summary>Where a playing music event is (<see cref="AudioInstance.Music"/>).</summary>
/// <param name="Timeline">Seconds on the event's timeline.</param>
/// <param name="Tempo">Beats per minute (0: the event has no tempo).</param>
/// <param name="Bar">The bar, from 0.</param>
/// <param name="Beat">The beat in the bar, from 0.</param>
/// <param name="BeatsPerBar">The meter's beats per bar (4 in 4/4).</param>
/// <param name="BeatNote">The meter's beat note (4 in 4/4, 8 in 6/8).</param>
/// <param name="BarPhase">How far through the bar it is, 0..1.</param>
/// <param name="Section">The section it is in ("" outside every section).</param>
/// <param name="SectionTime">Seconds since that section's start.</param>
public readonly record struct AudioMusicPosition(double Timeline, double Tempo, int Bar, int Beat, int BeatsPerBar, int BeatNote, double BarPhase,
                                                 string Section, double SectionTime);

/// <summary>A beat of a playing music event (an event with a tempo), on the client's EventBus every frame. For a
/// rhythm game: <see cref="AudioTime"/> is when the beat is mixed (compare with <see cref="Audio.Time"/>); it is heard
/// <see cref="Latency"/> seconds later.</summary>
/// <example>
/// <code>
/// [Handler]
/// void OnBeat(in AudioBeat e)
/// {
///     if (e.Beat == 0) Pulse(); // the first beat of every bar
/// }
/// </code>
/// </example>
[Event("MultiEngine.AudioBeat")]
public partial struct AudioBeat : IEvent
{
    /// <summary>The sound (<see cref="AudioInstance.Id"/>).</summary>
    public ulong Instance;
    /// <summary>The bar, from 0.</summary>
    public int Bar;
    /// <summary>The beat in the bar, from 0.</summary>
    public int Beat;
    /// <summary>Engine seconds when it is mixed (<see cref="Audio.Time"/>).</summary>
    public double AudioTime;
    /// <summary>Seconds from mixing to hearing (the output device's buffer).</summary>
    public float Latency;
    /// <summary>Not used for beats.</summary>
    public FixedString64 Name;
}

/// <summary>A bar line of a playing music event, on the client's EventBus (a beat with <c>Beat == 0</c> comes too).</summary>
[Event("MultiEngine.AudioBar")]
public partial struct AudioBar : IEvent
{
    /// <summary>The sound (<see cref="AudioInstance.Id"/>).</summary>
    public ulong Instance;
    /// <summary>The bar that begins, from 0.</summary>
    public int Bar;
    /// <summary>Always 0.</summary>
    public int Beat;
    /// <summary>Engine seconds when it is mixed (<see cref="Audio.Time"/>).</summary>
    public double AudioTime;
    /// <summary>Seconds from mixing to hearing.</summary>
    public float Latency;
    /// <summary>Not used for bars.</summary>
    public FixedString64 Name;
}

/// <summary>The playhead of a playing event passed one of its markers (set in the Audio Designer), on the client's
/// EventBus.</summary>
[Event("MultiEngine.AudioMarker")]
public partial struct AudioMarker : IEvent
{
    /// <summary>The sound (<see cref="AudioInstance.Id"/>).</summary>
    public ulong Instance;
    /// <summary>The bar it is in (0 without a tempo).</summary>
    public int Bar;
    /// <summary>The beat it is on (0 without a tempo).</summary>
    public int Beat;
    /// <summary>Engine seconds when it is mixed.</summary>
    public double AudioTime;
    /// <summary>Seconds from mixing to hearing.</summary>
    public float Latency;
    /// <summary>The marker's name.</summary>
    public FixedString64 Name;
}

/// <summary>A playing event entered another section (by its loop, a transition or playing on), on the client's
/// EventBus.</summary>
[Event("MultiEngine.AudioSectionChanged")]
public partial struct AudioSectionChanged : IEvent
{
    /// <summary>The sound (<see cref="AudioInstance.Id"/>).</summary>
    public ulong Instance;
    /// <summary>The bar it begins in.</summary>
    public int Bar;
    /// <summary>The beat it begins on.</summary>
    public int Beat;
    /// <summary>Engine seconds when it is mixed.</summary>
    public double AudioTime;
    /// <summary>Seconds from mixing to hearing.</summary>
    public float Latency;
    /// <summary>The section's name.</summary>
    public FixedString64 Name;
}

/// <summary>
/// The music player (client): one piece of music per channel ("Music" unless you name another). Playing another
/// piece crossfades from the one that plays, at once or on its next beat or bar, so a menu theme turns into the
/// level's music on the beat. For music inside one event (sections and transitions) use
/// <see cref="AudioInstance.TransitionTo"/> instead.
/// </summary>
/// <example>
/// <code>
/// AudioMusic.Play(AudioEvents.Music.Town);                                   // crossfades over 2 s
/// AudioMusic.Play(AudioEvents.Music.Battle, crossfade: 0.5f, on: Quantize.Bar); // on the town theme's next bar
/// AudioMusic.Stop(fade: 3f);
/// </code>
/// </example>
public static unsafe class AudioMusic
{
    [DllImport("me.audio", EntryPoint = "meAudioMusicPlay")]
    private static extern ulong NativePlay(void* host, int isServer, byte* channel, ulong audioEvent, float crossfade, int quantize);
    [DllImport("me.audio", EntryPoint = "meAudioMusicStop")]
    private static extern void NativeStop(void* host, int isServer, byte* channel, float fade);
    [DllImport("me.audio", EntryPoint = "meAudioMusicCurrent")]
    private static extern ulong NativeCurrent(void* host, int isServer, byte* channel);

    /// <summary>Plays a piece on a channel, crossfading from the one there.</summary>
    /// <param name="music">An .audioevent.</param>
    /// <param name="crossfade">Seconds both pieces take to cross.</param>
    /// <param name="on">Null: at once; else on the playing piece's next beat, bar, ... (it needs a tempo).</param>
    /// <param name="channel">Which channel ("Music"; another for a second layer, e.g. "Ambience").</param>
    /// <returns>The new piece (invalid on the server or when nothing plays).</returns>
    public static AudioInstance Play(AssetRef music, float crossfade = 2f, Quantize? on = null, string channel = "Music")
    {
        if (!CurrentWorld.Exists || CurrentWorld.IsServer) return default;
        byte* c = Audio.Utf8(channel);
        try { return new AudioInstance(NativePlay((void*)CurrentWorld.NativeHost, 0, c, music.Id, crossfade, on.HasValue ? (int)on.Value : -1)); }
        finally { Marshal.FreeHGlobal((nint)c); }
    }

    /// <summary>Fades out what plays on a channel.</summary>
    /// <param name="fade">Seconds of the fade.</param>
    /// <param name="channel">Which channel.</param>
    public static void Stop(float fade = 2f, string channel = "Music")
    {
        if (!CurrentWorld.Exists || CurrentWorld.IsServer) return;
        byte* c = Audio.Utf8(channel);
        try { NativeStop((void*)CurrentWorld.NativeHost, 0, c, fade); }
        finally { Marshal.FreeHGlobal((nint)c); }
    }

    /// <summary>What plays on a channel (invalid when nothing does).</summary>
    /// <param name="channel">Which channel.</param>
    /// <returns>The piece.</returns>
    public static AudioInstance Current(string channel = "Music")
    {
        if (!CurrentWorld.Exists || CurrentWorld.IsServer) return default;
        byte* c = Audio.Utf8(channel);
        try { return new AudioInstance(NativeCurrent((void*)CurrentWorld.NativeHost, 0, c)); }
        finally { Marshal.FreeHGlobal((nint)c); }
    }
}

// The native side of the music API (the clock, transitions, stingers, labeled parameters).
internal static unsafe class AudioMusicNative
{
    [DllImport("me.audio", EntryPoint = "meAudioTransitionTo")]
    internal static extern int TransitionTo(ulong id, byte* target, int quantize);
    [DllImport("me.audio", EntryPoint = "meAudioMusicPosition")]
    internal static extern int MusicPosition(ulong id, double* out8, byte* section, int size);
    [DllImport("me.audio", EntryPoint = "meAudioPlayStinger")]
    internal static extern ulong PlayStinger(void* host, int isServer, ulong music, ulong audioEvent, int quantize, float volume);
    [DllImport("me.audio", EntryPoint = "meAudioSetParameterLabel")]
    internal static extern int SetParameterLabel(ulong id, byte* name, byte* label, int immediate);
    [DllImport("me.audio", EntryPoint = "meAudioTime")]
    internal static extern double Time();
    [DllImport("me.audio", EntryPoint = "meAudioOutputLatency")]
    internal static extern double OutputLatency();

    internal static AudioMusicPosition? Position(ulong id)
    {
        double* v = stackalloc double[8];
        byte* section = stackalloc byte[128];
        if (MusicPosition(id, v, section, 128) == 0) return null;
        int n = 0;
        while (n < 127 && section[n] != 0) n++;
        return new AudioMusicPosition(v[0], v[1], (int)v[2], (int)v[3], (int)v[4], (int)v[5], v[6], Encoding.UTF8.GetString(section, n), v[7]);
    }
}
