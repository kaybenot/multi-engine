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
    /// <see cref="Animation.IsInState(EntityId, string)"/> compares it for you.</summary>
    [Sync(SyncMode.Reliable)] public uint State;
    /// <summary>Counts state entries (re-entering the same state too): clients restart the state when it changes.</summary>
    [Sync(SyncMode.Reliable)] public uint Sequence;
    /// <summary>Playback speed of the whole machine (1 = normal).</summary>
    [Sync(SyncMode.Reliable)] public float Speed;
    /// <summary>The server tick the current state was entered on, written by the engine: clients enter it when they
    /// show that tick.</summary>
    [Sync(SyncMode.Reliable)] public uint StartTick;

    /// <summary>No controller, normal speed.</summary>
    public Animator()
    {
        Controller = default;
        State = 0;
        Sequence = 0;
        Speed = 1f;
        StartTick = 0;
    }
}

/// <summary>
/// The layers 1..3 of an <see cref="Animator"/>'s controller (layer 0 is the Animator's own <see cref="Animator.State"/>):
/// the states the server's machines entered, and the weights game code set with
/// <see cref="Animation.SetLayerWeight(EntityId, int, float)"/>. The server adds it to animators whose controller has
/// layers; game code reads it through <see cref="Animation.IsInState(EntityId, string, int)"/>.
/// C++: me::AnimatorLayers, same name and layout.
/// </summary>
[Component("MultiEngine.AnimatorLayers")]
public partial struct AnimatorLayers : IComponent
{
    /// <summary>How many layers it holds (layers 1..3).</summary>
    public const int Layers = 3;
    /// <summary>Hash of the state layer 1's machine entered last (0 = not started).</summary>
    [Sync(SyncMode.Reliable)] public uint State1;
    /// <summary>Hash of the state layer 2's machine entered last.</summary>
    [Sync(SyncMode.Reliable)] public uint State2;
    /// <summary>Hash of the state layer 3's machine entered last.</summary>
    [Sync(SyncMode.Reliable)] public uint State3;
    /// <summary>Counts layer 1's state entries.</summary>
    [Sync(SyncMode.Reliable)] public uint Sequence1;
    /// <summary>Counts layer 2's state entries.</summary>
    [Sync(SyncMode.Reliable)] public uint Sequence2;
    /// <summary>Counts layer 3's state entries.</summary>
    [Sync(SyncMode.Reliable)] public uint Sequence3;
    /// <summary>The server tick layer 1's state was entered on (written by the engine).</summary>
    [Sync(SyncMode.Reliable)] public uint StartTick1;
    /// <summary>The server tick layer 2's state was entered on.</summary>
    [Sync(SyncMode.Reliable)] public uint StartTick2;
    /// <summary>The server tick layer 3's state was entered on.</summary>
    [Sync(SyncMode.Reliable)] public uint StartTick3;
    /// <summary>Layer 1's weight set by game code, 0..1 (below 0: the controller's).</summary>
    [Sync(SyncMode.Reliable)] public float Weight1;
    /// <summary>Layer 2's weight set by game code (below 0: the controller's).</summary>
    [Sync(SyncMode.Reliable)] public float Weight2;
    /// <summary>Layer 3's weight set by game code (below 0: the controller's).</summary>
    [Sync(SyncMode.Reliable)] public float Weight3;

    /// <summary>No states yet, the controller's weights.</summary>
    public AnimatorLayers()
    {
        State1 = State2 = State3 = 0;
        Sequence1 = Sequence2 = Sequence3 = 0;
        StartTick1 = StartTick2 = StartTick3 = 0;
        Weight1 = Weight2 = Weight3 = -1f;
    }
}

/// <summary>
/// Marks a part of an entity tree (entities hanging on it through <c>Attachment</c>) that animation clips address: a
/// door's leaf, a lamp's bulb. The Animation window adds it to the parts a clip animates; the id is random and stays
/// the same in the scene and the prefab, so one clip plays on every instance of a prefab. A duplicated entity gets a
/// new id. C++: me::AnimationTarget, same name and layout.
/// </summary>
[Component("MultiEngine.AnimationTarget")]
public partial struct AnimationTarget : IComponent
{
    /// <summary>The part's id, as the clip's tracks name it (0 = none).</summary>
    [Sync(SyncMode.Reliable)] public ulong Id;
}

/// <summary>
/// An event of an animator state ("Hit" at 40 % of "Attack", set in the Animator window) or of a clip ("Opened" at
/// 1.4 s, set in the Animation window, with an optional number and text). Gameplay events (Server ticked) are emitted
/// in the server's world, cosmetic ones (footsteps, sounds) in every client's world. When clips are mixed, an event
/// comes only from a clip that weighs at least its clip's event weight (0.5 by default), and once per pass.
/// Handle it like any event: <c>[Handler] void OnAnimation(in AnimationEvent e)</c>.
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
    /// <summary>The animator state it belongs to (empty for a clip played by <see cref="AnimationPlayer"/>).</summary>
    public FixedString64 State;
    /// <summary>The clip event's number (0 for events of animator states).</summary>
    public float Value;
    /// <summary>The clip event's text (empty for events of animator states).</summary>
    public FixedString64 Text;
    /// <summary>The clip it belongs to (empty for events of animator states).</summary>
    public FixedString64 Clip;
}
