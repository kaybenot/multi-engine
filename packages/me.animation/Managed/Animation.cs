using System.Numerics;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>
/// Skeletal animation for game code. Clips are played through the <see cref="AnimationPlayer"/>
/// component (on the server it replicates to every client); clients pose the models and draw them
/// deformed on the GPU. <see cref="TryGetBone"/> reads a bone of the pose a client shows (to put a
/// sword in a hand or a camera on a head); <see cref="ClipLength(AssetRef, string)"/> works everywhere, the server
/// included, because it only reads the clip's metadata.
/// </summary>
/// <example>
/// <code>
/// // server: a guard that walks, and attacks once when told to
/// Animation.Play(guard, "Walk");
/// Animation.Play(guard, "Attack", fade: 0.1f, loop: false);
/// float hitAfter = Animation.ClipLength(World.Get&lt;Model&gt;(guard).Mesh, "Attack") * 0.4f;
/// </code>
/// </example>
public static unsafe class Animation
{
    [DllImport("me.animation", EntryPoint = "meAnimationBone")]
    private static extern int NativeBone(void* host, int isServer, uint entity, byte* bone, float* out7);

    [DllImport("me.animation", EntryPoint = "meAnimationClipLength")]
    private static extern float NativeClipLength(ulong model, byte* clip);

    [DllImport("me.animation", EntryPoint = "meAnimationState")]
    private static extern uint NativeState(void* host, int isServer, uint entity, float* time);

    [DllImport("me.animation", EntryPoint = "meAnimationClipVelocity")]
    private static extern int NativeClipVelocity(ulong model, byte* clip, float* out3);

    [DllImport("me.animation", EntryPoint = "meAnimationClipEventTime")]
    private static extern float NativeClipEventTime(ulong asset, byte* clip, byte* evt);

    [DllImport("me.animation", EntryPoint = "meAnimationClipLoops")]
    private static extern int NativeClipLoops(ulong asset, byte* clip);

    /// <summary>Plays a clip on an entity's skinned model (adds an <see cref="AnimationPlayer"/> if needed).
    /// Playing the clip that is already playing restarts it.</summary>
    /// <param name="entity">An entity with a <c>Model</c> whose mesh has a skeleton.</param>
    /// <param name="clip">The clip's name, as the model's import settings list it.</param>
    /// <param name="fade">Seconds of cross-fade from what played before.</param>
    /// <param name="speed">Playback speed (1 = normal).</param>
    /// <param name="loop">False: play once and hold the last frame.</param>
    /// <param name="clips">A model file to take the clip from; none = the entity's own model.</param>
    public static void Play(EntityId entity, string clip, float fade = 0.2f, float speed = 1f, bool loop = true, AssetRef clips = default)
    {
        var world = CurrentWorld.World;
        ref var player = ref world.Has<AnimationPlayer>(entity) ? ref world.Get<AnimationPlayer>(entity) : ref world.Add(entity, new AnimationPlayer());
        player.Clip = clip;
        player.Clips = clips;
        player.Fade = fade;
        player.Speed = speed;
        player.Flags = loop ? player.Flags & ~AnimationPlayer.FlagOnce : player.Flags | AnimationPlayer.FlagOnce;
        player.Flags &= ~AnimationPlayer.FlagPaused;
        player.Sequence++;
    }

