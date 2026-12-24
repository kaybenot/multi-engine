using System.Numerics;

namespace MultiEngine;

/// <summary>How a <see cref="NavAgent"/> moves.</summary>
public enum NavMotion : uint
{
    /// <summary>The navigation system moves the <see cref="Transform"/> along the mesh (crowds; no physics, cheapest).</summary>
    Direct = 0,
    /// <summary>The navigation system sets <c>CharacterController.Move</c> and physics moves the character (steps, slopes, collisions).</summary>
    CharacterController = 1,
}

/// <summary>How much a <see cref="NavAgent"/> cares about other agents.</summary>
public enum NavQuality : byte
{
    /// <summary>Walks through other agents.</summary>
    None = 0,
    /// <summary>Keeps a little apart from them (cheap).</summary>
    Separation = 1,
    /// <summary>Plans its velocity around theirs (reciprocal avoidance).</summary>
    Avoidance = 2,
}

/// <summary>What a <see cref="NavAgent"/> is doing (<see cref="NavAgentState.Status"/>).</summary>
public enum NavStatus : uint
{
    /// <summary>No destination.</summary>
    Idle = 0,
    /// <summary>Its path is being computed (path finding has a fixed budget per tick).</summary>
    Pending = 1,
    /// <summary>Walking.</summary>
    Moving = 2,
    /// <summary>At the destination (or as close as it can get).</summary>
    Arrived = 3,
    /// <summary>It cannot go there: see <see cref="NavAgentState.FailReason"/>.</summary>
    Failed = 4,
    /// <summary>On a <see cref="NavLink"/>: crossing it, or waiting for <see cref="Navigation.CompleteLink"/>.</summary>
    OnLink = 5,
}

/// <summary>Why a <see cref="NavAgent"/> failed (<see cref="NavAgentState.FailReason"/>, <see cref="NavFailed"/>).</summary>
public enum NavFailReason : uint
{
    /// <summary>It did not fail.</summary>
    None = 0,
    /// <summary>The map has no navigation mesh for the agent's type: bake it (Window &gt; Tools &gt; Navigation).</summary>
    NoNavMesh = 1,
    /// <summary>The agent is not on (or near) the mesh.</summary>
    StartOffMesh = 2,
    /// <summary>Nothing walkable near the destination.</summary>
    TargetOffMesh = 3,
    /// <summary>The destination cannot be reached (another island, a closed area).</summary>
    NoPath = 4,
    /// <summary>Not a failure: the destination cannot be reached, so the agent walks as close as it can and arrives there
    /// (<see cref="NavStatus.Arrived"/> with this reason).</summary>
    Partial = 5,
}

/// <summary>What a <see cref="NavDestination"/> asks for.</summary>
public enum NavDestinationMode : uint
{
    /// <summary>Walk to <see cref="NavDestination.Target"/>.</summary>
    Move = 0,
    /// <summary>Stop where it is.</summary>
    Stop = 1,
}

/// <summary>The shape of a <see cref="NavObstacle"/> or a <see cref="NavModifier"/>.</summary>
public enum NavShape : uint
{
    /// <summary>A box: <c>Size</c> is its full size, turned with the Transform's yaw.</summary>
    Box = 0,
    /// <summary>An upright cylinder: <c>Size.X</c> is the diameter, <c>Size.Y</c> the height.</summary>
    Cylinder = 1,
}

/// <summary>What a <see cref="NavModifier"/> does to the mesh inside it.</summary>
public enum NavModifierMode : uint
{
    /// <summary>The mesh inside gets <see cref="NavModifier.Area"/>.</summary>
    Area = 0,
    /// <summary>No mesh inside.</summary>
    Cut = 1,
}

