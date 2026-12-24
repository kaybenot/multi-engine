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

    [DllImport("me.animation", EntryPoint = "meAnimationLocalState")]
    private static extern uint NativeLocalState(void* host, uint entity);

    [DllImport("me.animation", EntryPoint = "meAnimationClipVelocity")]
    private static extern int NativeClipVelocity(ulong model, byte* clip, float* out3);

    [DllImport("me.animation", EntryPoint = "meAnimationClipEventTime")]
    private static extern float NativeClipEventTime(ulong asset, byte* clip, byte* evt);

    [DllImport("me.animation", EntryPoint = "meAnimationClipLoops")]
    private static extern int NativeClipLoops(ulong asset, byte* clip);

    [DllImport("me.animation", EntryPoint = "meAnimationLayerIndex")]
    private static extern int NativeLayerIndex(ulong controller, byte* name);

    [DllImport("me.animation", EntryPoint = "meAnimationRaycastBones")]
    private static extern int NativeRaycastBones(void* host, int isServer, uint entity, long time, float* origin, float* direction, float maxDistance,
                                                 float radius, float* out11);

    [DllImport("me.animation", EntryPoint = "meAnimationOverlapBones")]
    private static extern int NativeOverlapBones(void* host, int isServer, uint entity, long time, float* center, float radius, float* out11);

    [DllImport("me.animation", EntryPoint = "meAnimationHitCapsules")]
    private static extern int NativeHitCapsules(void* host, int isServer, uint entity, long time, float* out14, int capacity);

    [DllImport("me.animation", EntryPoint = "meAnimationBoneName")]
    private static extern int NativeBoneName(void* host, int isServer, uint entity, int bone, byte* buffer, int capacity);

    [DllImport("me.animation", EntryPoint = "meAnimationRagdollMake")]
    private static extern int NativeRagdollMake(void* server, uint entity);

    [DllImport("me.animation", EntryPoint = "meAnimationRagdollPart")]
    private static extern uint NativeRagdollPart(void* server, uint entity, uint bone);

    [DllImport("me.animation", EntryPoint = "meAnimationRagdollPush")]
    private static extern int NativeRagdollPush(void* server, uint entity, uint bone, float* impulse3);

    [DllImport("me.animation", EntryPoint = "meAnimationRagdollLimbStart")]
    private static extern int NativeRagdollLimbStart(void* server, uint entity, uint bone, float strength);

    [DllImport("me.animation", EntryPoint = "meAnimationRagdollLimbStop")]
    private static extern void NativeRagdollLimbStop(void* server, uint entity, uint bone);

    /// <summary>Plays a clip on an entity's skinned model (adds an <see cref="AnimationPlayer"/> if needed).
    /// Playing the clip that is already playing restarts it.</summary>
    /// <param name="entity">An entity with a <c>Model</c> whose mesh has a skeleton.</param>
    /// <param name="clip">The clip's name, as the model's import settings list it.</param>
    /// <param name="fade">Seconds of the transition from what played before (inertialized; <see cref="AnimationPlayer.FlagCrossFade"/> cross-fades).</param>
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
    /// <param name="fade">Seconds of the transition.</param>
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
    /// <param name="fade">Seconds of the transition.</param>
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

    /// <summary>Whether the entity's animator is in a state (the server's state; on clients the replicated one, except
    /// for the client's own predicted character and its local entities, whose machines run on the client: their state there).</summary>
    /// <param name="entity">An entity with an <see cref="Animator"/>.</param>
    /// <param name="state">The state's name.</param>
    public static bool IsInState(EntityId entity, string state)
    {
        uint hash = AnimationParameters.Hash(state);
        if (CurrentWorld.Exists && !CurrentWorld.IsServer)
        {
            uint local = NativeLocalState((void*)CurrentWorld.NativeHost, entity.Value);
            if (local != 0) return local == hash;
        }
        return CurrentWorld.World.TryGet<Animator>(entity, out var a) && a.State == hash;
    }

    /// <summary>Whether a layer of the entity's animator is in a state (layer 0 is the base layer: the same as
    /// <see cref="IsInState(EntityId, string)"/>).</summary>
    /// <param name="entity">An entity with an <see cref="Animator"/>.</param>
    /// <param name="state">The state's name in that layer.</param>
    /// <param name="layer">0 (base) to <see cref="AnimatorLayers.Layers"/>.</param>
    public static bool IsInState(EntityId entity, string state, int layer)
    {
        if (layer == 0) return IsInState(entity, state);
        if (layer < 1 || layer > AnimatorLayers.Layers || !CurrentWorld.World.TryGet<AnimatorLayers>(entity, out var l)) return false;
        uint hash = AnimationParameters.Hash(state);
        return (layer == 1 ? l.State1 : layer == 2 ? l.State2 : l.State3) == hash;
    }

    /// <summary>Sets the weight of a layer of the entity's animator controller: 0 turns it off, 1 is full (an upper-body
    /// attack over walking at 1, a wounded limp at 0.4). Replaces the weight the controller gives it (its weight
    /// parameter, if it has one, still multiplies it). Set it on the server: clients get it. A value below 0 gives the
    /// layer the controller's weight back.</summary>
    /// <param name="entity">An entity with an <see cref="Animator"/>.</param>
    /// <param name="layer">1 to <see cref="AnimatorLayers.Layers"/> (the base layer always weighs 1).</param>
    /// <param name="weight">0..1, or below 0 for the controller's weight.</param>
    /// <exception cref="ArgumentOutOfRangeException">The layer is not 1..3.</exception>
    public static void SetLayerWeight(EntityId entity, int layer, float weight)
    {
        if (layer < 1 || layer > AnimatorLayers.Layers)
            throw new ArgumentOutOfRangeException(nameof(layer), "Animation.SetLayerWeight: layer " + layer + " is not 1.." + AnimatorLayers.Layers + ".");
        var world = CurrentWorld.World;
        ref var l = ref world.Has<AnimatorLayers>(entity) ? ref world.Get<AnimatorLayers>(entity) : ref world.Add(entity, new AnimatorLayers());
        float w = weight < 0f ? -1f : Math.Min(weight, 1f);
        if (layer == 1) { if (l.Weight1 != w) l.Weight1 = w; }
        else if (layer == 2) { if (l.Weight2 != w) l.Weight2 = w; }
        else if (l.Weight3 != w) l.Weight3 = w;
    }

    /// <summary>Sets the weight of a layer by its name in the entity's animator controller (see
    /// <see cref="SetLayerWeight(EntityId, int, float)"/>).</summary>
    /// <param name="entity">An entity with an <see cref="Animator"/>.</param>
    /// <param name="layer">The layer's name, as in the Animator window.</param>
    /// <param name="weight">0..1, or below 0 for the controller's weight.</param>
    /// <exception cref="ArgumentException">The controller has no such layer.</exception>
    public static void SetLayerWeight(EntityId entity, string layer, float weight) => SetLayerWeight(entity, LayerIndex(entity, layer), weight);

    /// <summary>The weight game code set for a layer (below 0: none set, the controller's applies).</summary>
    /// <param name="entity">An entity with an <see cref="Animator"/>.</param>
    /// <param name="layer">1 to <see cref="AnimatorLayers.Layers"/>.</param>
    public static float GetLayerWeight(EntityId entity, int layer)
    {
        if (layer < 1 || layer > AnimatorLayers.Layers || !CurrentWorld.World.TryGet<AnimatorLayers>(entity, out var l)) return -1f;
        return layer == 1 ? l.Weight1 : layer == 2 ? l.Weight2 : l.Weight3;
    }

    /// <summary>The index of a layer of the entity's animator controller by its name (0: "Base").</summary>
    /// <param name="entity">An entity with an <see cref="Animator"/>.</param>
    /// <param name="layer">The layer's name.</param>
    /// <exception cref="ArgumentException">The entity has no animator, or its controller no such layer.</exception>
    public static int LayerIndex(EntityId entity, string layer)
    {
        if (!CurrentWorld.World.TryGet<Animator>(entity, out var a) || a.Controller.Id == 0)
            throw new ArgumentException("Animation.LayerIndex: entity " + entity + " has no animator controller.");
        int n = Encoding.UTF8.GetByteCount(layer);
        byte* buf = stackalloc byte[n + 1];
        fixed (char* c = layer) Encoding.UTF8.GetBytes(c, layer.Length, buf, n);
        buf[n] = 0;
        int index = NativeLayerIndex(a.Controller.Id, buf);
        if (index < 0) throw new ArgumentException("Animation.LayerIndex: the controller has no layer '" + layer + "'.");
        return index;
    }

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

    /// <summary>Where a bone of a posed model is in the world: on a client as it shows it this frame (the bind pose
    /// when no clip plays); on the server posed on demand from what plays now (the base layer, override layers and an
    /// action's clip; no IK or foot placement, which only clients show).</summary>
    /// <param name="entity">An entity with a skinned <c>Model</c>.</param>
    /// <param name="bone">The bone's name in the model (e.g. "mixamorig:RightHand").</param>
    /// <param name="position">The bone's origin, world space.</param>
    /// <param name="rotation">The bone's orientation, world space.</param>
    /// <returns>True if the entity is posed here and has the bone.</returns>
    public static bool TryGetBone(EntityId entity, string bone, out Vector3 position, out Quaternion rotation)
    {
        position = default;
        rotation = Quaternion.Identity;
        if (!CurrentWorld.Exists) return false;
        int n = Encoding.UTF8.GetByteCount(bone);
        byte* name = stackalloc byte[n + 1];
        Encoding.UTF8.GetBytes(bone, new Span<byte>(name, n));
        name[n] = 0;
        float* r = stackalloc float[7];
        if (NativeBone((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, entity.Value, name, r) == 0) return false;
        position = new Vector3(r[0], r[1], r[2]);
        rotation = new Quaternion(r[3], r[4], r[5], r[6]);
        return true;
    }

    /// <summary>Sets a run-time IK goal of a client's pose (adds <see cref="AnimationIk"/> if needed). Call it every frame the
    /// target moves; the goal's weight reaches <paramref name="weight"/> over <see cref="AnimationIk.Fade"/>. Only what this
    /// client shows changes (the server never poses bones).</summary>
    /// <param name="entity">An entity with a skinned <c>Model</c>.</param>
    /// <param name="slot">The goal, 0..3 (solved in this order).</param>
    /// <param name="bone">The end bone's name ("mixamorig:LeftHand").</param>
    /// <param name="solver">How the bones bend.</param>
    /// <param name="target">Where the end bone goes (Aim: what its axis points at), world space.</param>
    /// <param name="weight">0..1.</param>
    /// <param name="pole">TwoBone: where the middle joint bends towards, world space (null: the way the pose bends it).</param>
    /// <param name="chain">How many bones turn (0: the solver's default: TwoBone 2, Chain and Ccd 3, Aim 1).</param>
    /// <param name="axis">Aim: the end bone's own axis that points at the target (default +Y, along the bone).</param>
    public static void SetIkGoal(EntityId entity, int slot, string bone, IkSolver solver, Vector3 target, float weight = 1f, Vector3? pole = null,
                                 int chain = 0, Vector3 axis = default)
    {
        if ((uint)slot >= AnimationIk.Goals) throw new ArgumentOutOfRangeException(nameof(slot), "Animation.SetIkGoal: slot 0..3");
        var world = CurrentWorld.World;
        ref var ik = ref world.Has<AnimationIk>(entity) ? ref world.Get<AnimationIk>(entity) : ref world.Add(entity, new AnimationIk());
        fixed (uint* b = &ik.Bone0)
        {
            // a goal's fields in the component's layout: bone, solver, chain, flags, weight, target, pole, axis (14 words)
            uint* g = b + slot * GoalWords;
            g[0] = AnimationParameters.Hash(bone);
            g[1] = (uint)solver;
            g[2] = (uint)Math.Max(chain, 0);
            g[3] = pole.HasValue ? 1u : 0u;
            *(float*)(g + 4) = Math.Clamp(weight, 0f, 1f);
            *(Vector3*)(g + 5) = target;
            *(Vector3*)(g + 8) = pole ?? default;
            *(Vector3*)(g + 11) = axis;
        }
    }

    /// <summary>Switches an IK goal off: its weight fades out over <see cref="AnimationIk.Fade"/> (towards its last target).</summary>
    /// <param name="entity">The entity.</param>
    /// <param name="slot">The goal, 0..3.</param>
    public static void ClearIkGoal(EntityId entity, int slot)
    {
        if ((uint)slot >= AnimationIk.Goals || !CurrentWorld.World.Has<AnimationIk>(entity)) return;
        ref var ik = ref CurrentWorld.World.Get<AnimationIk>(entity);
        fixed (uint* b = &ik.Bone0) b[slot * GoalWords + 4] = 0;  // the weight: 0.0f
    }

    const int GoalWords = 14;

    /// <summary>
    /// Turns a character with a skinned <c>Model</c> into a ragdoll, in the pose and with the speed it has now (server). The
    /// bodies and joints come from the model's skeleton and rig: nothing has to be set up. Without
    /// <paramref name="strength"/> it falls limp; with strength and <paramref name="balance"/> its motors hold the pose the
    /// animation goes on playing, so it staggers when pushed and stays on its feet. Settings of a <see cref="Ragdoll"/> already
    /// on the entity (mass, limits, layer) are kept. The bodies exist at once: <see cref="PushRagdoll"/> works right after.
    /// </summary>
    /// <param name="entity">The character.</param>
    /// <param name="strength">Of the joints' motors: 0 limp, 1 a person's strength, more is stiffer.</param>
    /// <param name="balance">Of what holds the root body (the hips) where the animation has it: 0 nothing, 1 it stands.</param>
    /// <param name="step">A humanoid that stands catches a push with steps, and falls when it is too hard
    /// (<see cref="RagdollFlags.Step"/>, which a <see cref="Ragdoll"/> on the entity may also have by itself). Do not move the
    /// character while <see cref="Ragdoll.State"/> is <see cref="RagdollState.Stepping"/>.</param>
    /// <returns>False: no skinned model, or package me.physics is missing.</returns>
    /// <example>
    /// <code>
    /// // killed: falls the way the shot pushed it
    /// Animation.StartRagdoll(enemy);
    /// Animation.PushRagdoll(enemy, hit.Name, shotDirection * 60f);
    /// // hit but alive: staggers, holds its pose, and is an animated character again a second later
    /// Animation.StartRagdoll(enemy, strength: 1f, balance: 1f);
    /// Animation.PushRagdoll(enemy, hit.Name, shotDirection * 60f);
    /// // shoved: takes a step or two, or falls
    /// Animation.StartRagdoll(enemy, strength: 1f, balance: 1f, step: true);
    /// Animation.PushRagdoll(enemy, hit.Name, shoveDirection * 90f);
    /// </code>
    /// </example>
    public static bool StartRagdoll(EntityId entity, float strength = 0f, float balance = 0f, bool step = false)
    {
        RequireServer(nameof(StartRagdoll));
        var world = CurrentWorld.World;
        ref var ragdoll = ref world.Has<Ragdoll>(entity) ? ref world.Get<Ragdoll>(entity) : ref world.Add(entity, new Ragdoll());
        ragdoll.Active = 1;
        ragdoll.Strength = strength;
        ragdoll.Balance = balance;
        ragdoll.State = RagdollState.Held;
        if (step) ragdoll.Flags |= RagdollFlags.Step;
        return NativeRagdollMake((void*)CurrentWorld.NativeHost, entity.Value) != 0;
    }

    /// <summary>Ends a ragdoll (server): its bodies go, and every client blends the model back to its animation over
    /// <see cref="Ragdoll.Fade"/>. After a fall, play a get-up clip.</summary>
    /// <param name="entity">The character.</param>
    public static void StopRagdoll(EntityId entity)
    {
        RequireServer(nameof(StopRagdoll));
        if (CurrentWorld.World.Has<Ragdoll>(entity)) CurrentWorld.World.Get<Ragdoll>(entity).Active = 0;
    }

    /// <summary>
    /// Makes one limb of a character a ragdoll while the rest of it stays animated (server): the bone and everything that hangs
    /// on it. Called again for the same bone it changes the strength. On a character that is a ragdoll already the limb keeps a
    /// strength of its own. <see cref="PushRagdoll"/> and <see cref="GetRagdollPart"/> work on it right after.
    /// </summary>
    /// <param name="entity">The character.</param>
    /// <param name="bone">The bone the limb begins with ("mixamorig:LeftArm").</param>
    /// <param name="strength">Of its joints' motors: 0 limp, 1 holds the animated pose with a person's strength.</param>
    /// <returns>False: no skinned model, no such bone, or package me.physics is missing.</returns>
    /// <example>
    /// <code>
    /// // shot in the arm: it hangs from the shoulder while the enemy runs on
    /// Animation.StartRagdollLimb(enemy, "mixamorig:LeftArm");
    /// Animation.PushRagdoll(enemy, hit.Name, shotDirection * 5f);
    /// // healed
    /// Animation.StopRagdollLimb(enemy, "mixamorig:LeftArm");
    /// </code>
    /// </example>
    public static bool StartRagdollLimb(EntityId entity, string bone, float strength = 0f)
    {
        RequireServer(nameof(StartRagdollLimb));
        return NativeRagdollLimbStart((void*)CurrentWorld.NativeHost, entity.Value, AnimationParameters.Hash(bone), strength) != 0;
    }

    /// <summary>Gives a limb started with <see cref="StartRagdollLimb"/> back to the animation (server), blended over
    /// <see cref="Ragdoll.Fade"/>.</summary>
    /// <param name="entity">The character.</param>
    /// <param name="bone">The bone the limb begins with; null = every limb of the character.</param>
    public static void StopRagdollLimb(EntityId entity, string? bone = null)
    {
        RequireServer(nameof(StopRagdollLimb));
        NativeRagdollLimbStop((void*)CurrentWorld.NativeHost, entity.Value, bone is null ? 0u : AnimationParameters.Hash(bone));
    }

    /// <summary>The body of a ragdoll that moves a bone (server): an entity with a <c>Collider</c>, a <c>RigidBody</c> and a
    /// <c>Joint</c> to change or to join something to. A bone without a body of its own (a finger) gives the one it hangs on.</summary>
    /// <param name="entity">The character.</param>
    /// <param name="bone">The bone's name ("mixamorig:LeftHand").</param>
    /// <returns>No entity (<c>default</c>) when it is not a ragdoll or has no such bone.</returns>
    public static EntityId GetRagdollPart(EntityId entity, string bone)
    {
        RequireServer(nameof(GetRagdollPart));
        return new EntityId(NativeRagdollPart((void*)CurrentWorld.NativeHost, entity.Value, AnimationParameters.Hash(bone)));
    }

    /// <summary>Pushes a ragdoll at a bone (server).</summary>
    /// <param name="entity">The character.</param>
    /// <param name="bone">The bone's name, as <see cref="BoneHit.Name"/> gives it.</param>
    /// <param name="impulse">N·s, world space: 60 throws a limb, 200 the whole character.</param>
    /// <returns>False: it is not a ragdoll or has no such bone.</returns>
    public static bool PushRagdoll(EntityId entity, string bone, Vector3 impulse)
    {
        RequireServer(nameof(PushRagdoll));
        return NativeRagdollPush((void*)CurrentWorld.NativeHost, entity.Value, AnimationParameters.Hash(bone), (float*)&impulse) != 0;
    }

    private static void RequireServer(string method)
    {
        if (!CurrentWorld.IsServer) throw new InvalidOperationException($"Animation.{method}: ragdolls are simulated by the server; call it there");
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
    /// <summary>
    /// The nearest bone of an entity's skinned model that a ray (or, with <paramref name="radius"/>, a sphere moving
    /// along it) hits: a head shot, a hand. Every bone that moves vertices has a capsule made from the model, no setup
    /// needed. The server poses the bones only now, on demand, with what plays at <paramref name="time"/>: pass a
    /// lag-compensated hit's <see cref="PastHit.Time"/> and the bones are where the shooter saw them, also when the clip
    /// or the animator state has changed since (for entities with a <see cref="HistoryShape"/>; for others the clips
    /// playing now are wound back). A client tests the pose it shows (cosmetic hits, aiming help).
    /// </summary>
    /// <param name="entity">An entity with a skinned <c>Model</c>.</param>
    /// <param name="origin">Where the ray starts, world space.</param>
    /// <param name="direction">Its direction (need not be normalized).</param>
    /// <param name="maxDistance">Range (meters).</param>
    /// <param name="hit">The bone hit and where.</param>
    /// <param name="time">Network time to pose at (server; 0: now).</param>
    /// <param name="radius">More than 0: a thick ray.</param>
    /// <returns>False: no bone within range (a shot between the legs).</returns>
    /// <example>
    /// <code>
    /// // server: the coarse lag-compensated hit first, then the bones as the shooter saw them
    /// if (History.Raycast(player, msg.ShotTime, msg.ViewTime, msg.Origin, msg.Direction, 80f, out var past, ignore: shooter) &amp;&amp; !past.World
    ///     &amp;&amp; Animation.RaycastBones(past.Entity, msg.Origin, msg.Direction, 80f, out var bone, time: past.Time))
    ///     Damage(past.Entity, bone.Name.EndsWith("Head") ? 100 : 25);
    /// </code>
    /// </example>
    public static bool RaycastBones(EntityId entity, WorldPosition origin, Vector3 direction, float maxDistance, out BoneHit hit, long time = 0, float radius = 0f)
    {
        hit = default;
        if (!CurrentWorld.Exists) return false;
        float* r = stackalloc float[11];
        int server = CurrentWorld.IsServer ? 1 : 0;
        if (NativeRaycastBones((void*)CurrentWorld.NativeHost, server, entity.Value, time, (float*)&origin, (float*)&direction, maxDistance, radius, r) == 0)
            return false;
        hit = MakeHit(entity, server, r);
        return true;
    }

    /// <summary>The bone of an entity nearest to a sphere's center among those the sphere touches (a blade's tip, a
    /// punch): posed like <see cref="RaycastBones"/>.</summary>
    /// <param name="entity">An entity with a skinned <c>Model</c>.</param>
    /// <param name="center">The sphere's center, world space.</param>
    /// <param name="radius">Its radius (meters).</param>
    /// <param name="hit">The bone touched; <see cref="BoneHit.Distance"/> is from the center to the capsule (0: inside).</param>
    /// <param name="time">Network time to pose at (server; 0: now).</param>
    /// <returns>False: it touches no bone.</returns>
    public static bool OverlapBones(EntityId entity, WorldPosition center, float radius, out BoneHit hit, long time = 0)
    {
        hit = default;
        if (!CurrentWorld.Exists) return false;
        float* r = stackalloc float[11];
        int server = CurrentWorld.IsServer ? 1 : 0;
        if (NativeOverlapBones((void*)CurrentWorld.NativeHost, server, entity.Value, time, (float*)&center, radius, r) == 0) return false;
        hit = MakeHit(entity, server, r);
        return true;
    }

    /// <summary>An entity's hit capsules in world space, posed like <see cref="RaycastBones"/> (for tests of your own, or to
    /// draw them).</summary>
    /// <param name="entity">An entity with a skinned <c>Model</c>.</param>
    /// <param name="capsules">Filled with up to its length of capsules.</param>
    /// <param name="time">Network time to pose at (server; 0: now).</param>
    /// <returns>How many capsules the entity has (may be more than were written; -1: no skinned model).</returns>
    public static int GetHitCapsules(EntityId entity, Span<HitCapsule> capsules, long time = 0)
    {
        if (!CurrentWorld.Exists) return -1;
        fixed (HitCapsule* c = capsules)
            return NativeHitCapsules((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, entity.Value, time, (float*)c, capsules.Length);
    }

    /// <summary>The name of a bone of an entity's model by its index (<see cref="BoneHit.Bone"/>, <see cref="HitCapsule.Bone"/>).</summary>
    /// <param name="entity">An entity with a skinned <c>Model</c>.</param>
    /// <param name="bone">The bone's index in the skeleton.</param>
    /// <returns>The name, or null when there is no such bone.</returns>
    public static string? BoneName(EntityId entity, int bone)
    {
        if (!CurrentWorld.Exists) return null;
        return BoneNameOf(entity, CurrentWorld.IsServer ? 1 : 0, bone);
    }

    static string? BoneNameOf(EntityId entity, int server, int bone)
    {
        byte* buffer = stackalloc byte[256];
        int n = NativeBoneName((void*)CurrentWorld.NativeHost, server, entity.Value, bone, buffer, 256);
        return n < 0 ? null : Encoding.UTF8.GetString(buffer, Math.Min(n, 255));
    }

    static BoneHit MakeHit(EntityId entity, int server, float* r)
    {
        int bone = (int)r[10];
        return new BoneHit
        {
            Bone = bone,
            Name = BoneNameOf(entity, server, bone) ?? "",
            Point = *(WorldPosition*)r,
            Normal = new Vector3(r[6], r[7], r[8]),
            Distance = r[9],
        };
    }
}

/// <summary>Where a ray or a sphere touched a bone's hit capsule (<see cref="Animation.RaycastBones"/>,
/// <see cref="Animation.OverlapBones"/>).</summary>
public struct BoneHit
{
    /// <summary>The bone's index in the model's skeleton.</summary>
    public int Bone;
    /// <summary>The bone's name ("mixamorig:Head").</summary>
    public string Name;
    /// <summary>Where on the capsule's surface, world space.</summary>
    public WorldPosition Point;
    /// <summary>The surface's direction there.</summary>
    public Vector3 Normal;
    /// <summary>From the ray's origin (an overlap: from the sphere's center to the surface, 0 inside).</summary>
    public float Distance;
}

/// <summary>A hit capsule of a bone in world space (<see cref="Animation.GetHitCapsules"/>): the segment
/// <see cref="A"/> - <see cref="B"/> made thick by <see cref="Radius"/>.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct HitCapsule
{
    /// <summary>One end of the segment.</summary>
    public WorldPosition A;
    /// <summary>The other end.</summary>
    public WorldPosition B;
    /// <summary>Thickness (meters).</summary>
    public float Radius;
    private float _bone;
    /// <summary>The bone's index in the model's skeleton (<see cref="Animation.BoneName"/>).</summary>
    public int Bone => (int)_bone;
}