    /// <summary>Plays a clip file (a .clip made in the Animation window: bones and / or fields of components such as a
    /// door's Transform or a light's intensity) or a blend tree (a .blendtree asset: clips mixed by parameters set with
    /// <see cref="SetFloat"/>), cross-fading from what played before. A .clip loops as its Loop setting says. Works on
    /// entities without a skeleton too (a clip that only moves fields). On the server, fields both sides compute are
    /// not sent while the clip plays: clients compute them from the tick the clip started on.</summary>
    /// <param name="entity">The entity that plays it (the clip's "self"; its parts hang on it through Attachment).</param>
    /// <param name="motion">The .clip or .blendtree asset.</param>
    /// <param name="fade">Seconds of cross-fade.</param>
    /// <param name="speed">Playback speed (1 = normal).</param>
    /// <example>
    /// <code>
    /// Animation.Play(door, World.Get&lt;Door&gt;(door).OpenClip);          // an AssetRef field set in the Inspector
    /// Animation.Play(player, World.Get&lt;Hero&gt;(player).Locomotion);   // a blend tree
    /// Animation.SetFloat(player, "Speed", horizontalVelocity.Length());
    /// </code>
    /// </example>
    public static void Play(EntityId entity, AssetRef motion, float fade = 0.2f, float speed = 1f)
    {
        var world = CurrentWorld.World;
        ref var player = ref world.Has<AnimationPlayer>(entity) ? ref world.Get<AnimationPlayer>(entity) : ref world.Add(entity, new AnimationPlayer());
        player.Clip = default;
        player.Clips = motion;
        player.Fade = fade;
        player.Speed = speed;
        player.Flags = (player.Flags & ~(AnimationPlayer.FlagOnce | AnimationPlayer.FlagPaused)) | AnimationPlayer.FlagLoopFromClip;
        player.Sequence++;
    }

    /// <summary>Plays a clip file (.clip) and says whether it loops, whatever the clip's own setting.</summary>
    /// <param name="entity">The entity that plays it.</param>
    /// <param name="clip">The .clip asset.</param>
    /// <param name="fade">Seconds of cross-fade.</param>
    /// <param name="speed">Playback speed (1 = normal).</param>
    /// <param name="loop">False: play once and hold the last frame.</param>
    /// <example>
    /// <code>
    /// Animation.Play(door, openClip, 0f, 1f, loop: false);
    /// </code>
    /// </example>
    public static void Play(EntityId entity, AssetRef clip, float fade, float speed, bool loop)
    {
        Play(entity, clip, fade, speed);
        ref var player = ref CurrentWorld.World.Get<AnimationPlayer>(entity);
        player.Flags &= ~AnimationPlayer.FlagLoopFromClip;
        if (!loop) player.Flags |= AnimationPlayer.FlagOnce;
    }

    /// <summary>Sets a parameter blend trees read (adds <see cref="AnimationParameters"/> if needed). Up to
    /// <see cref="AnimationParameters.Slots"/> names per entity.</summary>
    /// <param name="entity">The animated entity.</param>
    /// <param name="name">The parameter's name, as in the blend tree ("Speed").</param>
    /// <param name="value">The value.</param>
    /// <exception cref="InvalidOperationException">All slots are taken by other names.</exception>
    public static void SetFloat(EntityId entity, string name, float value)
    {
        var world = CurrentWorld.World;
        ref var p = ref world.Has<AnimationParameters>(entity) ? ref world.Get<AnimationParameters>(entity) : ref world.Add(entity, new AnimationParameters());
        uint hash = AnimationParameters.Hash(name);
        fixed (uint* names = &p.Name0)
        fixed (float* values = &p.Value0)
        {
            for (int i = 0; i < AnimationParameters.Slots; i++)
                if (names[i] == hash) { if (values[i] != value) values[i] = value; return; }
            for (int i = 0; i < AnimationParameters.Slots; i++)
                if (names[i] == 0) { names[i] = hash; values[i] = value; return; }
        }
        throw new InvalidOperationException($"Animation.SetFloat: entity {entity} already has {AnimationParameters.Slots} parameters ('{name}' does not fit).");
    }

    /// <summary>A parameter's value (<paramref name="fallback"/> if it was never set).</summary>
    /// <param name="entity">The animated entity.</param>
    /// <param name="name">The parameter's name.</param>
    /// <param name="fallback">What to return for a parameter that is not set.</param>
    public static float GetFloat(EntityId entity, string name, float fallback = 0f)
    {
        if (!CurrentWorld.World.TryGet<AnimationParameters>(entity, out var p)) return fallback;
        uint hash = AnimationParameters.Hash(name);
        uint* names = &p.Name0;
        float* values = &p.Value0;
        for (int i = 0; i < AnimationParameters.Slots; i++)
            if (names[i] == hash) return values[i];
        return fallback;
    }

