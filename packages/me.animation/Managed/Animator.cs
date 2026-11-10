namespace MultiEngine;

/// <summary>
/// Plays an animator controller (a .animator asset: a state machine of clips and blend trees, with
/// transitions on parameters and events). Add it with <see cref="Animation.UseController"/> and drive
/// it with <see cref="Animation.SetFloat"/>, <see cref="Animation.SetBool"/> and
/// <see cref="Animation.SetTrigger"/>. The server runs the machine and writes <see cref="State"/>;
/// clients cross-fade to it and pose the model. Takes precedence over <see cref="AnimationPlayer"/>.
/// C++: me::Animator, same name and layout.
/// </summary>
[Component("MultiEngine.Animator")]
public partial struct Animator : IComponent
{
    /// <summary>The .animator asset.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Controller;
    /// <summary>Hash of the state the server entered last (<see cref="AnimationParameters.Hash"/> of its name; 0 = not started).
    /// <see cref="Animation.IsInState"/> compares it for you.</summary>
    [Sync(SyncMode.Reliable)] public uint State;
    /// <summary>Counts state entries (re-entering the same state too): clients restart the state when it changes.</summary>
    [Sync(SyncMode.Reliable)] public uint Sequence;
    /// <summary>Playback speed of the whole machine (1 = normal).</summary>
    [Sync(SyncMode.Reliable)] public float Speed;

    /// <summary>No controller, normal speed.</summary>
    public Animator()
    {
        Controller = default;
        State = 0;
        Sequence = 0;
        Speed = 1f;
    }
}

/// <summary>
/// An event of an animator state ("Hit" at 40 % of "Attack"), set in the Animator window. Gameplay
/// events (Server ticked) are emitted in the server's world, cosmetic ones (footsteps, sounds) in every
/// client's world. Handle it like any event: <c>[Handler] void OnAnimation(in AnimationEvent e)</c>.
/// </summary>
/// <example>
/// <code>
/// [Handler]
/// void OnAnimation(in AnimationEvent e)
/// {
///     if (e.Name == "Hit") DealDamage(e.Entity);
/// }
/// </code>
/// </example>
[Event("MultiEngine.AnimationEvent")]
public partial struct AnimationEvent : IEvent
{
    /// <summary>The animated entity.</summary>
    public EntityId Entity;
    /// <summary><see cref="AnimationParameters.Hash"/> of <see cref="Name"/> (fast comparisons).</summary>
    public uint NameHash;
    /// <summary>The event's name.</summary>
    public FixedString64 Name;
    /// <summary>The state it belongs to.</summary>
    public FixedString64 State;
}
