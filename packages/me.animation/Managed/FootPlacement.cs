namespace MultiEngine;

/// <summary>What <see cref="FootPlacement"/> does besides moving the feet up and down.</summary>
[System.Flags]
public enum FootPlacementFlags : uint
{
    /// <summary>Only heights: the feet keep the clip's turn.</summary>
    None = 0,
    /// <summary>The feet tilt to the ground's slope (at most <see cref="FootPlacement.MaxSlope"/>).</summary>
    Align = 1,
}

/// <summary>
/// Automatic foot placement: each client casts a ray down under each foot of the entity's skinned <c>Model</c> and bends
/// the legs (two-bone IK) so the feet stand on what it hits (stairs, slopes, rocks), lowering the hips for the lower
/// foot and tilting the feet to the slope. Solved on the pose a client shows, after the animator, an action's clip and
/// aim, and before <see cref="AnimationIk"/>; the server never poses bones, so gameplay does not see it. Needs two-bone
/// legs (the humanoid profile's feet, or the bones named in <see cref="LeftFoot"/> / <see cref="RightFoot"/>) and the
/// physics package (the rays hit colliders). Add it to a character's prefab; set <see cref="Weight"/> to 0 to switch it
/// off (a ragdoll, a cutscene). C++: me::FootPlacement, same name and layout.
/// </summary>
/// <example>
/// <code>
/// // server or prefab: a character whose feet follow stairs and slopes
/// World.Add(hero, new FootPlacement());
/// // a mount whose legs are not humanoid: name its ankle bones
/// World.Add(horse, new FootPlacement { LeftFoot = AnimationParameters.Hash("FrontLeftHoof"), RightFoot = AnimationParameters.Hash("FrontRightHoof") });
/// </code>
/// </example>
[Component("MultiEngine.FootPlacement")]
public partial struct FootPlacement : IComponent
{
    /// <summary>0..1: how much of the placed pose (0: off). Changes are reached at <see cref="Speed"/>.</summary>
    public float Weight;
    /// <summary>Hash of the left ankle bone's name (<see cref="AnimationParameters.Hash"/>; 0: the humanoid profile's LeftFoot).</summary>
    public uint LeftFoot;
    /// <summary>Hash of the right ankle bone's name (0: the humanoid profile's RightFoot).</summary>
    public uint RightFoot;
    /// <summary>Meters above the character's ground a ray starts: the highest a foot goes up (a step).</summary>
    public float StepUp;
    /// <summary>Meters below the character's ground a ray reaches: the deepest a foot, and the hips, go down.</summary>
    public float StepDown;
    /// <summary>How quickly the feet follow the ground (1 / seconds; higher: snappier).</summary>
    public float Speed;
    /// <summary>Degrees a foot tilts at most to the slope.</summary>
    public float MaxSlope;
    /// <summary>Physics layers that count as ground (bit n: layer n).</summary>
    public uint Layers;
    /// <summary><see cref="FootPlacementFlags"/>.</summary>
    public FootPlacementFlags Flags;

    /// <summary>On, humanoid feet, steps of 45 cm up and down, the feet tilted to slopes up to 40 degrees.</summary>
    public FootPlacement()
    {
        Weight = 1f;
        StepUp = 0.45f;
        StepDown = 0.45f;
        Speed = 14f;
        MaxSlope = 40f;
        Layers = uint.MaxValue;
        Flags = FootPlacementFlags.Align;
    }
}
