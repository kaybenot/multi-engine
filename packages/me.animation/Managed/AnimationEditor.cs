using System.Numerics;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;

namespace MultiEngine.Editor;

/// <summary>A key of an animation curve: a time in seconds and a value.</summary>
/// <param name="Time">Seconds from the clip's start.</param>
/// <param name="Value">The value (degrees for rotations, meters for positions).</param>
public readonly record struct ClipKey(float Time, float Value);

/// <summary>Which part of a bone's transform a track animates.</summary>
public enum BoneChannel
{
    /// <summary>The position relative to the parent bone (meters).</summary>
    Position,
    /// <summary>The rotation relative to the parent bone (Euler degrees: x pitch, y yaw, z roll).</summary>
    Rotation,
    /// <summary>The scale.</summary>
    Scale,
}

/// <summary>What an animation clip (.clip) holds, as <see cref="AnimationClips.Read"/> returns it.</summary>
/// <param name="Name">The clip's name.</param>
/// <param name="Length">Seconds.</param>
/// <param name="Loop">Whether it repeats.</param>
/// <param name="Additive">Whether its bones are compiled as changes from a reference pose (additive layers).</param>
/// <param name="Tracks">The tracks' names ("Hips.rotation", "Door/Transform.rotation").</param>
/// <param name="Events">The events: name and time in seconds.</param>
public sealed record ClipInfo(string Name, float Length, bool Loop, bool Additive, IReadOnlyList<string> Tracks, IReadOnlyList<(string Name, float Time)> Events);

/// <summary>How <see cref="Retargeting.Retarget"/> matches the bones of two skeletons.</summary>
public enum RetargetMode
{
    /// <summary>People: the humanoid bones found by name on both (Mixamo, UE Mannequin, Rigify, VRM, CMU BVH), rest poses
    /// aligned so a T-pose and an A-pose agree, the hips scaled by the legs' length.</summary>
    Humanoid,
    /// <summary>The same bone names after normalizing (prefixes, sides): skeletons that differ only in naming.</summary>
    Names,
    /// <summary>Chains of bones (any creature): set them up in the Retarget window or a .retarget profile.</summary>
    Chains,
}

/// <summary>
/// Animation clips (.clip files) for editor code: create them, key bones and component fields, add events, read
/// them back and thin their keys - what the Animation window does, from C# (an import pipeline, a generator, an
/// <see cref="EditorToolAttribute"/> tool). Each call writes the file; the editor compiles it and every open
/// window shows the change. Editor only.
/// </summary>
/// <example>
/// <code>
/// // a door that opens 90 degrees in 1.5 s, with a gameplay event at the end
/// AnimationClips.Create("Assets/Animations/DoorOpen.clip", length: 1.5f, loop: false);
/// AnimationClips.SetFieldKeys("Assets/Animations/DoorOpen.clip", door, "MultiEngine.Transform", "rotation",
///     new[] { new ClipKey(0, 0), new ClipKey(1.5f, 90) }, axis: 1);
/// AnimationClips.AddEvent("Assets/Animations/DoorOpen.clip", "Opened", 1.5f);
/// </code>
/// </example>
public static class AnimationClips
{
    /// <summary>Creates a clip (or resets the length and looping of one that is there; its keys stay).</summary>
    /// <param name="path">The file, relative to the project ("Assets/Animations/Wave.clip").</param>
    /// <param name="length">Seconds.</param>
    /// <param name="loop">Whether it repeats.</param>
    /// <param name="additive">Whether its bones are compiled as changes from its first frame (for additive Animator layers).</param>
    public static ClipInfo Create(string path, float length, bool loop = true, bool additive = false)
    {
        AnimationEditorNative.Call("animation_clip", new JsonObject { ["path"] = path, ["length"] = length, ["loop"] = loop, ["additive"] = additive });
        return Read(path);
    }

