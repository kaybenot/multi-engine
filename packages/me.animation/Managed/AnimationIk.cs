using System.Numerics;

namespace MultiEngine;

/// <summary>How an IK goal (<see cref="AnimationIk"/>) bends its bones.</summary>
public enum IkSolver : uint
{
    /// <summary>The goal is off.</summary>
    Off = 0,
    /// <summary>The end bone, its parent and grandparent (a hand: forearm and upper arm; a foot: shin and thigh) reach the
    /// target, the middle joint bending towards the pole.</summary>
    TwoBone = 1,
    /// <summary>FABRIK over the bones above the end bone (default 3): a tail, a spine reaching for a point.</summary>
    Chain = 2,
    /// <summary>CCD over the bones above the end bone (default 3).</summary>
    Ccd = 3,
    /// <summary>The end bone's axis points at the target, the turn spread over the bones ending with it (default 1: a head
    /// looking at something; 3: neck and spine join in).</summary>
    Aim = 4,
}

/// <summary>
/// Run-time inverse kinematics of a skinned <c>Model</c>, solved by each client on the pose it shows: four goals, in order,
/// after the animator's layers, an action's clip and an action's aim (<see cref="AnimationAim"/>). Only what a client shows
/// changes: the server never poses bones, so hits and other gameplay do not see it (an action's aim, which hits do follow,
/// is set in the .action). Set goals with <see cref="Animation.SetIkGoal"/> on a client every frame their targets move;
/// targets and poles are world positions. Not replicated: each world keeps its own.
/// C++: me::AnimationIk, same name and layout.
/// </summary>
/// <example>
/// <code>
/// // client: the head looks at the locked-on enemy, the neck and the upper spine helping
/// Animation.SetIkGoal(hero, 0, "mixamorig:Head", IkSolver.Aim, enemyHead, weight: 0.8f, chain: 3, axis: new Vector3(0, 0, 1));
/// // client: the left hand on a ledge, the elbow out to the side
/// Animation.SetIkGoal(hero, 1, "mixamorig:LeftHand", IkSolver.TwoBone, ledgePoint, pole: elbowHint);
/// // later: the goal fades out
/// Animation.ClearIkGoal(hero, 1);
/// </code>
/// </example>
[Component("MultiEngine.AnimationIk")]
public partial struct AnimationIk : IComponent
{
    /// <summary>How many goals an entity has.</summary>
    public const int Goals = 4;
    /// <summary>Goal 0: hash of the end bone's name (<see cref="AnimationParameters.Hash"/>; 0: off).</summary>
    public uint Bone0;
    /// <summary>Goal 0: <see cref="IkSolver"/>.</summary>
    public uint Solver0;
    /// <summary>Goal 0: how many bones turn (0: the solver's default).</summary>
    public uint Chain0;
    /// <summary>Goal 0: 1 = <see cref="Pole0"/> is set.</summary>
    public uint Flags0;
    /// <summary>Goal 0: 0..1, how much of the solved pose (reached over <see cref="Fade"/>).</summary>
    public float Weight0;
    /// <summary>Goal 0: where the end bone goes (or points), world space.</summary>
    public Vector3 Target0;
    /// <summary>Goal 0: where the middle joint bends towards (TwoBone), world space.</summary>
    public Vector3 Pole0;
    /// <summary>Goal 0: Aim: the end bone's own axis that points at the target (zero: +Y, along the bone).</summary>
    public Vector3 Axis0;
    /// <summary>Goal 1: hash of the end bone's name (<see cref="AnimationParameters.Hash"/>; 0: off).</summary>
    public uint Bone1;
    /// <summary>Goal 1: <see cref="IkSolver"/>.</summary>
    public uint Solver1;
    /// <summary>Goal 1: how many bones turn (0: the solver's default).</summary>
    public uint Chain1;
    /// <summary>Goal 1: 1 = <see cref="Pole1"/> is set.</summary>
    public uint Flags1;
    /// <summary>Goal 1: 0..1, how much of the solved pose (reached over <see cref="Fade"/>).</summary>
    public float Weight1;
    /// <summary>Goal 1: where the end bone goes (or points), world space.</summary>
    public Vector3 Target1;
    /// <summary>Goal 1: where the middle joint bends towards (TwoBone), world space.</summary>
    public Vector3 Pole1;
    /// <summary>Goal 1: Aim: the end bone's own axis that points at the target (zero: +Y, along the bone).</summary>
    public Vector3 Axis1;
    /// <summary>Goal 2: hash of the end bone's name (<see cref="AnimationParameters.Hash"/>; 0: off).</summary>
    public uint Bone2;
    /// <summary>Goal 2: <see cref="IkSolver"/>.</summary>
    public uint Solver2;
    /// <summary>Goal 2: how many bones turn (0: the solver's default).</summary>
    public uint Chain2;
    /// <summary>Goal 2: 1 = <see cref="Pole2"/> is set.</summary>
    public uint Flags2;
    /// <summary>Goal 2: 0..1, how much of the solved pose (reached over <see cref="Fade"/>).</summary>
    public float Weight2;
    /// <summary>Goal 2: where the end bone goes (or points), world space.</summary>
    public Vector3 Target2;
    /// <summary>Goal 2: where the middle joint bends towards (TwoBone), world space.</summary>
    public Vector3 Pole2;
    /// <summary>Goal 2: Aim: the end bone's own axis that points at the target (zero: +Y, along the bone).</summary>
    public Vector3 Axis2;
    /// <summary>Goal 3: hash of the end bone's name (<see cref="AnimationParameters.Hash"/>; 0: off).</summary>
    public uint Bone3;
    /// <summary>Goal 3: <see cref="IkSolver"/>.</summary>
    public uint Solver3;
    /// <summary>Goal 3: how many bones turn (0: the solver's default).</summary>
    public uint Chain3;
    /// <summary>Goal 3: 1 = <see cref="Pole3"/> is set.</summary>
    public uint Flags3;
    /// <summary>Goal 3: 0..1, how much of the solved pose (reached over <see cref="Fade"/>).</summary>
    public float Weight3;
    /// <summary>Goal 3: where the end bone goes (or points), world space.</summary>
    public Vector3 Target3;
    /// <summary>Goal 3: where the middle joint bends towards (TwoBone), world space.</summary>
    public Vector3 Pole3;
    /// <summary>Goal 3: Aim: the end bone's own axis that points at the target (zero: +Y, along the bone).</summary>
    public Vector3 Axis3;
    /// <summary>Seconds a goal's weight takes from 0 to 1 and back (0: at once).</summary>
    public float Fade;