/// <summary>
/// An entity that walks on the navigation mesh (C++: me::NavAgent, package me.navigation). Server only:
/// add it with a <see cref="Transform"/>, then give it somewhere to go with <see cref="Navigation.SetDestination"/>.
/// The navigation system moves it (<see cref="NavMotion.Direct"/>) or its <c>CharacterController</c>, avoids
/// other agents and reports what it does in <see cref="NavAgentState"/> and events (<see cref="NavArrived"/>, ...).
/// </summary>
/// <example>
/// <code>
/// var npc = World.Create();
/// World.Add(npc, new Transform { Position = spawn, Rotation = Quaternion.Identity, Scale = Vector3.One });
/// World.Add(npc, new NavAgent { AgentType = NavAgentTypes.Humanoid, Speed = 3.5f });
/// Navigation.SetDestination(npc, market);
/// </code>
/// </example>
[Component("MultiEngine.NavAgent")]
public partial struct NavAgent : IComponent
{
    /// <summary>Which agent type it is (Project Settings &gt; Navigation): <c>NavAgentTypes.Humanoid</c>, ...</summary>
    public uint AgentType;
    /// <summary>Walking speed in m/s.</summary>
    public float Speed;
    /// <summary>How fast it gets to its speed (and slows down), m/s².</summary>
    public float Acceleration;
    /// <summary>How fast it turns towards where it walks, degrees per second.</summary>
    public float AngularSpeed;
    /// <summary>It has arrived this close to the destination, in meters.</summary>
    public float StoppingDistance;
    /// <summary>Areas it may walk on (bit i = area i, <see cref="NavAreaMask"/>; all by default).</summary>
    public uint AreaMask;
    /// <summary>Direct (the system moves the Transform) or CharacterController (physics moves it).</summary>
    public NavMotion Motion;
    /// <summary>0 = most important (others give way to it), 99 = gives way to everyone.</summary>
    public byte AvoidancePriority;
    /// <summary>How much it cares about other agents.</summary>
    public NavQuality Quality;
    /// <summary>1: crosses <see cref="NavLink"/>s by itself (a straight line); 0: waits on them until game code calls <see cref="Navigation.CompleteLink"/>.</summary>
    public byte AutoTraverseLinks;
    /// <summary>Not used.</summary>
    public byte Reserved;

    /// <summary>A humanoid walking at 3.5 m/s that avoids others.</summary>
    public NavAgent()
    {
        AgentType = 0;
        Speed = 3.5f;
        Acceleration = 8f;
        AngularSpeed = 540f;
        StoppingDistance = 0.1f;
        AreaMask = uint.MaxValue;
        Motion = NavMotion.Direct;
        AvoidancePriority = 50;
        Quality = NavQuality.Avoidance;
        AutoTraverseLinks = 1;
        Reserved = 0;
    }
}

/// <summary>
/// Where a <see cref="NavAgent"/> goes (C++: me::NavDestination). Game code writes it, usually through
/// <see cref="Navigation.SetDestination"/>: a new <see cref="Version"/> is a new request.
/// </summary>
[Component("MultiEngine.NavDestination")]
public partial struct NavDestination : IComponent
{
    /// <summary>The destination in world space.</summary>
    public WorldPosition Target;
    /// <summary>Changes with every request (the system compares it with the last one it saw).</summary>
    public uint Version;
    /// <summary>Move or Stop.</summary>
    public NavDestinationMode Mode;
}

/// <summary>
/// What the navigation system says about a <see cref="NavAgent"/> (C++: me::NavAgentState). Read it; the
/// system overwrites it every tick.
/// </summary>
[Component("MultiEngine.NavAgentState")]
public partial struct NavAgentState : IComponent
{
    /// <summary>Idle, Pending, Moving, Arrived, Failed or OnLink.</summary>
    public NavStatus Status;
    /// <summary>Why it failed (<see cref="NavStatus.Failed"/>).</summary>
    public NavFailReason FailReason;
    /// <summary>The polygon of the mesh it stands on (0: off the mesh).</summary>
    public ulong Poly;
    /// <summary>Where steering wants to go, m/s.</summary>
    public Vector3 DesiredVelocity;
    /// <summary>Its velocity after avoiding others, m/s.</summary>
    public Vector3 Velocity;
    /// <summary>Meters left along its path (an estimate while the far part of a long path is not computed yet).</summary>
    public float RemainingDistance;
    /// <summary>A handle to its path in the navigation system (0: none).</summary>
    public uint Path;
    /// <summary>OnLink: the <see cref="NavLink"/> entity.</summary>
    public EntityId Link;
    /// <summary>Not used.</summary>
    public uint Reserved;

    /// <summary>True while it walks (or waits for its path).</summary>
    public readonly bool IsMoving => Status == NavStatus.Moving || Status == NavStatus.Pending || Status == NavStatus.OnLink;
}

/// <summary>
/// Something agents go around (C++: me::NavObstacle): a cart, a barricade, a door. Without
/// <see cref="Carve"/> agents only avoid it while walking; with it the mesh around it is rebuilt
/// (the tiles it touches) and paths go around it.
/// </summary>
[Component("MultiEngine.NavObstacle")]
public partial struct NavObstacle : IComponent
{
    /// <summary>Box or cylinder.</summary>
    public NavShape Shape;
    /// <summary>Box: full size. Cylinder: X = diameter, Y = height. Transform.Scale applies.</summary>
    public Vector3 Size;
    /// <summary>1: cut out of the mesh; 0: only avoided.</summary>
    public uint Carve;
    /// <summary>Carving: meters it has to move before the mesh is cut again.</summary>
    public float MoveThreshold;

