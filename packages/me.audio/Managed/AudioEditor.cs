using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;

namespace MultiEngine.Editor;

/// <summary>A note of a pattern: its key (MIDI number, 60 = middle C, 69 = A4), where it starts and how long it is in
/// beats from the pattern's start, and its velocity (1..127).</summary>
/// <param name="Key">The MIDI key.</param>
/// <param name="Start">Beats from the pattern's start.</param>
/// <param name="Length">Beats.</param>
/// <param name="Velocity">1..127.</param>
public readonly record struct AudioNote(int Key, float Start, float Length, int Velocity = 100);

/// <summary>What an audio event sounds like, in numbers (<see cref="AudioDesign.Render"/>).</summary>
/// <param name="Seconds">The length of the render.</param>
/// <param name="PeakDb">The highest sample (dBFS).</param>
/// <param name="TruePeakDb">The highest point between samples (dBTP).</param>
/// <param name="Lufs">Integrated loudness (LUFS; -70 is silence).</param>
/// <param name="ShortTermMaxLufs">The loudest 3 seconds (LUFS).</param>
/// <param name="BandsDb">The level in octave bands, "31.5Hz" .. "16kHz" (dBFS RMS).</param>
/// <param name="File">The file written, or null.</param>
public sealed record AudioRenderInfo(double Seconds, double PeakDb, double TruePeakDb, double Lufs, double ShortTermMaxLufs,
                                     IReadOnlyDictionary<string, double> BandsDb, string? File);

/// <summary>What a sound is like, in numbers (<see cref="AudioDesign.Analyze"/>, <see cref="AudioDesign.WriteSoundGraph"/>).</summary>
/// <param name="Seconds">Its length.</param>
/// <param name="PeakDb">The highest sample (dBFS).</param>
/// <param name="Loudness">Integrated loudness (LUFS).</param>
/// <param name="Attack">Seconds to its loudest moment.</param>
/// <param name="Decay">Seconds from there until it is 20 dB quieter.</param>
/// <param name="Brightness">Where the middle of its spectrum is (Hz).</param>
/// <param name="Pitch">Its fundamental (Hz), 0 for noise.</param>
/// <param name="Noisiness">0 a tone .. 1 noise.</param>
/// <param name="Problems">What is wrong with the graph that made it, "node: problem" (empty for a sound file).</param>
public sealed record AudioSoundInfo(double Seconds, double PeakDb, double Loudness, double Attack, double Decay, double Brightness, double Pitch,
                                    double Noisiness, IReadOnlyList<string> Problems);

/// <summary>An effect, instrument or modulator registered now (<see cref="AudioDesign.Plugins"/>).</summary>
/// <param name="Id">What an event's chain or instrument names ("me.compressor").</param>
/// <param name="Name">Its English name.</param>
/// <param name="Kind">"effect", "instrument" or "modulator".</param>
/// <param name="Category">"Dynamics", "Filter", "Space", ...</param>
/// <param name="Description">One line on what it does.</param>
/// <param name="Parameters">Its parameters' ids.</param>
public sealed record AudioPluginInfo(string Id, string Name, string Kind, string Category, string Description, IReadOnlyList<string> Parameters);

/// <summary>
/// Audio events (.audioevent), their renders and the mixer for editor code: what the Audio Designer and the Audio
/// Mixer do, from C# (a generator of variations, an import pipeline, an <see cref="EditorToolAttribute"/> tool).
/// Each call writes the file; open windows show the change and the next play hears it. The keys are those of the
/// file (the audio_event tool of AI assistants takes the same). Editor only.
/// </summary>
/// <example>
/// <code>
/// // a bass line on a synthesizer, with a compressor, and what it sounds like
/// const string song = "Audio/Events/Groove.audioevent";
/// AudioDesign.Write(song, new JsonObject { ["tempo"] = 120, ["spatial"] = false });
/// AudioDesign.AddInstrumentTrack(song, "Bass", "me.synth", new() { ["mono"] = 1, ["cutoff"] = 600 });
/// AudioDesign.SetPattern(song, "Bass", 4f, new[] { new AudioNote(36, 0, 0.5f), new AudioNote(43, 2, 0.5f) });
/// AudioDesign.AddEffect(song, "Bass", "me.compressor", new() { ["threshold"] = -18 });
/// var heard = AudioDesign.Render(song, seconds: 8);
/// Log.Info($"{heard.Lufs:F1} LUFS, true peak {heard.TruePeakDb:F1} dBTP");
/// </code>
/// </example>
public static class AudioDesign
{
    /// <summary>The event as its file holds it (JSON: tracks, clips, chains, modulations, tempo, sections, patterns...).</summary>
    /// <param name="path">The .audioevent, relative to the project ("Audio/Events/Battle.audioevent").</param>
    public static JsonObject Read(string path) => AudioEditorNative.Call("audio_event", new JsonObject { ["path"] = path }) as JsonObject ?? new JsonObject();

