namespace MultiEngine;

/// <summary>What a <see cref="Ragdoll"/> does besides moving the bones.</summary>
[System.Flags]
public enum RagdollFlags : uint
{
    /// <summary>The entity stays where it is, and a humanoid gets a body for each of its named bones.</summary>
    None = 0,
    /// <summary>The entity's position follows its fallen body (only while <see cref="Ragdoll.Balance"/> is 0): it gets up where it lies.</summary>
    Follow = 1,
    /// <summary>A humanoid gets a body for every bone that is large enough (<see cref="Ragdoll.MinSize"/>), not only for the named ones.</summary>
    AllBones = 2,
}

/// <summary>
/// A ragdoll of the entity's skinned <c>Model</c>. Switched on (<see cref="Active"/>, or
/// <see cref="Animation.StartRagdoll"/>), the server makes a physics body per bone that matters from the model's skeleton,
/// joined with the limits of its rig, in the pose and with the speed it has at that moment; every client puts the bones where
/// the bodies are. <see cref="Strength"/> above 0 drives motors in the joints to the pose the animation goes on playing, and
/// <see cref="Balance"/> holds the hips up: a character that staggers when hit and keeps its feet. Both may change at any time.
/// Switched off, the bodies go and the model blends back to its animation. Every value is a default to change. Needs package
/// me.physics. C++: me::Ragdoll, same name and layout.
/// </summary>
/// <example>
/// <code>
/// // server or prefab: a heavy brute, ready to become a ragdoll
/// World.Add(brute, new Ragdoll { Mass = 180f, Fade = 0.5f });
/// // wounded: it weakens and sinks to the ground over a few seconds
/// ref var ragdoll = ref World.Get&lt;Ragdoll&gt;(brute);
/// ragdoll.Strength = ragdoll.Balance = health;
/// </code>
/// </example>
[Component("MultiEngine.Ragdoll")]
public partial struct Ragdoll : IComponent
{
    /// <summary>1 = a ragdoll now, 0 = animated.</summary>
    [Sync(SyncMode.Reliable)] public uint Active;
    /// <summary>Of the joints' motors: 0 limp, 1 a person's strength; more is stiffer.</summary>
    public float Strength;
    /// <summary>Of what holds the root body (the hips) where the animation has it: 0 nothing, 1 it stands. Below about 0.3 it sinks.</summary>
    public float Balance;
    /// <summary>kg of all bodies together, shared out by their volume.</summary>
    public float Mass;
    /// <summary>N·m of a joint's motor at strength 1; 0 = from the mass and the model's size.</summary>
    public float Torque;
    /// <summary>N that hold the root body at balance 1; 0 = four times the weight.</summary>
    public float Force;
    /// <summary>Hz: how stiffly the motors go to the pose.</summary>
    public float Frequency;
    /// <summary>Of the motors: 1 = no overshoot, less keeps swinging.</summary>
    public float Damping;
    /// <summary>N·m that resist a limp joint's turning.</summary>
    public float Friction;
    /// <summary>Radians a bone without a limit in the rig swings to each side.</summary>
    public float Swing;
    /// <summary>Radians a bone without a limit in the rig twists each way.</summary>
    public float Twist;
    /// <summary>Bones smaller than this part of the model get no body (humanoids: with <see cref="RagdollFlags.AllBones"/>).</summary>
    public float MinSize;
    /// <summary>Seconds back to the animation when it is switched off.</summary>
    [Sync(SyncMode.Reliable)] public float Fade;
    /// <summary>Collision layer of the bodies (Project Settings, Physics): give them one that ignores itself to switch off collisions between limbs.</summary>
    public uint Layer;
    /// <summary><see cref="RagdollFlags"/>.</summary>
    public RagdollFlags Flags;
    /// <summary>
    /// The bodies are at least this many times as hard to turn as across their length. Thin limbs spin about their own line with
    /// almost no resistance, which makes strong motors shake; lower it only for limp ragdolls.
    /// </summary>
    public float Inertia;
    /// <summary>How many times per step the physics solver works on the joints (0 = as on others). Strong motors need about 20.</summary>
    public uint Iterations;

    /// <summary>Switched off; 75 kg, limp, the limits of the model's rig.</summary>
    public Ragdoll()
    {
        Mass = 75f;
        Frequency = 8f;
        Damping = 1f;
        Friction = 1f;
        Swing = 0.7853982f;
        Twist = 0.5235988f;
        MinSize = 0.05f;
        Fade = 0.3f;
        Flags = RagdollFlags.Follow;
        Inertia = 2f;
        Iterations = 20;
    }

    /// <summary>True while it is a ragdoll.</summary>
    public readonly bool IsActive => Active != 0;
}

/// <summary>
/// A body of an entity's <see cref="Ragdoll"/>, made and removed by the server with it. What touches or hits one belongs to
/// <see cref="Owner"/>. C++: me::RagdollPart, same name and layout.
/// </summary>
[Component("MultiEngine.RagdollPart")]
public partial struct RagdollPart : IComponent
{
    /// <summary>The entity with the ragdoll.</summary>
    [Sync(SyncMode.Reliable)] public EntityId Owner;
    /// <summary>Hash of the name of the bone it moves (<see cref="AnimationParameters.Hash"/>); 0 = a helper of the ragdoll, a joint without a body.</summary>
    [Sync(SyncMode.Reliable)] public uint Bone;
    /// <summary>The bone's axis the body's +Y runs along: 0 x, 1 y, 2 z.</summary>
    [Sync(SyncMode.Reliable)] public uint Axis;
}