    /// <summary>No goals; weights change over 0.15 s.</summary>
    public AnimationIk()
    {
        Fade = 0.15f;
    }
}

/// <summary>
/// The aim of a running action on a client's pose, written every frame by package me.actions for each entity it shows
/// running an action with <c>"aim"</c> (game code leaves it alone): the chain's bones turn about their joints by their
/// share of the rotation <see cref="Yaw"/> after <see cref="Pitch"/>, the way the action's swept volumes turn on the
/// server. Not replicated. C++: me::AnimationAim, same name and layout.
/// </summary>
[Component("MultiEngine.AnimationAim")]
public partial struct AnimationAim : IComponent
{
    /// <summary>Hash of bone 0 of the chain (parents first; 0: unused).</summary>
    public uint Bone0;
    /// <summary>Hash of bone 1.</summary>
    public uint Bone1;
    /// <summary>Hash of bone 2.</summary>
    public uint Bone2;
    /// <summary>Hash of bone 3.</summary>
    public uint Bone3;
    /// <summary>Bone 0's share of the rotation.</summary>
    public float Weight0;
    /// <summary>Bone 1's share.</summary>
    public float Weight1;
    /// <summary>Bone 2's share.</summary>
    public float Weight2;
    /// <summary>Bone 3's share.</summary>
    public float Weight3;
    /// <summary>Around the model's +X (radians; positive: up), already scaled by the action's blend.</summary>
    public float Pitch;
    /// <summary>Around +Y (radians; positive: to the left), already scaled by the action's blend.</summary>
    public float Yaw;
}