    /// <summary>Creates the event or changes it: the given top-level keys replace the file's (a missing file is made).</summary>
    /// <param name="path">The .audioevent under Audio/.</param>
    /// <param name="settings">Keys of the event, e.g. { "tempo": 120, "bus": "Music", "tracks": [...] }.</param>
    /// <returns>The event as written, with its asset id and what a build bakes of it.</returns>
    public static JsonObject Write(string path, JsonObject settings) =>
        AudioEditorNative.Call("audio_event", new JsonObject { ["path"] = path, ["settings"] = settings }) as JsonObject ?? new JsonObject();

    /// <summary>Adds an audio track with one clip of a sound.</summary>
    /// <param name="path">The .audioevent.</param>
    /// <param name="track">The new track's name.</param>
    /// <param name="sound">A sound file under Audio/ ("Audio/Sources/step1.wav").</param>
    /// <param name="start">Seconds on the timeline.</param>
    /// <param name="length">Seconds (0: the sound's length).</param>
    public static void AddAudioTrack(string path, string track, string sound, float start = 0f, float length = 0f)
    {
        var tracks = Tracks(path);
        tracks.Add(new JsonObject
        {
            ["name"] = track,
            ["clips"] = new JsonArray(new JsonObject { ["start"] = start, ["length"] = length, ["sounds"] = new JsonArray(new JsonObject { ["source"] = sound }) }),
        });
        Write(path, new JsonObject { ["tracks"] = tracks });
    }

    /// <summary>Adds an instrument track (a plugin of kind instrument: "me.synth", "me.sampler", or a package's).</summary>
    /// <param name="path">The .audioevent.</param>
    /// <param name="track">The new track's name.</param>
    /// <param name="instrument">The instrument's plugin id.</param>
    /// <param name="parameters">Values of its parameters by id (others: their defaults).</param>
    public static void AddInstrumentTrack(string path, string track, string instrument, Dictionary<string, float>? parameters = null)
    {
        var tracks = Tracks(path);
        tracks.Add(new JsonObject { ["name"] = track, ["clips"] = new JsonArray(), ["instrument"] = Element("inst", instrument, parameters) });
        Write(path, new JsonObject { ["tracks"] = tracks });
    }

    /// <summary>Gives an instrument track's notes: one pattern (made or replaced, named after the track) played by one
    /// clip from 0 over `seconds` (the pattern repeats; 0 = one round).</summary>
    /// <param name="path">The .audioevent.</param>
    /// <param name="track">An instrument track's name.</param>
    /// <param name="lengthBeats">The pattern's length in beats.</param>
    /// <param name="notes">Its notes.</param>
    /// <param name="seconds">How long the clip plays it.</param>
    public static void SetPattern(string path, string track, float lengthBeats, IReadOnlyList<AudioNote> notes, float seconds = 0f)
    {
        var ev = Read(path);
        var tracks = ev["tracks"] as JsonArray ?? new JsonArray();
        var t = Find(tracks, track);
        string id = "p" + track.ToLowerInvariant().Replace(' ', '-');
        var noteArray = new JsonArray();
        foreach (var n in notes) noteArray.Add(new JsonArray(n.Key, n.Start, n.Length, n.Velocity));
        var patterns = ev["patterns"] as JsonArray ?? new JsonArray();
        for (int i = patterns.Count - 1; i >= 0; i--)
            if ((string?)patterns[i]?["id"] == id) patterns.RemoveAt(i);
        patterns.Add(new JsonObject { ["id"] = id, ["name"] = track, ["length"] = lengthBeats, ["notes"] = noteArray });
        t["clips"] = new JsonArray(new JsonObject { ["start"] = 0, ["length"] = seconds, ["pattern"] = id });
        Write(path, new JsonObject { ["tracks"] = tracks.DeepClone(), ["patterns"] = patterns.DeepClone() });
    }