    /// <summary>Sets the keys of a bone's channel (the track is replaced).</summary>
    /// <param name="path">The .clip.</param>
    /// <param name="bone">The bone's name in the model.</param>
    /// <param name="channel">Position, rotation (Euler degrees) or scale.</param>
    /// <param name="keys">Per key: the time and the value of each axis (x, y, z).</param>
    public static void SetBoneKeys(string path, string bone, BoneChannel channel, IReadOnlyList<(float Time, Vector3 Value)> keys)
    {
        var curves = new JsonArray();
        for (int axis = 0; axis < 3; axis++)
        {
            var curve = new JsonArray();
            foreach (var (time, value) in keys) curve.Add(new JsonArray(time, axis == 0 ? value.X : axis == 1 ? value.Y : value.Z));
            curves.Add(curve);
        }
        var track = new JsonObject { ["bone"] = bone, ["property"] = channel.ToString().ToLowerInvariant(), ["curves"] = curves };
        AnimationEditorNative.Call("animation_clip", new JsonObject { ["path"] = path, ["addTracks"] = new JsonArray(track) });
    }

    /// <summary>Sets the keys of a component field of an entity of the open scene (the clip's entity or a part of its tree; a
    /// part gets an <see cref="AnimationTarget"/>). The track is replaced.</summary>
    /// <param name="path">The .clip.</param>
    /// <param name="entity">The entity that plays the clip (the root of the tree).</param>
    /// <param name="component">The component ("MultiEngine.Transform", a game component's name).</param>
    /// <param name="field">The field ("rotation", "intensity").</param>
    /// <param name="keys">The keys (rotations in degrees).</param>
    /// <param name="axis">One axis of a vector or rotation field (0 x, 1 y, 2 z), -1 for a number.</param>
    /// <param name="part">The name of the part of the tree whose field it is (null: the entity itself).</param>
    public static void SetFieldKeys(string path, EntityId entity, string component, string field, IReadOnlyList<ClipKey> keys, int axis = -1, string? part = null)
    {
        var curve = new JsonArray();
        foreach (var k in keys) curve.Add(new JsonArray(k.Time, k.Value));
        var track = new JsonObject { ["component"] = component, ["field"] = field, ["curves"] = new JsonArray(curve) };
        if (axis >= 0) track["axis"] = axis;
        if (part != null) track["part"] = part;
        else track["target"] = "self";
        AnimationEditorNative.Call("animation_clip", new JsonObject { ["path"] = path, ["entity"] = entity.Value, ["addTracks"] = new JsonArray(track) });
    }

    /// <summary>Adds an event (events of the same name and time are replaced).</summary>
    /// <param name="path">The .clip.</param>
    /// <param name="name">Its name, as game code checks it (<see cref="AnimationEvent"/>).</param>
    /// <param name="time">Seconds.</param>
    /// <param name="server">True: a gameplay event on the server; false: cosmetic, on clients (sounds, footsteps).</param>
    /// <param name="value">A number the event carries.</param>
    /// <param name="text">A text the event carries (at most 63 bytes).</param>
    public static void AddEvent(string path, string name, float time, bool server = true, float value = 0f, string? text = null)
    {
        var clip = AnimationEditorNative.Call("animation_clip", new JsonObject { ["path"] = path, ["op"] = "read" });
        var events = new JsonArray();
        if (clip?["events"] is JsonArray existing)
            foreach (var e in existing)
                if (e is JsonObject o && !((string?)o["name"] == name && Math.Abs(((float?)o["t"] ?? (float?)o["time"] ?? -1f) - time) < 1e-4f)) events.Add(o.DeepClone());
        var ev = new JsonObject { ["t"] = time, ["name"] = name, ["server"] = server, ["value"] = value };
        if (text != null) ev["text"] = text;
        events.Add(ev);
        AnimationEditorNative.Call("animation_clip", new JsonObject { ["path"] = path, ["events"] = events });
    }

    /// <summary>What a clip holds.</summary>
    /// <param name="path">The .clip.</param>
    public static ClipInfo Read(string path) => Info(AnimationEditorNative.Call("animation_clip", new JsonObject { ["path"] = path, ["op"] = "read" }));

    /// <summary>Fewer keys where the curves stay within the tolerances (motion capture, baked clips). Returns the keys
    /// before and after.</summary>
    /// <param name="path">The .clip.</param>
    /// <param name="positionTolerance">Meters.</param>
    /// <param name="angleTolerance">Degrees.</param>
    public static (int Before, int After) Reduce(string path, float positionTolerance = 0.002f, float angleTolerance = 0.25f)
    {
        var r = AnimationEditorNative.Call("animation_clip",
            new JsonObject { ["path"] = path, ["op"] = "tool", ["tool"] = "reduce", ["positionTolerance"] = positionTolerance, ["angleTolerance"] = angleTolerance });
        return ((int?)r?["keysBefore"] ?? 0, (int?)r?["keysAfter"] ?? 0);
    }

