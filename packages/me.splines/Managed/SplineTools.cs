using System;
using System.Numerics;

namespace MultiEngine;

/// <summary>How what is on a curve is turned.</summary>
public enum SplineAlign : uint
{
    /// <summary>With the curve, uphill and in its banks too.</summary>
    Along = 0,
    /// <summary>To where the curve goes, but standing straight: posts, trees, people who walk.</summary>
    Upright = 1,
    /// <summary>Not at all: as its own rotation says.</summary>
    Keep = 2,
}

/// <summary>What can be bumped into along a curve.</summary>
public enum SplineCollision : uint
{
    /// <summary>Nothing.</summary>
    None = 0,
    /// <summary>A box for every object; boxes along the curve for a bent model.</summary>
    Box = 1,
    /// <summary>A capsule standing in every object (<see cref="SplineObjects"/> only).</summary>
    Capsule = 2,
}

/// <summary>Options of <see cref="SplineObjects"/> and <see cref="SplineMesh"/>.</summary>
[Flags]
public enum SplineToolFlags : uint
{
    /// <summary>None.</summary>
    None = 0,
    /// <summary>It casts no shadows.</summary>
    NoShadowCasting = 1u << 0,
    /// <summary>The spacing (the length of a piece) stays as it is, and what is left over at the end stays empty. Otherwise it is changed a little so that the last one ends where the curve does.</summary>
    KeepSpacing = 1u << 1,
}

/// <summary>
/// A model every few meters along a curve (C++: me::SplineObjects, package me.splines): posts, lamps, trees by a road.
/// None of them is an entity; the server and every client work out the same ones.
/// </summary>
/// <example>
/// <code>
/// // a lamp every 12 m beside a road, all of them solid
/// World.Add(lamps, new SplineObjects { Spline = road, Mesh = lampModel, Spacing = 12, Offset = new(3.5f, 0, 0), Collision = SplineCollision.Capsule });
/// </code>
/// </example>
[Component("MultiEngine.SplineObjects")]
public partial struct SplineObjects : IComponent
{
    /// <summary>The entity with the <see cref="MultiEngine.Spline"/>; none: this one.</summary>
    [Sync(SyncMode.Reliable)] public EntityId Spline;
    /// <summary>The model.</summary>
    [Sync(SyncMode.Reliable), AssetType(AssetKind.Model)] public AssetRef Mesh;
    /// <summary>A material for all of it; none: the model's own.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Material;
    /// <summary>Meters from one to the next, along the curve.</summary>
    [Sync(SyncMode.Reliable)] public float Spacing;
    /// <summary>Meters left empty at the start of the curve.</summary>
    [Sync(SyncMode.Reliable)] public float Start;
    /// <summary>Meters left empty at its end.</summary>
    [Sync(SyncMode.Reliable)] public float End;
    /// <summary>Meters from the curve: right, up and back.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Offset;
    /// <summary>Radians the model is turned: pitch (X), yaw (Y), roll (Z).</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Rotation;
    /// <summary>How they are turned.</summary>
    [Sync(SyncMode.Reliable)] public SplineAlign Align;
    /// <summary>Each has a size between this ...</summary>
    [Sync(SyncMode.Reliable)] public float ScaleMin;
    /// <summary>... and this one.</summary>
    [Sync(SyncMode.Reliable)] public float ScaleMax;
    /// <summary>Meters each may stand off its place, along the curve.</summary>
    [Sync(SyncMode.Reliable)] public float RandomAlong;
    /// <summary>Meters each may stand off its place, to either side.</summary>
    [Sync(SyncMode.Reliable)] public float RandomAside;
    /// <summary>Radians each may be turned about its up axis, either way.</summary>
    [Sync(SyncMode.Reliable)] public float RandomYaw;
    /// <summary>Another number gives other random places, sizes and turns.</summary>
    [Sync(SyncMode.Reliable)] public uint Seed;
    /// <summary>What can be bumped into.</summary>
    [Sync(SyncMode.Reliable)] public SplineCollision Collision;
    /// <summary>Meters at scale 1: the box, or a capsule X wide and Y high.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 CollisionSize;
    /// <summary>Its middle, from where the object stands.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 CollisionCenter;
    /// <summary>Shadows, spacing.</summary>
    [Sync(SyncMode.Reliable)] public SplineToolFlags Flags;
    /// <summary>Rendering layers, as <c>Model.Layers</c>.</summary>
    [Sync(SyncMode.Reliable)] public uint Layers;

    /// <summary>One every 4 m, standing straight, without collision.</summary>
    public SplineObjects()
    {
        Spacing = 4;
        Align = SplineAlign.Upright;
        ScaleMin = ScaleMax = 1;
        Seed = 1;
        CollisionSize = new Vector3(0.3f, 2, 0.3f);
        CollisionCenter = new Vector3(0, 1, 0);
        Layers = 1;
    }
}