    /// <summary>Adds an effect at the end of a track's chain, or of the event's (track null).</summary>
    /// <param name="path">The .audioevent.</param>
    /// <param name="track">A track's name, or null for the event's chain.</param>
    /// <param name="plugin">The effect's id ("me.eq", "me.compressor", ...; see <see cref="Plugins"/>).</param>
    /// <param name="parameters">Values by parameter id.</param>
    /// <returns>The element's id in the chain (what modulation targets and snapshots name).</returns>
    public static string AddEffect(string path, string? track, string plugin, Dictionary<string, float>? parameters = null)
    {
        var ev = Read(path);
        JsonArray chain;
        JsonArray? tracks = null;
        if (track == null) chain = ev["chain"] as JsonArray ?? new JsonArray();
        else
        {
            tracks = ev["tracks"] as JsonArray ?? new JsonArray();
            var t = Find(tracks, track);
            chain = t["chain"] as JsonArray ?? new JsonArray();
            t["chain"] = chain;
        }
        int n = 1;
        while (chain.Any(e => (string?)e?["id"] == "fx" + n)) n++;
        string id = "fx" + n;
        chain.Add(Element(id, plugin, parameters));
        if (track == null) Write(path, new JsonObject { ["chain"] = chain.DeepClone() });
        else Write(path, new JsonObject { ["tracks"] = tracks!.DeepClone() });
        return id;
    }

    /// <summary>Renders the event offline (2D, the same every time) and tells what it sounds like.</summary>
    /// <param name="path">The .audioevent.</param>
    /// <param name="parameters">Values of its parameters.</param>
    /// <param name="seconds">How long at most.</param>
    /// <param name="file">Also write it (.wav or .ogg inside the project), or null.</param>
    public static AudioRenderInfo Render(string path, Dictionary<string, float>? parameters = null, float seconds = 30f, string? file = null)
    {
        var args = new JsonObject { ["path"] = path, ["seconds"] = seconds };
        if (parameters != null)
        {
            var p = new JsonObject();
            foreach (var (k, v) in parameters) p[k] = v;
            args["parameters"] = p;
        }
        if (file != null) args["file"] = file;
        var r = AudioEditorNative.Call("audio_render", args);
        var bands = new Dictionary<string, double>();
        if (r?["bandsDb"] is JsonObject b)
            foreach (var (k, v) in b) bands[k] = (double?)v ?? -120;
        return new AudioRenderInfo((double?)r?["seconds"] ?? 0, (double?)r?["peakDb"] ?? -120, (double?)r?["truePeakDb"] ?? -120, (double?)r?["lufs"] ?? -70,
                                   (double?)r?["shortTermMaxLufs"] ?? -70, bands, (string?)r?["file"]);
    }

    /// <summary>A sound graph (.soundgraph: a sound made from nodes) as its file holds it.</summary>
    /// <param name="path">The .soundgraph ("Audio/Sources/Laser.soundgraph").</param>
    public static JsonObject ReadSoundGraph(string path) =>
        AudioEditorNative.Call("audio_sound_graph", new JsonObject { ["path"] = path })?["graph"]?.DeepClone() as JsonObject ?? new JsonObject();

    /// <summary>Creates a sound graph or changes it, and tells what it sounds like now. The file is used like any sound: as a clip's
    /// sound, or on the keys of an instrument track ("me.soundgraph").</summary>
    /// <param name="path">The .soundgraph under Audio/.</param>
    /// <param name="graph">Keys of the graph to replace ("nodes", "length", "seed", "loop"...), or null.</param>
    /// <param name="preset">A ready-made graph to start from (<see cref="SoundGraphPresets"/>), or null.</param>
    /// <param name="values">Single values: "osc1.freq", or a key of the graph ("length").</param>
    /// <example>
    /// <code>
    /// // five takes of one footstep, each with noise of its own
    /// for (int take = 1; take &lt;= 5; take++)
    ///     AudioDesign.WriteSoundGraph($"Audio/Sources/Step{take}.soundgraph", preset: "Footstep on gravel", values: new() { ["seed"] = take });
    /// </code>
    /// </example>
    public static AudioSoundInfo WriteSoundGraph(string path, JsonObject? graph = null, string? preset = null, Dictionary<string, float>? values = null)
    {
        var args = new JsonObject { ["path"] = path };
        if (graph != null) args["graph"] = graph.DeepClone();
        if (preset != null) args["preset"] = preset;
        if (values != null)
        {
            var set = new JsonObject();
            foreach (var (k, v) in values) set[k] = v;
            args["set"] = set;
        }
        var r = AudioEditorNative.Call("audio_sound_graph", args);
        var problems = new List<string>();
        if (r?["problems"] is JsonArray a)
            foreach (var p in a) problems.Add((string?)p?["node"] + ": " + (string?)p?["problem"]);
        return SoundInfo(r?["sounds"], problems);
    }