    private static ClipInfo Info(JsonNode? j)
    {
        var tracks = new List<string>();
        if (j?["tracks"] is JsonArray ts)
            foreach (var t in ts)
                if (t is JsonObject o)
                    tracks.Add(o["bone"] is JsonNode bone ? (string?)bone + "." + (string?)o["property"]
                                                          : ((string?)o["label"] ?? (string?)o["target"] ?? "self") + "/" + (string?)o["component"] + "." + (string?)o["field"]);
        var events = new List<(string, float)>();
        if (j?["events"] is JsonArray es)
            foreach (var e in es) events.Add(((string?)e?["name"] ?? "", (float?)e?["t"] ?? (float?)e?["time"] ?? 0f));
        return new ClipInfo((string?)j?["name"] ?? "", (float?)j?["length"] ?? 0f, (bool?)j?["loop"] ?? true, (bool?)j?["additive"] ?? false, tracks, events);
    }
}

/// <summary>
/// Retargeting for editor code: clips of one skeleton made into .clip files of another (offline; the game plays
/// ordinary clips) - what the Retarget window does. Editor only.
/// </summary>
/// <example>
/// <code>
/// // motion capture onto the hero: every clip of the BVH file, feet kept where the actor's were
/// var files = Retargeting.Retarget(EditorAssets.Find("Assets/Mocap/walk.bvh"), EditorAssets.Find("Assets/Characters/Hero.fbx"),
///                                  RetargetMode.Humanoid, footIk: true);
/// </code>
/// </example>
public static class Retargeting
{
    /// <summary>Retargets clips of <paramref name="source"/> onto <paramref name="target"/> and writes them as .clip files.</summary>
    /// <param name="source">A model with clips (FBX, glTF, BVH motion capture, ...).</param>
    /// <param name="target">The model the clips are for.</param>
    /// <param name="mode">How bones are matched.</param>
    /// <param name="clips">The clips' names (null: all of them).</param>
    /// <param name="output">The folder (default "Assets/Animations/Retargeted").</param>
    /// <param name="footIk">Humanoid: feet where the source's are.</param>
    /// <param name="profile">A .retarget file whose settings are used (the others given here win).</param>
    /// <returns>The files written, relative to the project.</returns>
    public static IReadOnlyList<string> Retarget(AssetRef source, AssetRef target, RetargetMode mode = RetargetMode.Humanoid, IEnumerable<string>? clips = null,
                                                 string? output = null, bool footIk = false, string? profile = null)
    {
        var args = new JsonObject
        {
            ["source"] = source.Id.ToString("x16"),
            ["target"] = target.Id.ToString("x16"),
            ["mode"] = mode.ToString().ToLowerInvariant(),
            ["footIk"] = footIk,
        };
        if (clips != null) args["clips"] = new JsonArray(clips.Select(c => (JsonNode?)JsonValue.Create(c)).ToArray());
        if (output != null) args["output"] = output;
        if (profile != null) args["profile"] = profile;
        var r = AnimationEditorNative.Call("animation_retarget", args);
        var files = new List<string>();
        if (r?["written"] is JsonArray w)
            foreach (var f in w) files.Add((string?)f ?? "");
        return files;
    }

    /// <summary>The humanoid bones found on a model (by name): "Hips", "LeftUpperArm", ... to the model's bone names.</summary>
    /// <param name="model">A model with a skeleton.</param>
    public static IReadOnlyDictionary<string, string> DetectHumanoid(AssetRef model)
    {
        var id = model.Id.ToString("x16");
        var r = AnimationEditorNative.Call("animation_retarget", new JsonObject { ["source"] = id, ["target"] = id, ["detect"] = true });
        var bones = new Dictionary<string, string>();
        if (r?["sourceHumanoid"] is JsonObject h)
            foreach (var (k, v) in h)
                if ((string?)v is { Length: > 0 } name) bones[k] = name;
        return bones;
    }
}

internal static unsafe class AnimationEditorNative
{
    [DllImport("me.animation.editor", EntryPoint = "meAnimationEditorCall")]
    private static extern byte* NativeCall(byte* tool, byte* arguments);

    public static JsonNode? Call(string tool, JsonObject arguments)
    {
        if (!EditorApplication.IsEditor) throw new InvalidOperationException("Animation editing works in the Multi Engine editor only.");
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