    /// <summary>A 1 m box that is only avoided.</summary>
    public NavObstacle()
    {
        Shape = NavShape.Box;
        Size = Vector3.One;
        Carve = 0;
        MoveThreshold = 0.5f;
    }
}

/// <summary>
/// A volume that changes the navigation mesh inside it (C++: me::NavModifier): another area (a road
/// that is cheap, a swamp that is expensive, a door that can be closed with
/// <see cref="Navigation.SetAreaEnabled"/>) or a hole. Baked into the mesh.
/// </summary>
[Component("MultiEngine.NavModifier")]
public partial struct NavModifier : IComponent
{
    /// <summary>Box or cylinder.</summary>
    public NavShape Shape;
    /// <summary>Box: full size. Cylinder: X = diameter, Y = height. Transform.Scale applies.</summary>
    public Vector3 Size;
    /// <summary>Area (the mesh inside gets <see cref="Area"/>) or Cut (no mesh inside).</summary>
    public NavModifierMode Mode;
    /// <summary>The area (<c>NavAreas.*</c>).</summary>
    public uint Area;
    /// <summary>Agent types it applies to (bit i = type i; all by default).</summary>
    public uint AgentTypes;

    /// <summary>A 1 m box of area Walkable for every agent type.</summary>
    public NavModifier()
    {
        Shape = NavShape.Box;
        Size = Vector3.One;
        Mode = NavModifierMode.Area;
        Area = 0;
        AgentTypes = uint.MaxValue;
    }
}

/// <summary>
/// A connection the navigation mesh does not have by itself (C++: me::NavLink): a jump down a ledge, a gap,
/// a ladder, a teleport. Agents that reach its start get <see cref="NavLinkReached"/>; they cross it in a
/// straight line by themselves, or wait until game code (an animation, a ladder) calls
/// <see cref="Navigation.CompleteLink"/>. Baked into the mesh.
/// </summary>
[Component("MultiEngine.NavLink")]
public partial struct NavLink : IComponent
{
    /// <summary>Where it starts, relative to the entity's Transform.</summary>
    public Vector3 Start;
    /// <summary>Where it ends, relative to the entity's Transform.</summary>
    public Vector3 End;
    /// <summary>Width in meters (0: a point at each end).</summary>
    public float Width;
    /// <summary>1: both ways; 0: from <see cref="Start"/> to <see cref="End"/> only.</summary>
    public uint Bidirectional;
    /// <summary>Its area (<c>NavAreas.Jump</c> by default): agents without it in their mask do not use it.</summary>
    public uint Area;
    /// <summary>Agent types that may use it (bit i = type i).</summary>
    public uint AgentTypes;
    /// <summary>1: agents cross it by themselves (unless their <see cref="NavAgent.AutoTraverseLinks"/> is 0).</summary>
    public uint AutoTraverse;

    /// <summary>A two-way jump link 2 m forward.</summary>
    public NavLink()
    {
        Start = Vector3.Zero;
        End = new Vector3(0, 0, 2);
        Width = 0;
        Bidirectional = 1;
        Area = 3;
        AgentTypes = uint.MaxValue;
        AutoTraverse = 1;
    }
}

/// <summary>A <see cref="NavAgent"/> arrived at its destination (server).</summary>
/// <example>
/// <code>
/// [Handler]
/// void OnArrived(in NavArrived e) => Navigation.SetDestination(e.Entity, NextPatrolPoint(e.Entity));
/// </code>
/// </example>
[Event("MultiEngine.NavArrived")]
public partial struct NavArrived : IEvent
{
    /// <summary>The agent.</summary>
    public EntityId Entity;
}

/// <summary>A <see cref="NavAgent"/> cannot go where it was sent (server).</summary>
[Event("MultiEngine.NavFailed")]
public partial struct NavFailed : IEvent
{
    /// <summary>The agent.</summary>
    public EntityId Entity;
    /// <summary>Why.</summary>
    public NavFailReason Reason;
}

/// <summary>
/// A <see cref="NavAgent"/> got on a <see cref="NavLink"/> (server). If it waits (its or the link's auto
/// traverse is off), play the jump / climb and call <see cref="Navigation.CompleteLink"/> when done.
/// </summary>
[Event("MultiEngine.NavLinkReached")]
public partial struct NavLinkReached : IEvent
{
    /// <summary>The agent.</summary>
    public EntityId Entity;
    /// <summary>The link's entity.</summary>
    public EntityId Link;
    /// <summary>Where the agent got on (world).</summary>
    public WorldPosition Start;
    /// <summary>Where it gets off (world).</summary>
    public WorldPosition End;
}
