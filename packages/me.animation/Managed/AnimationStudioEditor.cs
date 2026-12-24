using System.Numerics;
using System.Text.Json.Nodes;

namespace MultiEngine.Editor;

/// <summary>The template a new rig starts from (<see cref="AnimationStudio.CreateRig"/>).</summary>
public enum RigTemplate
{
    /// <summary>A person: arm and leg chains with elbow and knee hinges, spine, look-at for the head, foot roll.</summary>
    Humanoid,
    /// <summary>A four-legged animal: legs found by their shape, hinges below the top of each leg, spine to the head, tail.</summary>
    Quadruped,
    /// <summary>The skeleton's named chains (tails, tentacles) as IK chains, no limits.</summary>
    Chains,
    /// <summary>Nothing yet: add limits and chains yourself.</summary>
    Empty,
}

/// <summary>What <see cref="AnimationStudio.PoseBone"/> did.</summary>
/// <param name="Keyed">The bones that got rotation keys.</param>
/// <param name="Reached">Where the bone is now (model space, meters).</param>
/// <param name="Miss">How far that is from the target (meters): above zero when a joint limit or the chain's length stopped it.</param>
public sealed record PoseResult(IReadOnlyList<string> Keyed, Vector3 Reached, float Miss);

/// <summary>One clip of a sequence (<see cref="AnimationStudio.Sequence"/>).</summary>
/// <param name="Clip">The .clip file, relative to the project.</param>
/// <param name="Name">The clip's name.</param>
/// <param name="Start">Where it starts in the sequence (seconds).</param>
/// <param name="Length">Its length (seconds).</param>
/// <param name="HandOver">Where the next clip takes over (seconds into this one; the last clip: its length).</param>
public sealed record SequenceStepInfo(string Clip, string Name, float Start, float Length, float HandOver);

/// <summary>A clip's root motion as <see cref="AnimationStudio.MeasureRootMotion"/> finds it.</summary>
/// <param name="Bone">The bone that carries the travel (the hips; empty when no bone moves).</param>
/// <param name="Travel">How far that bone travels on the ground over the clip in its keys (model space).</param>
/// <param name="SpeedInKeys">Travel / length (m/s): zero for an in-place clip.</param>
/// <param name="RootVelocity">The clip's root velocity (m/s): how fast game code moves the character.</param>
/// <param name="FromFeet">The root velocity at which the planted feet do not slide.</param>
public sealed record RootMotionInfo(string Bone, Vector3 Travel, float SpeedInKeys, Vector3 RootVelocity, Vector3 FromFeet);

/// <summary>
/// Animation Studio for editor code: rigs (joint limits), posing a character clip with IK within those limits, chaining
/// clips (follows links, entry variants, exit poses, sequences) and root motion - what the Animation Studio window does,
/// from C# (a generator, an import step, an <see cref="EditorToolAttribute"/> tool). Each call writes the file and the
/// editor compiles it. Needs the me.animation.studio package in the project; editor only.
/// </summary>
/// <example>
/// <code>
/// // a rig for the hero, then a punch: the right hand forward at 0.2 s, back at 0.5 s
/// AnimationStudio.CreateRig("Assets/Characters/Hero.fbx", RigTemplate.Humanoid);
/// AnimationClips.Create("Assets/Animations/Punch.clip", length: 0.5f, loop: false);
/// var hit = AnimationStudio.PoseBone("Assets/Animations/Punch.clip", "RightHand", new Vector3(-0.2f, 1.4f, 0.6f), 0.2f,
///                                    model: "Assets/Characters/Hero.fbx");
/// // the second punch continues the first one
/// AnimationStudio.Follow("Assets/Animations/Punch2.clip", "Assets/Animations/Punch.clip", makeEntry: true,
///                        model: "Assets/Characters/Hero.fbx");
/// </code>
/// </example>
public static class AnimationStudio
{
    // ---- rigs

    /// <summary>Creates a rig for a skinned model from a template, next to the model, and makes it the model's rig.</summary>
    /// <param name="model">The model file ("Assets/Characters/Hero.fbx").</param>
    /// <param name="template">What the rig starts from.</param>
    /// <returns>The .rig file, relative to the project.</returns>
    public static string CreateRig(string model, RigTemplate template = RigTemplate.Humanoid)
    {
        var r = AnimationEditorNative.Call("animation_rig", new JsonObject { ["op"] = "create", ["model"] = model, ["template"] = template.ToString().ToLowerInvariant() });
        return (string?)r?["rig"] ?? "";
    }