    /// <summary>Gives an entity an animator controller (adds or changes its <see cref="Animator"/>). The machine starts
    /// in the controller's default state.</summary>
    /// <param name="entity">An entity with a <c>Model</c> whose mesh has a skeleton.</param>
    /// <param name="controller">The .animator asset.</param>
    public static void UseController(EntityId entity, AssetRef controller)
    {
        var world = CurrentWorld.World;
        ref var a = ref world.Has<Animator>(entity) ? ref world.Get<Animator>(entity) : ref world.Add(entity, new Animator());
        if (a.Controller == controller) return;
        a.Controller = controller;
        a.State = 0;
        a.Sequence++;
    }

    /// <summary>Sets a bool parameter (stored as 1 / 0).</summary>
    /// <param name="entity">The animated entity.</param>
    /// <param name="name">The parameter's name.</param>
    /// <param name="value">The value.</param>
    public static void SetBool(EntityId entity, string name, bool value) => SetFloat(entity, name, value ? 1f : 0f);

    /// <summary>Fires a trigger parameter: the next transition that waits for it is taken once (it counts up, so
    /// two quick triggers are two jumps).</summary>
    /// <param name="entity">The animated entity.</param>
    /// <param name="name">The trigger's name.</param>
    public static void SetTrigger(EntityId entity, string name) => SetFloat(entity, name, GetFloat(entity, name) + 1f);

    /// <summary>Whether the entity's animator is in a state (the server's state; on clients the replicated one).</summary>
    /// <param name="entity">An entity with an <see cref="Animator"/>.</param>
    /// <param name="state">The state's name.</param>
    public static bool IsInState(EntityId entity, string state) =>
        CurrentWorld.World.TryGet<Animator>(entity, out var a) && a.State == AnimationParameters.Hash(state);