/// <summary>
/// A model repeated along a curve and bent to it (C++: me::SplineMesh, package me.splines): rails, guard rails, pipes, walls,
/// bridges. The model bends only where it has vertices, so a long piece needs some along its length.
/// </summary>
/// <example>
/// <code>
/// World.Add(rail, new SplineMesh { Spline = road, Mesh = guardRail, Offset = new(4, 0, 0), Collision = SplineCollision.Box, CollisionSize = new(0.2f, 1, 0) });
/// </code>
/// </example>
[Component("MultiEngine.SplineMesh")]
public partial struct SplineMesh : IComponent
{
    /// <summary>The entity with the <see cref="MultiEngine.Spline"/>; none: this one.</summary>
    [Sync(SyncMode.Reliable)] public EntityId Spline;
    /// <summary>The model of one piece.</summary>
    [Sync(SyncMode.Reliable), AssetType(AssetKind.Model)] public AssetRef Mesh;
    /// <summary>A material for all of it; none: the model's own.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Material;
    /// <summary>Which way the model is long: 0 = Z, 1 = X.</summary>
    [Sync(SyncMode.Reliable)] public uint Axis;
    /// <summary>Meters one piece takes; 0 = as long as the model.</summary>
    [Sync(SyncMode.Reliable)] public float Length;
    /// <summary>Meters left empty at the start of the curve.</summary>
    [Sync(SyncMode.Reliable)] public float Start;
    /// <summary>Meters left empty at its end.</summary>
    [Sync(SyncMode.Reliable)] public float End;
    /// <summary>Meters from the curve: right and up (Z is not used).</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Offset;
    /// <summary>Of its width and height.</summary>
    [Sync(SyncMode.Reliable)] public float Scale;
    /// <summary>What can be bumped into: nothing or boxes along the curve, which one can also walk on.</summary>
    [Sync(SyncMode.Reliable)] public SplineCollision Collision;
    /// <summary>Width and height of the boxes in meters, at scale 1 (Z is not used).</summary>
    [Sync(SyncMode.Reliable)] public Vector3 CollisionSize;
    /// <summary>Their middle: right and up in the model.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 CollisionCenter;
    /// <summary>Shadows, length of the pieces.</summary>
    [Sync(SyncMode.Reliable)] public SplineToolFlags Flags;
    /// <summary>Rendering layers, as <c>Model.Layers</c>.</summary>
    [Sync(SyncMode.Reliable)] public uint Layers;

    /// <summary>Pieces as long as the model, without collision.</summary>
    public SplineMesh()
    {
        Scale = 1;
        CollisionSize = new Vector3(1, 1, 0);
        CollisionCenter = new Vector3(0, 0.5f, 0);
        Layers = 1;
    }
}

/// <summary>What a <see cref="SplineFollow"/> does at the end of the curve.</summary>
public enum SplineFollowMode : uint
{
    /// <summary>It stops.</summary>
    Once = 0,
    /// <summary>From the start again; round and round on a closed curve.</summary>
    Loop = 1,
    /// <summary>Back again.</summary>
    PingPong = 2,
}

/// <summary>Who moves the entity of a <see cref="SplineFollow"/>.</summary>
public enum SplineFollowRun : uint
{
    /// <summary>The server: everybody sees it at the same place, and bodies ride on it.</summary>
    Server = 0,
    /// <summary>Every client by itself, nothing is sent: cameras, birds, what is only looked at.</summary>
    Clients = 1,
}

/// <summary>
/// Moves its entity along a curve (C++: me::SplineFollow, package me.splines): platforms, trains, a camera's flight.
/// Either at a speed, or in a <see cref="Duration"/> with a <see cref="Progress"/> curve.
/// </summary>
/// <example>
/// <code>
/// // a flight along the way in 8 seconds that starts and ends gently, looking at the castle
/// World.Add(camera, new SplineFollow { Spline = way, Duration = 8, Progress = Curve.Smooth((0, 0), (1, 1)),
///                                      Mode = SplineFollowMode.Once, Run = SplineFollowRun.Clients, LookAt = castle });
/// </code>
/// </example>
[Component("MultiEngine.SplineFollow")]
public partial struct SplineFollow : IComponent
{
    /// <summary>The entity with the <see cref="MultiEngine.Spline"/> (not this one: its curve would move with it).</summary>
    [Sync(SyncMode.Reliable)] public EntityId Spline;
    /// <summary>m/s, negative: backwards. Not used when <see cref="Duration"/> is set.</summary>
    [Sync(SyncMode.Reliable)] public float Speed;
    /// <summary>Seconds from one end to the other; 0 = <see cref="Speed"/> counts.</summary>
    [Sync(SyncMode.Reliable)] public float Duration;
    /// <summary>With <see cref="Duration"/>: how far along it is (0..1) at which part of the time (0..1). Without keys: evenly.</summary>
    [Sync(SyncMode.Reliable)] public Curve Progress;
    /// <summary>Seconds it is on its way. Goes on by itself; set it to move the entity. Not sent: a client has its own.</summary>
    public float Time;
    /// <summary>What it does at the end.</summary>
    [Sync(SyncMode.Reliable)] public SplineFollowMode Mode;
    /// <summary>How it is turned.</summary>
    [Sync(SyncMode.Reliable)] public SplineAlign Align;
    /// <summary>Who moves it.</summary>
    [Sync(SyncMode.Reliable)] public SplineFollowRun Run;
    /// <summary>1 = it stays where it is.</summary>
    [Sync(SyncMode.Reliable)] public uint Paused;
    /// <summary>Meters from the curve: right, up and back.</summary>
    [Sync(SyncMode.Reliable)] public Vector3 Offset;
    /// <summary>It is turned to this entity all the time (cameras); none: as <see cref="Align"/> says.</summary>
    [Sync(SyncMode.Reliable)] public EntityId LookAt;

    /// <summary>Round and round at 2 m/s, moved by the server.</summary>
    public SplineFollow()
    {
        Speed = 2;
        Mode = SplineFollowMode.Loop;
    }
}
