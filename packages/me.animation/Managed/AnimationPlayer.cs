namespace MultiEngine;

/// <summary>
/// Plays an animation clip on the entity's skinned <c>Model</c> (a model imported with a
/// skeleton). Changing the clip cross-fades from the one before. Set it on the server - it
/// replicates as a few bytes, and every client poses the model itself (poses never travel over the
/// network). <see cref="Animation.Play"/> fills it in for you. C++: me::AnimationPlayer
/// (packages/me.animation/include/me/animation/AnimationComponents.h), same name and layout.
/// </summary>
[Component("MultiEngine.AnimationPlayer")]
public partial struct AnimationPlayer : IComponent
{
    /// <summary>Name of the clip to play, as listed by the model's import settings ("Run"). Empty = the bind pose.</summary>
    [Sync(SyncMode.Reliable)] public FixedString64 Clip;
    /// <summary>The model file whose clips are played; none = the clips of the entity's own Model. Clips work on
    /// every skeleton with the same bone names, so animations can live in files of their own.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Clips;
    /// <summary>Playback speed: 1 = normal, 0.5 = half, negative = backwards.</summary>
    [Sync(SyncMode.Reliable)] public float Speed;
    /// <summary>Seconds of cross-fade from the previous clip when the clip changes.</summary>
    [Sync(SyncMode.Reliable)] public float Fade;
    /// <summary>A combination of the Flag... constants: <see cref="FlagOnce"/>, <see cref="FlagPaused"/>.</summary>
    [Sync(SyncMode.Reliable)] public uint Flags;
    /// <summary>Changed by <see cref="Animation.Play"/> each time a clip is started, so playing the same clip again restarts it.</summary>
    [Sync(SyncMode.Reliable)] public uint Sequence;

    /// <summary>Flags bit: play once and hold the last frame (default: loop).</summary>
    public const uint FlagOnce = 1u << 0;
    /// <summary>Flags bit: keep the current frame.</summary>
    public const uint FlagPaused = 1u << 1;

    /// <summary>No clip (bind pose), normal speed, 0.2 s cross-fades.</summary>
    public AnimationPlayer()
    {
        Clip = default;
        Clips = default;
        Speed = 1f;
        Fade = 0.2f;
        Flags = 0;
        Sequence = 0;
    }
}