    /// <summary>Normalized time of the entity's current animator state (0 = start, 1 = end of the first cycle, 2.5 =
    /// halfway through the third), -1 when it has none. Server: its authoritative machine; client: its own.</summary>
    /// <param name="entity">An entity with an <see cref="Animator"/>.</param>
    public static float StateTime(EntityId entity)
    {
        if (!CurrentWorld.Exists) return -1f;
        float t = 0;
        return NativeState((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, entity.Value, &t) != 0 ? t : -1f;
    }

    /// <summary>Back to the bind pose (cross-fading for the player's <see cref="AnimationPlayer.Fade"/>). Fields a clip drove
    /// keep their last values, or go back to their values from before it when the clip's After end setting is Restore.</summary>
    /// <param name="entity">The animated entity.</param>
    public static void Stop(EntityId entity)
    {
        var world = CurrentWorld.World;
        if (!world.Has<AnimationPlayer>(entity)) return;
        ref var player = ref world.Get<AnimationPlayer>(entity);
        player.Clip = default;
        player.Clips = default;
        player.Sequence++;
    }

    /// <summary>Pauses or resumes the current clip.</summary>
    /// <param name="entity">The animated entity.</param>
    /// <param name="paused">True: keep the current frame.</param>
    public static void SetPaused(EntityId entity, bool paused)
    {
        var world = CurrentWorld.World;
        if (!world.Has<AnimationPlayer>(entity)) return;
        ref var player = ref world.Get<AnimationPlayer>(entity);
        player.Flags = paused ? player.Flags | AnimationPlayer.FlagPaused : player.Flags & ~AnimationPlayer.FlagPaused;
    }

    /// <summary>Where a bone of a posed model is in the world, as this client shows it this frame (the
    /// bind pose when no clip plays). Clients only: the server does not pose models (false there).</summary>
    /// <param name="entity">An entity with a skinned <c>Model</c>.</param>
    /// <param name="bone">The bone's name in the model (e.g. "mixamorig:RightHand").</param>
    /// <param name="position">The bone's origin, world space.</param>
    /// <param name="rotation">The bone's orientation, world space.</param>
    /// <returns>True if the entity is posed here and has the bone.</returns>
    public static bool TryGetBone(EntityId entity, string bone, out Vector3 position, out Quaternion rotation)
    {
        position = default;
        rotation = Quaternion.Identity;
        if (!CurrentWorld.Exists || CurrentWorld.IsServer) return false;
        int n = Encoding.UTF8.GetByteCount(bone);
        byte* name = stackalloc byte[n + 1];
        Encoding.UTF8.GetBytes(bone, new Span<byte>(name, n));
        name[n] = 0;
        float* r = stackalloc float[7];
        if (NativeBone((void*)CurrentWorld.NativeHost, 0, entity.Value, name, r) == 0) return false;
        position = new Vector3(r[0], r[1], r[2]);
        rotation = new Quaternion(r[3], r[4], r[5], r[6]);
        return true;
    }

    /// <summary>Length of a clip in seconds, or -1 if the model has no such clip. Works on the server too
    /// (for timing gameplay to an animation).</summary>
    /// <param name="model">The model file that holds the clip.</param>
    /// <param name="clip">The clip's name.</param>
    public static float ClipLength(AssetRef model, string clip)
    {
        int n = Encoding.UTF8.GetByteCount(clip);
        byte* name = stackalloc byte[n + 1];
        Encoding.UTF8.GetBytes(clip, new Span<byte>(name, n));
        name[n] = 0;
        return NativeClipLength(model.Id, name);
    }

    /// <summary>Length of a clip file (.clip) in seconds, or -1 if it is not one. Works on the server too.</summary>
    /// <param name="clip">The .clip asset.</param>
    public static float ClipLength(AssetRef clip) => NativeClipLength(clip.Id, null);

    /// <summary>When an event of a clip happens, in seconds from the clip's start (-1: no such clip or event). The
    /// server knows a clip's events without its keys, so gameplay can be timed to them.</summary>
    /// <param name="clip">The .clip asset (or a model file, with <paramref name="clipName"/>).</param>
    /// <param name="eventName">The event's name, as in the Animation window.</param>
    /// <param name="clipName">The clip's name in a model file; null for a .clip.</param>
    public static float ClipEventTime(AssetRef clip, string eventName, string? clipName = null)
    {
        int n = Encoding.UTF8.GetByteCount(eventName);
        byte* evt = stackalloc byte[n + 1];
        Encoding.UTF8.GetBytes(eventName, new Span<byte>(evt, n));
        evt[n] = 0;
        if (clipName == null) return NativeClipEventTime(clip.Id, null, evt);
        int m = Encoding.UTF8.GetByteCount(clipName);
        byte* name = stackalloc byte[m + 1];
        Encoding.UTF8.GetBytes(clipName, new Span<byte>(name, m));
        name[m] = 0;
        return NativeClipEventTime(clip.Id, name, evt);
    }

    /// <summary>Whether a clip file (.clip) is set to loop (false also when it is not a clip).</summary>
    /// <param name="clip">The .clip asset.</param>
    public static bool ClipLoops(AssetRef clip) => NativeClipLoops(clip.Id, null) == 1;

    /// <summary>How fast a clip moved its character, in m/s in the model's space (e.g. (0, 0, -1.4) for a
    /// walk towards the model's front). Walks and runs are made "in place" on import (the model's import
    /// settings, Root motion), so game code moves the character; play the clip at
    /// <c>moveSpeed / velocity.Length()</c> and the feet do not slide. Zero for clips that stand still;
    /// works on the server too.</summary>
    /// <param name="model">The model file that holds the clip.</param>
    /// <param name="clip">The clip's name.</param>
    /// <example>
    /// <code>
    /// float walk = Animation.ClipVelocity(model.Mesh, "Walk").Length();   // e.g. 0.9 m/s
    /// Animation.Play(npc, "Walk", speed: currentSpeed / walk);
    /// </code>
    /// </example>
    public static Vector3 ClipVelocity(AssetRef model, string clip)
    {
        int n = Encoding.UTF8.GetByteCount(clip);
        byte* name = stackalloc byte[n + 1];
        Encoding.UTF8.GetBytes(clip, new Span<byte>(name, n));
        name[n] = 0;
        float* v = stackalloc float[3];
        return NativeClipVelocity(model.Id, name, v) != 0 ? new Vector3(v[0], v[1], v[2]) : Vector3.Zero;
    }
}