    /// <summary>Makes a .rig the model's rig (null: the model has no rig any more).</summary>
    /// <param name="model">The model file.</param>
    /// <param name="rig">The .rig file, or null.</param>
    public static void AssignRig(string model, string? rig) =>
        AnimationEditorNative.Call("animation_rig", new JsonObject { ["op"] = "assign", ["model"] = model, ["rig"] = rig ?? "" });

    /// <summary>A hinge (an elbow, a knee): the bone turns about one axis between two angles.</summary>
    /// <param name="model">The model whose rig changes.</param>
    /// <param name="bone">The bone.</param>
    /// <param name="axis">The hinge's axis in the bone's own frame.</param>
    /// <param name="min">The smallest angle (degrees).</param>
    /// <param name="max">The largest angle (degrees).</param>
    public static void SetHingeLimit(string model, string bone, Vector3 axis, float min, float max) =>
        SetLimit(model, bone, new JsonObject { ["type"] = "hinge", ["axis"] = new JsonArray(axis.X, axis.Y, axis.Z), ["min"] = min, ["max"] = max });

    /// <summary>A ball joint (a shoulder, a hip): the bone swings within a cone and twists within a range.</summary>
    /// <param name="model">The model whose rig changes.</param>
    /// <param name="bone">The bone.</param>
    /// <param name="swingA">The cone's half-angle about the first swing axis (degrees).</param>
    /// <param name="swingB">The cone's half-angle about the second swing axis (degrees).</param>
    /// <param name="twistMin">The smallest twist along the bone (degrees).</param>
    /// <param name="twistMax">The largest twist (degrees).</param>
    public static void SetBallLimit(string model, string bone, float swingA, float swingB, float twistMin, float twistMax) =>
        SetLimit(model, bone, new JsonObject { ["type"] = "ball", ["swing"] = new JsonArray(swingA, swingB), ["twist"] = new JsonArray(twistMin, twistMax) });

    /// <summary>Removes a bone's joint limit.</summary>
    /// <param name="model">The model whose rig changes.</param>
    /// <param name="bone">The bone.</param>
    public static void ClearLimit(string model, string bone) => SetLimit(model, bone, new JsonObject { ["type"] = "free" });

    private static void SetLimit(string model, string bone, JsonObject limit) =>
        AnimationEditorNative.Call("animation_rig", new JsonObject { ["op"] = "setLimit", ["model"] = model, ["bone"] = bone, ["limit"] = limit });

    // ---- hit capsules

    /// <summary>Gives a bone a hit capsule of its own in the model's rig, instead of the one made from the model: what
    /// <see cref="Animation.RaycastBones"/> and <see cref="Animation.OverlapBones"/> test.</summary>
    /// <param name="model">The model whose rig changes.</param>
    /// <param name="bone">The bone.</param>
    /// <param name="from">One end of the capsule's middle line, in the bone's own frame.</param>
    /// <param name="to">The other end (the same as <paramref name="from"/>: a ball).</param>
    /// <param name="radius">How thick it is, more than 0.</param>
    /// <param name="mirror">Also the bone's partner on the other side of the character.</param>
    public static void SetHitCapsule(string model, string bone, Vector3 from, Vector3 to, float radius, bool mirror = false) =>
        SetHitCapsules(model, bone, mirror, "capsules", new JsonArray(new JsonObject
        {
            ["from"] = new JsonArray(from.X, from.Y, from.Z), ["to"] = new JsonArray(to.X, to.Y, to.Z), ["radius"] = radius,
        }));

    /// <summary>A bone that nothing hits (hair, a cape).</summary>
    /// <param name="model">The model whose rig changes.</param>
    /// <param name="bone">The bone.</param>
    /// <param name="mirror">Also the bone's partner on the other side of the character.</param>
    public static void RemoveHitCapsules(string model, string bone, bool mirror = false) => SetHitCapsules(model, bone, mirror, "capsules", new JsonArray());

    /// <summary>Back to the hit capsule made from the vertices the bone moves.</summary>
    /// <param name="model">The model whose rig changes.</param>
    /// <param name="bone">The bone.</param>
    /// <param name="mirror">Also the bone's partner on the other side of the character.</param>
    public static void ResetHitCapsules(string model, string bone, bool mirror = false) => SetHitCapsules(model, bone, mirror, "automatic", true);

