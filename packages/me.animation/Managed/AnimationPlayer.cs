namespace MultiEngine;

/// <summary>
/// Plays an animation clip on the entity's skinned <c>Model</c> (a model imported with a
/// skeleton). Changing the clip cross-fades from the one before. Set it on the server - it
/// replicates as a few bytes, and every client poses the model itself (poses never travel over the
/// network). <c>Animation.Play</c> fills it in for you. C++: me::AnimationPlayer
/// (packages/me.animation/include/me/animation/AnimationComponents.h), same name and layout.
/// </summary>
[Component("MultiEngine.AnimationPlayer")]
public partial struct AnimationPlayer : IComponent
{
    /// <summary>Name of the clip to play, as listed by the model's import settings ("Run"). Empty = the bind pose
    /// (or, when <see cref="Clips"/> is a .clip file, its clip).</summary>
    [Sync(SyncMode.Reliable)] public FixedString64 Clip;
    /// <summary>The model file whose clips are played; none = the clips of the entity's own Model. Clips work on
    /// every skeleton with the same bone names, so animations can live in files of their own. A .clip file (made in
    /// the Animation window) plays its clip; a .blendtree plays the tree.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Clips;
    /// <summary>Playback speed: 1 = normal, 0.5 = half, negative = backwards.</summary>
    [Sync(SyncMode.Reliable)] public float Speed;
    /// <summary>Seconds of cross-fade from the previous clip when the clip changes.</summary>
    [Sync(SyncMode.Reliable)] public float Fade;
    /// <summary>A combination of the Flag... constants: <see cref="FlagOnce"/>, <see cref="FlagPaused"/>.</summary>
    [Sync(SyncMode.Reliable)] public uint Flags;
    /// <summary>Changed by <c>Animation.Play</c> each time a clip is started, so playing the same clip again restarts it.</summary>
    [Sync(SyncMode.Reliable)] public uint Sequence;
    /// <summary>The server tick the clip started on, written by the engine (leave it alone): clients count the clip's
    /// time from it, so what the clip moves matches the rest of the world and late players see the right moment.</summary>
    [Sync(SyncMode.Reliable)] public uint StartTick;
    /// <summary>The clip's time at <see cref="StartTick"/> (seconds), written by the engine when the speed changes or
    /// the clip is paused.</summary>
    [Sync(SyncMode.Reliable)] public float StartTime;
    /// <summary>With <see cref="FlagExplicitStart"/>: the tick the clip stops at (0 = its end), written by whoever
    /// started it (package me.actions: the action's end). On an entity with an <see cref="Animator"/> such a clip is
    /// laid over the animator's pose until then.</summary>
    [Sync(SyncMode.Reliable)] public uint EndTick;

    /// <summary>Flags bit: play once and hold the last frame (default: loop).</summary>
    public const uint FlagOnce = 1u << 0;
    /// <summary>Flags bit: keep the current frame.</summary>
    public const uint FlagPaused = 1u << 1;
    /// <summary>Flags bit: loop as the clip says (a .clip's Loop setting) instead of by <see cref="FlagOnce"/>.</summary>
    public const uint FlagLoopFromClip = 1u << 2;
    /// <summary>Flags bit: <see cref="StartTick"/> and <see cref="StartTime"/> were set by whoever started the clip
    /// (package me.actions: an action's clip starts when the action started); the server keeps them.</summary>
    public const uint FlagExplicitStart = 1u << 3;
    /// <summary>Flags bit: blend to a new clip by cross-fading the two (both evaluated) instead of the default
    /// inertialized transition, where the difference from the pose on screen decays to zero over <see cref="Fade"/>
    /// seconds and only the new clip is evaluated.</summary>
    public const uint FlagCrossFade = 1u << 4;
    /// <summary>Flags bits 8..15: with <see cref="FlagExplicitStart"/> over an <see cref="Animator"/>, the bones the clip
    /// takes: 0 = all of them, else 1 + the index of a mask preset ("upperBody", "lowerBody", "head", "arms",
    /// "leftArm", "rightArm", "legs"). Package me.actions writes it from the action's <c>clip.mask</c>.</summary>
    public const uint FlagMaskBits = 0xFFu << 8;

    /// <summary>No clip (bind pose), normal speed, 0.2 s transitions.</summary>
    public AnimationPlayer()
    {
        Clip = default;
        Clips = default;
        Speed = 1f;
        Fade = 0.2f;
        Flags = 0;
        Sequence = 0;
        StartTick = 0;
        StartTime = 0f;
    }
}