    /// <summary>The names of the ready-made sound graphs ("Laser", "Kick", "Wind"...).</summary>
    public static IReadOnlyList<string> SoundGraphPresets()
    {
        var names = new List<string>();
        if (AudioEditorNative.Call("audio_sound_nodes", new JsonObject())?["presets"] is JsonObject categories)
            foreach (var (_, list) in categories)
                if (list is JsonArray a)
                    foreach (var name in a) names.Add((string?)name ?? "");
        return names;
    }

    /// <summary>What a sound file or a sound graph sounds like, in numbers.</summary>
    /// <param name="path">A sound of the project.</param>
    public static AudioSoundInfo Analyze(string path) =>
        SoundInfo(AudioEditorNative.Call("audio_analyze", new JsonObject { ["path"] = path }), Array.Empty<string>());

    private static AudioSoundInfo SoundInfo(JsonNode? s, IReadOnlyList<string> problems) =>
        new((double?)s?["seconds"] ?? 0, (double?)s?["peakDb"] ?? -120, (double?)s?["loudnessLufs"] ?? -120, (double?)s?["attackSeconds"] ?? 0, (double?)s?["decay20dBSeconds"] ?? 0,
            (double?)s?["brightnessHz"] ?? 0, (double?)s?["pitchHz"] ?? 0, (double?)s?["noisiness"] ?? 0, problems);

    /// <summary>The effects, instruments and modulators registered now (built-in, me.audio.music's, project packages').</summary>
    public static IReadOnlyList<AudioPluginInfo> Plugins()
    {
        var list = new List<AudioPluginInfo>();
        if (AudioEditorNative.Call("audio_plugins", new JsonObject())?["plugins"] is JsonArray a)
            foreach (var p in a)
            {
                var ids = new List<string>();
                if (p?["parameterIds"] is JsonArray pa)
                    foreach (var id in pa) ids.Add((string?)id ?? "");
                list.Add(new AudioPluginInfo((string?)p?["id"] ?? "", (string?)p?["name"] ?? "", (string?)p?["kind"] ?? "", (string?)p?["category"] ?? "",
                                             (string?)p?["description"] ?? "", ids));
            }
        return list;
    }

    /// <summary>Audio/Mixer.json: reads it, or replaces the given top-level keys (buses, masterChain, snapshots, ...).</summary>
    /// <param name="changes">Keys to replace, or null to only read.</param>
    /// <returns>The mixer as the file holds it.</returns>
    public static JsonObject Mixer(JsonObject? changes = null)
    {
        var args = new JsonObject();
        if (changes != null) args["mixer"] = changes;
        return AudioEditorNative.Call("audio_mixer", args)?["mixer"] as JsonObject ?? new JsonObject();
    }

    private static JsonArray Tracks(string path) => (Read(path)["tracks"] as JsonArray)?.DeepClone() as JsonArray ?? new JsonArray();

    private static JsonObject Find(JsonArray tracks, string name)
    {
        foreach (var t in tracks)
            if (t is JsonObject o && ((string?)o["name"] == name || (string?)o["id"] == name)) return o;
        throw new ArgumentException("No track '" + name + "' in the event.");
    }

    private static JsonObject Element(string id, string plugin, Dictionary<string, float>? parameters)
    {
        var p = new JsonObject();
        if (parameters != null)
            foreach (var (k, v) in parameters) p[k] = v;
        return new JsonObject { ["id"] = id, ["plugin"] = plugin, ["params"] = p };
    }
}

internal static unsafe class AudioEditorNative
{
    [DllImport("me.audio.editor", EntryPoint = "meAudioEditorCall")]
    private static extern byte* NativeCall(byte* tool, byte* arguments);

    public static JsonNode? Call(string tool, JsonObject arguments)
    {
        if (!EditorApplication.IsEditor) throw new InvalidOperationException("Audio editing works in the Multi Engine editor only.");
        byte[] t = Encoding.UTF8.GetBytes(tool + "\0"), a = Encoding.UTF8.GetBytes(arguments.ToJsonString() + "\0");
        string answer;
        fixed (byte* tp = t)
        fixed (byte* ap = a)
            answer = Marshal.PtrToStringUTF8((IntPtr)NativeCall(tp, ap)) ?? "{}";
        var j = JsonNode.Parse(answer);
        if ((bool?)j?["ok"] != true) throw new InvalidOperationException(tool + ": " + ((string?)j?["error"] ?? "failed"));
        return j?["result"];
    }
}