    /// <summary>One hit capsule around a bone and every bone below it, which get none (a hand with its fingers).</summary>
    /// <param name="model">The model whose rig changes.</param>
    /// <param name="bone">The bone that gets the capsule.</param>
    /// <param name="mirror">Also the other side of the character.</param>
    public static void MergeHitCapsules(string model, string bone, bool mirror = false) => SetHitCapsules(model, bone, mirror, "mergeBelow", true);

    private static void SetHitCapsules(string model, string bone, bool mirror, string what, JsonNode value) =>
        AnimationEditorNative.Call("animation_rig", new JsonObject { ["op"] = "setHitCapsules", ["model"] = model, ["bone"] = bone, ["mirror"] = mirror, [what] = value });

    // ---- posing

    /// <summary>Moves a bone to a point with IK at a time of a clip, within the rig's joint limits, and keys the bones that moved.</summary>
    /// <param name="clip">The .clip.</param>
    /// <param name="bone">The bone that goes to the point (a hand, a foot).</param>
    /// <param name="target">Where it goes, in the model's space (meters).</param>
    /// <param name="time">Seconds into the clip.</param>
    /// <param name="model">The skinned model (null: the model the clip was converted from).</param>
    /// <param name="limits">Keep to the joint limits.</param>
    /// <param name="fullBody">The body above the chain follows when the chain alone cannot reach.</param>
    public static PoseResult PoseBone(string clip, string bone, Vector3 target, float time, string? model = null, bool limits = true, bool fullBody = false)
    {
        var args = Args("pose", clip, model);
        args["bone"] = bone;
        args["target"] = new JsonArray(target.X, target.Y, target.Z);
        args["time"] = time;
        args["limits"] = limits;
        args["fullBody"] = fullBody;
        var r = AnimationEditorNative.Call("animation_studio", args);
        var keyed = new List<string>();
        if (r?["keyed"] is JsonArray k)
            foreach (var b in k) keyed.Add((string?)b ?? "");
        return new PoseResult(keyed, Vec(r?["reached"]), (float?)r?["miss"] ?? 0f);
    }

    // ---- chaining clips

    /// <summary>Makes <paramref name="clip"/> continue <paramref name="previous"/> (a follows link): the Studio previews the
    /// hand-over and the sequence, and with <paramref name="makeEntry"/> the clip gets an entry variant, which the game
    /// plays when this clip starts right after that one.</summary>
    /// <param name="clip">The .clip that continues.</param>
    /// <param name="previous">The .clip it continues.</param>
    /// <param name="at">Seconds into the previous clip where it hands over (null: its first exit pose, else its end).</param>
    /// <param name="makeEntry">Also store an entry variant: a correction from the previous clip's pose that fades out.</param>
    /// <param name="entryDuration">The entry's length (seconds).</param>
    /// <param name="model">The skinned model (needed for an entry; null: the model the clip was converted from).</param>
    public static void Follow(string clip, string previous, float? at = null, bool makeEntry = false, float entryDuration = 0.25f, string? model = null)
    {
        var args = Args("follow", clip, model);
        args["previous"] = previous;
        if (at is float a) args["at"] = a;
        args["makeEntry"] = makeEntry;
        args["entryDuration"] = entryDuration;
        AnimationEditorNative.Call("animation_studio", args);
    }

    /// <summary>Removes a follows link and its entry variant.</summary>
    /// <param name="clip">The .clip that continues.</param>
    /// <param name="previous">The .clip it no longer continues.</param>
    public static void Unfollow(string clip, string previous)
    {
        var args = Args("follow", clip, null);
        args["previous"] = previous;
        args["remove"] = true;
        AnimationEditorNative.Call("animation_studio", args);
    }

    /// <summary>Adds an exit pose (a place where the next clip of a sequence can take over), or removes the one at that time.</summary>
    /// <param name="clip">The .clip.</param>
    /// <param name="time">Seconds.</param>
    /// <returns>The clip's exit poses afterwards.</returns>
    public static IReadOnlyList<float> ToggleExitPose(string clip, float time)
    {
        var args = Args("exitPose", clip, null);
        args["time"] = time;
        return Floats(AnimationEditorNative.Call("animation_studio", args)?["exitPoses"]);
    }

    /// <summary>The clip's exit poses (seconds).</summary>
    /// <param name="clip">The .clip.</param>
    public static IReadOnlyList<float> ExitPoses(string clip) => Floats(AnimationEditorNative.Call("animation_studio", Args("exitPose", clip, null))?["exitPoses"]);

    /// <summary>The sequence the clip is in: the clips before it through their follows links, then the clips that follow it.</summary>
    /// <param name="clip">Any .clip of the sequence.</param>
    public static IReadOnlyList<SequenceStepInfo> Sequence(string clip)
    {
        var r = AnimationEditorNative.Call("animation_studio", Args("sequence", clip, null));
        var steps = new List<SequenceStepInfo>();
        if (r?["steps"] is JsonArray a)
            foreach (var s in a)
                steps.Add(new SequenceStepInfo((string?)s?["clip"] ?? "", (string?)s?["name"] ?? "", (float?)s?["start"] ?? 0f, (float?)s?["length"] ?? 0f,
                                               (float?)s?["handOver"] ?? 0f));
        return steps;
    }

    // ---- root motion

    /// <summary>How the clip travels: in its keys, as its root velocity, and what the feet need.</summary>
    /// <param name="clip">The .clip.</param>
    /// <param name="model">The skinned model (null: the model the clip was converted from).</param>
    public static RootMotionInfo MeasureRootMotion(string clip, string? model = null)
    {
        var args = Args("rootMotion", clip, model);
        args["action"] = "measure";
        var r = AnimationEditorNative.Call("animation_studio", args);
        return new RootMotionInfo((string?)r?["bone"] ?? "", Vec(r?["travel"]), (float?)r?["speedInKeys"] ?? 0f, Vec(r?["rootVelocity"]), Vec(r?["fromFeet"]));
    }

    /// <summary>Takes the travel out of the hips' keys (sway and bobbing stay) and adds it to the root velocity, as the
    /// import does with walks: game code then moves the character.</summary>
    /// <param name="clip">The .clip.</param>
    /// <param name="model">The skinned model (null: the model the clip was converted from).</param>
    /// <returns>The root velocity afterwards (m/s).</returns>
    public static Vector3 MakeInPlace(string clip, string? model = null) => RootMotionAction(clip, model, "inPlace");

    /// <summary>Puts the root velocity back into the hips' keys (the clip then travels by itself) and sets it to zero.</summary>
    /// <param name="clip">The .clip.</param>
    /// <param name="model">The skinned model (null: the model the clip was converted from).</param>
    public static void RestoreRootMotion(string clip, string? model = null) => RootMotionAction(clip, model, "restore");

    /// <summary>Sets the root velocity to the speed at which the clip's planted feet do not slide.</summary>
    /// <param name="clip">The .clip.</param>
    /// <param name="model">The skinned model (null: the model the clip was converted from).</param>
    /// <returns>The root velocity (m/s).</returns>
    public static Vector3 RootVelocityFromFeet(string clip, string? model = null) => RootMotionAction(clip, model, "fromFeet");

    /// <summary>Sets the clip's root velocity (m/s, model space).</summary>
    /// <param name="clip">The .clip.</param>
    /// <param name="velocity">The velocity.</param>
    public static void SetRootVelocity(string clip, Vector3 velocity)
    {
        var args = Args("rootMotion", clip, null);
        args["action"] = "set";
        args["velocity"] = new JsonArray(velocity.X, velocity.Y, velocity.Z);
        AnimationEditorNative.Call("animation_studio", args);
    }

    private static Vector3 RootMotionAction(string clip, string? model, string action)
    {
        var args = Args("rootMotion", clip, model);
        args["action"] = action;
        return Vec(AnimationEditorNative.Call("animation_studio", args)?["rootVelocity"]);
    }

    private static JsonObject Args(string op, string clip, string? model)
    {
        var args = new JsonObject { ["op"] = op, ["clip"] = clip };
        if (model != null) args["model"] = model;
        return args;
    }

    private static Vector3 Vec(JsonNode? v) =>
        v is JsonArray a && a.Count >= 3 ? new Vector3((float?)a[0] ?? 0f, (float?)a[1] ?? 0f, (float?)a[2] ?? 0f) : Vector3.Zero;

    private static IReadOnlyList<float> Floats(JsonNode? v)
    {
        var list = new List<float>();
        if (v is JsonArray a)
            foreach (var x in a) list.Add((float?)x ?? 0f);
        return list;
    }
}
