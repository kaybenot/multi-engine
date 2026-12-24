using System.Numerics;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>
/// A set of navigation areas (bit n = area n, 0..31) for agents and queries. Areas are named in Project
/// Settings &gt; Navigation &gt; Areas; the generated <c>NavAreas</c> class has a constant per name
/// (<c>NavAreas.Water</c> = its number). Queries take <c>NavAreaMask? areas = null</c>: null means every area.
/// </summary>
/// <param name="Bits">Bit n set = area n is in the set.</param>
/// <example>
/// <code>
/// var dry = NavAreaMask.All.Without(NavAreas.Water);
/// if (Navigation.SamplePosition(clicked, 2f, out var p, areas: dry)) ...
/// </code>
/// </example>
public readonly record struct NavAreaMask(uint Bits)
{
    /// <summary>Every area.</summary>
    public static NavAreaMask All => new(uint.MaxValue);

    /// <summary>One area.</summary>
    /// <param name="area">Area number 0..31 (e.g. <c>NavAreas.Walkable</c>).</param>
    public static NavAreaMask Of(uint area) => new(Bit(area));

    /// <summary>Two areas.</summary>
    /// <param name="a">An area number.</param>
    /// <param name="b">Another area number.</param>
    public static NavAreaMask Of(uint a, uint b) => new(Bit(a) | Bit(b));

    /// <summary>This set plus an area.</summary>
    /// <param name="area">Area number 0..31.</param>
    public NavAreaMask With(uint area) => new(Bits | Bit(area));

    /// <summary>This set without an area.</summary>
    /// <param name="area">Area number 0..31.</param>
    public NavAreaMask Without(uint area) => new(Bits & ~Bit(area));

    /// <summary>Whether the area is in the set.</summary>
    /// <param name="area">Area number 0..31.</param>
    public bool Contains(uint area) => (Bits & Bit(area)) != 0;

    private static uint Bit(uint area) => area < 32 ? 1u << (int)area : 0u;
}

/// <summary>A point on the navigation mesh.</summary>
/// <param name="Position">The point (on the mesh's surface).</param>
/// <param name="Poly">The polygon it is on.</param>
/// <param name="Area">The polygon's area (<c>NavAreas.*</c>).</param>
public readonly record struct NavPoint(WorldPosition Position, ulong Poly, uint Area);

/// <summary>Where a ray (<see cref="Navigation.Raycast"/>) or a line (<see cref="Navigation.Linecast"/>) met the navigation mesh.</summary>
/// <param name="Position">The point.</param>
/// <param name="Normal">Raycast: the surface's normal (up). Linecast: the normal of the edge that stopped the line (horizontal).</param>
/// <param name="Poly">The polygon there.</param>
/// <param name="Area">Its area.</param>
/// <param name="Distance">From the ray's origin / the line's start, in meters.</param>
public readonly record struct NavHit(WorldPosition Position, Vector3 Normal, ulong Poly, uint Area, float Distance);

/// <summary>
/// Navigation for game code (package me.navigation): sending agents somewhere, and queries on the
/// navigation mesh of the current map. Acts on the world whose code is running (<see cref="CurrentWorld"/>).
/// Agents run on the server; queries work on the server in every map instance and on clients only when
/// Project Settings &gt; Navigation &gt; "Navigation mesh on clients" is on (otherwise they throw).
/// </summary>
/// <remarks>
/// The engine has no click-to-move: a project builds it from these parts. On a client:
/// <c>Input.MousePosition</c> → <c>camera.ScreenPointToRay</c> → <see cref="Raycast"/> (a point you can walk to)
/// or <c>Physics.Raycast</c> + <see cref="SamplePosition"/> → the project's own RPC to the server → there
/// <see cref="SetDestination"/> (or <see cref="FindPath(WorldPosition, WorldPosition, Span{WorldPosition}, uint, NavAreaMask?)"/> for its own movement).
/// </remarks>
public static unsafe class Navigation
{
    // ---------------------------------------------------------------- agents

    /// <summary>Sends an agent somewhere (server): a new path is computed (within the per-tick budget), the agent walks.</summary>
    /// <param name="agent">An entity with a <see cref="NavAgent"/>.</param>
    /// <param name="target">The destination in world space (the nearest point of the mesh is used).</param>
    public static void SetDestination(EntityId agent, WorldPosition target)
    {
        ref var d = ref CurrentWorld.World.Add<NavDestination>(agent);  // the existing one, or a new one
        d.Target = target;
        d.Mode = NavDestinationMode.Move;
        d.Version++;
    }

    /// <summary>Stops an agent where it is (server). Its status becomes Idle.</summary>
    /// <param name="agent">An entity with a <see cref="NavAgent"/>.</param>
    public static void Stop(EntityId agent)
    {
        ref var d = ref CurrentWorld.World.Add<NavDestination>(agent);  // the existing one, or a new one
        d.Mode = NavDestinationMode.Stop;
        d.Version++;
    }

    [DllImport("me.navigation", EntryPoint = "meNavWarp")]
    private static extern int NativeWarp(void* host, uint entity, WorldPosition* position);

    /// <summary>
    /// Puts an agent somewhere else at once (server): a teleport, a respawn. Its Transform moves now; its path (if it
    /// was walking) is planned again from there.
    /// </summary>
    /// <param name="agent">An entity with a <see cref="NavAgent"/>.</param>
    /// <param name="position">Where (put on the mesh: the nearest point).</param>
    public static void Warp(EntityId agent, WorldPosition position)
    {
        if (!CurrentWorld.IsServer) throw new InvalidOperationException("Navigation.Warp: agents run on the server");
        if (NativeWarp(Host, agent.Value, &position) < 0) throw new InvalidOperationException("Navigation.Warp: the navigation package is not running in this map instance");
    }

    [DllImport("me.navigation", EntryPoint = "meNavCompleteLink")]
    private static extern int NativeCompleteLink(void* host, uint entity);

    [DllImport("me.navigation", EntryPoint = "meNavSetAreaEnabled")]
    private static extern int NativeSetAreaEnabled(void* host, uint volume, int enabled);

    [DllImport("me.navigation", EntryPoint = "meNavIsAreaEnabled")]
    private static extern int NativeIsAreaEnabled(void* host, uint volume);

    /// <summary>
    /// Lets an agent waiting on a <see cref="NavLink"/> go on (server): it is put at the link's end and walks on.
    /// Agents wait when their <see cref="NavAgent.AutoTraverseLinks"/> or the link's <see cref="NavLink.AutoTraverse"/>
    /// is 0 (a jump or a climb played by game code, see <see cref="NavLinkReached"/>).
    /// </summary>
    /// <param name="agent">An agent whose status is <see cref="NavStatus.OnLink"/>.</param>
    /// <example>
    /// <code>
    /// readonly Dictionary&lt;EntityId, double&gt; _landing = new();
    ///
    /// [Handler]
    /// void OnLinkReached(in NavLinkReached e) => _landing[e.Entity] = Net.Time + 0.8;  // the jump animation takes 0.8 s
    ///
    /// public override void OnTick(float dt)
    /// {
    ///     foreach (var (agent, at) in _landing.ToArray())
    ///         if (Net.Time &gt;= at) { Navigation.CompleteLink(agent); _landing.Remove(agent); }
    /// }
    /// </code>
    /// </example>
    public static void CompleteLink(EntityId agent)
    {
        if (!CurrentWorld.IsServer) throw new InvalidOperationException("Navigation.CompleteLink: agents run on the server");
        if (NativeCompleteLink(Host, agent.Value) < 0) throw new InvalidOperationException("Navigation.CompleteLink: the navigation package is not running in this map instance");
    }

    /// <summary>
    /// Switches the navigation mesh inside a <see cref="NavModifier"/> volume off (a closed door, a raised bridge, a
    /// collapsed floor) or on again, for every agent type, in this map instance only (server). Agents walking
    /// through it plan their paths again; queries skip it too. The mesh baked inside the volume is what is
    /// switched: give doors their own area (Project Settings &gt; Navigation &gt; Areas) so the volume's polygons are
    /// exactly the doorway.
    /// </summary>
    /// <param name="volume">An entity with a <see cref="NavModifier"/> (it may be <c>Static</c>).</param>
    /// <param name="enabled">False: nobody walks there; true: open again.</param>
    public static void SetAreaEnabled(EntityId volume, bool enabled)
    {
        if (!CurrentWorld.IsServer) throw new InvalidOperationException("Navigation.SetAreaEnabled: areas are switched on the server");
        if (NativeSetAreaEnabled(Host, volume.Value, enabled ? 1 : 0) < 0) throw new InvalidOperationException("Navigation.SetAreaEnabled: the navigation package is not running in this map instance");
    }

    [DllImport("me.navigation", EntryPoint = "meNavRebuild")]
    private static extern int NativeRebuild(void* host, WorldPosition* center, float radius);

    /// <summary>
    /// Makes the navigation mesh around a place again from what is there now (server): call it after something
    /// that belongs to the level was built or torn down while playing (<c>Static</c> entities with a Collider).
    /// It happens in the background, in this map instance only: agents walk on the old mesh until the new
    /// tiles are ready, usually a few ticks. Ground that is generated, or changed with <c>Terrain.Raise</c> and the
    /// others, needs no call. For things that come and go often a <see cref="NavObstacle"/> with
    /// <see cref="NavObstacle.Carve"/> is cheaper.
    /// </summary>
    /// <param name="center">The middle of what changed.</param>
    /// <param name="radius">How far it reaches (m).</param>
    /// <example>
    /// <code>
    /// EntityId wall = World.Current.Instantiate(prefab, position);
    /// Navigation.Rebuild(position, 6f);
    /// </code>
    /// </example>
    public static void Rebuild(WorldPosition center, float radius)
    {
        if (!CurrentWorld.IsServer) throw new InvalidOperationException("Navigation.Rebuild: the server makes the mesh");
        if (NativeRebuild(Host, &center, radius) < 0) throw new InvalidOperationException("Navigation.Rebuild: the navigation package is not running in this map instance");
    }

    /// <summary>Whether a <see cref="NavModifier"/> volume is switched on (<see cref="SetAreaEnabled"/>; server).</summary>
    /// <param name="volume">An entity with a <see cref="NavModifier"/>.</param>
    /// <returns>True unless it was switched off.</returns>
    public static bool IsAreaEnabled(EntityId volume) => CurrentWorld.IsServer && NativeIsAreaEnabled(Host, volume.Value) != 0;

    // ---------------------------------------------------------------- queries

    [DllImport("me.navigation", EntryPoint = "meNavSamplePosition")]
    private static extern int NativeSamplePosition(void* host, int isServer, WorldPosition* position, float maxDistance, uint agentType, uint areaMask,
                                                   WorldPosition* point, ulong* poly, uint* area);

    [DllImport("me.navigation", EntryPoint = "meNavRandomPoint")]
    private static extern int NativeRandomPoint(void* host, int isServer, WorldPosition* center, float radius, uint agentType, uint areaMask, uint seed,
                                                WorldPosition* point, ulong* poly, uint* area);

    [DllImport("me.navigation", EntryPoint = "meNavRaycast")]
    private static extern int NativeRaycast(void* host, int isServer, WorldPosition* origin, float* direction, float maxDistance, uint agentType, uint areaMask,
                                            WorldPosition* point, float* hit, ulong* poly, uint* area);

    [DllImport("me.navigation", EntryPoint = "meNavLinecast")]
    private static extern int NativeLinecast(void* host, int isServer, WorldPosition* a, WorldPosition* b, uint agentType, uint areaMask, WorldPosition* point,
                                             float* hit, ulong* poly, uint* area);

    [DllImport("me.navigation", EntryPoint = "meNavFindPath")]
    private static extern int NativeFindPath(void* host, int isServer, WorldPosition* a, WorldPosition* b, uint agentType, uint areaMask, WorldPosition* corners,
                                             int capacity, int* complete);

    [DllImport("me.navigation", EntryPoint = "meNavError")]
    private static extern int NativeError(void* host, int isServer, uint agentType, byte* buffer, int capacity);

    private static uint s_seed = 0x2545F491;

    /// <summary>
    /// The nearest point of the navigation mesh, e.g. under a clicked point or a spawn position.
    /// </summary>
    /// <param name="position">A point in world space.</param>
    /// <param name="maxDistance">How far to look on the ground plane, in meters (vertically twice as far, at least 2 m).</param>
    /// <param name="point">The point on the mesh, when the method returns true.</param>
    /// <param name="agentType">Whose mesh (<c>NavAgentTypes.*</c>).</param>
    /// <param name="areas">Only these areas (null = every area).</param>
    /// <returns>False when nothing walkable is that close.</returns>
    /// <example>
    /// <code>
    /// if (Navigation.SamplePosition(spawnPoint, 3f, out var onMesh))
    ///     World.Get&lt;Transform&gt;(npc).Position = onMesh.Position;
    /// </code>
    /// </example>
    public static bool SamplePosition(WorldPosition position, float maxDistance, out NavPoint point, uint agentType = 0, NavAreaMask? areas = null)
    {
        WorldPosition at = default;
        ulong poly = 0;
        uint area = 0;
        int ok = Check(NativeSamplePosition(Host, IsServer, &position, maxDistance, agentType, Bits(areas), &at, &poly, &area), agentType);
        point = ok == 1 ? new NavPoint(at, poly, area) : default;
        return ok == 1;
    }

    /// <summary>A random point on the mesh about within <paramref name="radius"/> of a point, connected to it (wandering, spawning).</summary>
    /// <param name="center">Around where (it must be near the mesh).</param>
    /// <param name="radius">How far, in meters.</param>
    /// <param name="point">The point, when the method returns true.</param>
    /// <param name="agentType">Whose mesh (<c>NavAgentTypes.*</c>).</param>
    /// <param name="areas">Only these areas (null = every area).</param>
    /// <returns>False when <paramref name="center"/> is not near the mesh.</returns>
    public static bool RandomPointInRadius(WorldPosition center, float radius, out NavPoint point, uint agentType = 0, NavAreaMask? areas = null)
    {
        WorldPosition at = default;
        ulong poly = 0;
        uint area = 0;
        uint seed = s_seed = s_seed * 1664525u + 1013904223u;
        int ok = Check(NativeRandomPoint(Host, IsServer, &center, radius, agentType, Bits(areas), seed, &at, &poly, &area), agentType);
        point = ok == 1 ? new NavPoint(at, poly, area) : default;
        return ok == 1;
    }

    /// <summary>
    /// A ray in 3D (e.g. through the cursor: <c>camera.ScreenPointToRay</c>) against the surface of the
    /// navigation mesh: the nearest point you can walk to. The same convention as <c>Physics.Raycast</c>;
    /// unlike it, it ignores everything that is not walkable (walls, roofs nobody can reach still have mesh).
    /// </summary>
    /// <param name="origin">Start of the ray, in world space.</param>
    /// <param name="direction">Direction of the ray (normalized by the engine).</param>
    /// <param name="maxDistance">How far to look, in meters.</param>
    /// <param name="hit">The hit, when the method returns true.</param>
    /// <param name="agentType">Whose mesh (<c>NavAgentTypes.*</c>).</param>
    /// <param name="areas">Only these areas (null = every area).</param>
    /// <returns>True if the ray hit the mesh.</returns>
    /// <example>
    /// <code>
    /// // a client system with "Navigation mesh on clients" on: where would a click send the player?
    /// var camera = Camera.FindActive(World);
    /// World.Get&lt;Camera&gt;(camera).ScreenPointToRay(World.Get&lt;Transform&gt;(camera), Input.MousePosition, Input.ViewSize, out var o, out var d);
    /// if (Input.WasPressed(MouseButton.Left) &amp;&amp; Navigation.Raycast(o, d, 500f, out var hit))
    ///     Net.Send(new MoveTo { Target = hit.Position });   // the project's own RPC
    /// </code>
    /// </example>
    public static bool Raycast(WorldPosition origin, Vector3 direction, float maxDistance, out NavHit hit, uint agentType = 0, NavAreaMask? areas = null)
    {
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        WorldPosition at = default;
        float* r = stackalloc float[4];
        ulong poly = 0;
        uint area = 0;
        int ok = Check(NativeRaycast(Host, IsServer, &origin, d, maxDistance, agentType, Bits(areas), &at, r, &poly, &area), agentType);
        hit = ok == 1 ? new NavHit(at, new Vector3(r[0], r[1], r[2]), poly, area, r[3]) : default;
        return ok == 1;
    }

    /// <summary>
    /// Walks a straight line along the mesh's surface from <paramref name="from"/> towards <paramref name="to"/>:
    /// can an agent go there in a straight line? Returns true when an edge of the mesh (a wall, a drop) stops it,
    /// with where and the edge's normal in <paramref name="hit"/>; false when the line gets there (or
    /// <paramref name="from"/> is not on the mesh: then <c>hit.Poly</c> is 0).
    /// </summary>
    /// <param name="from">Start, on (or near) the mesh.</param>
    /// <param name="to">Where the line goes (only its ground position matters).</param>
    /// <param name="hit">Where it stopped (or arrived).</param>
    /// <param name="agentType">Whose mesh (<c>NavAgentTypes.*</c>).</param>
    /// <param name="areas">Only these areas (null = every area): others stop the line.</param>
    /// <returns>True if something blocks the straight way.</returns>
    public static bool Linecast(WorldPosition from, WorldPosition to, out NavHit hit, uint agentType = 0, NavAreaMask? areas = null)
    {
        WorldPosition at = default;
        float* r = stackalloc float[4];
        ulong poly = 0;
        uint area = 0;
        int result = Check(NativeLinecast(Host, IsServer, &from, &to, agentType, Bits(areas), &at, r, &poly, &area), agentType);
        hit = new NavHit(at, new Vector3(r[0], r[1], r[2]), poly, area, r[3]);
        return result == 1;
    }

    /// <summary>
    /// A path between two points, synchronously (for things other than agents: previews, AI that plans
    /// itself). Writes its corners into <paramref name="corners"/> (from first, the destination — or the
    /// closest reachable point — last) and returns how many. The search is limited (Project Settings &gt;
    /// Navigation &gt; Search size): very long paths may come out partial; agents plan those over tiles.
    /// </summary>
    /// <param name="from">Start.</param>
    /// <param name="to">Destination.</param>
    /// <param name="corners">Where the corners go (e.g. <c>stackalloc WorldPosition[64]</c>).</param>
    /// <param name="agentType">Whose mesh (<c>NavAgentTypes.*</c>).</param>
    /// <param name="areas">Only these areas (null = every area).</param>
    /// <returns>How many corners were written (0: no path, or a point is not near the mesh).</returns>
    public static int FindPath(WorldPosition from, WorldPosition to, Span<WorldPosition> corners, uint agentType = 0, NavAreaMask? areas = null) =>
        FindPath(from, to, corners, out _, agentType, areas);

    /// <summary>Like <see cref="FindPath(WorldPosition, WorldPosition, Span{WorldPosition}, uint, NavAreaMask?)"/>, and whether the path reaches the destination.</summary>
    /// <param name="from">Start.</param>
    /// <param name="to">Destination.</param>
    /// <param name="corners">Where the corners go.</param>
    /// <param name="complete">True when the last corner is the destination; false when it is only as close as the mesh allows.</param>
    /// <param name="agentType">Whose mesh (<c>NavAgentTypes.*</c>).</param>
    /// <param name="areas">Only these areas (null = every area).</param>
    /// <returns>How many corners were written.</returns>
    public static int FindPath(WorldPosition from, WorldPosition to, Span<WorldPosition> corners, out bool complete, uint agentType = 0, NavAreaMask? areas = null)
    {
        complete = false;
        if (corners.Length < 2) return 0;
        int done = 0;
        fixed (WorldPosition* c = corners)
        {
            int n = Check(NativeFindPath(Host, IsServer, &from, &to, agentType, Bits(areas), c, corners.Length, &done), agentType);
            complete = done != 0;
            return Math.Max(n, 0);
        }
    }

    /// <summary>Like <see cref="FindPath(WorldPosition, WorldPosition, Span{WorldPosition}, uint, NavAreaMask?)"/>, with corners as <c>Vector3</c>: far from the origin of a large world they are rounded.</summary>
    /// <param name="from">Start.</param>
    /// <param name="to">Destination.</param>
    /// <param name="corners">Where the corners go.</param>
    /// <param name="agentType">Whose mesh (<c>NavAgentTypes.*</c>).</param>
    /// <param name="areas">Only these areas (null = every area).</param>
    /// <returns>How many corners were written.</returns>
    public static int FindPath(WorldPosition from, WorldPosition to, Span<Vector3> corners, uint agentType = 0, NavAreaMask? areas = null) =>
        FindPath(from, to, corners, out _, agentType, areas);

    /// <summary>Like <see cref="FindPath(WorldPosition, WorldPosition, Span{WorldPosition}, out bool, uint, NavAreaMask?)"/>, with corners as <c>Vector3</c>: far from the origin of a large world they are rounded.</summary>
    /// <param name="from">Start.</param>
    /// <param name="to">Destination.</param>
    /// <param name="corners">Where the corners go.</param>
    /// <param name="complete">True when the last corner is the destination.</param>
    /// <param name="agentType">Whose mesh (<c>NavAgentTypes.*</c>).</param>
    /// <param name="areas">Only these areas (null = every area).</param>
    /// <returns>How many corners were written.</returns>
    public static int FindPath(WorldPosition from, WorldPosition to, Span<Vector3> corners, out bool complete, uint agentType = 0, NavAreaMask? areas = null)
    {
        Span<WorldPosition> exact = corners.Length <= 64 ? stackalloc WorldPosition[corners.Length] : new WorldPosition[corners.Length];
        int n = FindPath(from, to, exact, out complete, agentType, areas);
        for (int i = 0; i < n; i++) corners[i] = exact[i];
        return n;
    }

    /// <summary>Whether an agent of the type can walk from one point to the other (a complete path exists).</summary>
    /// <param name="from">Start.</param>
    /// <param name="to">Destination.</param>
    /// <param name="agentType">Whose mesh (<c>NavAgentTypes.*</c>).</param>
    /// <param name="areas">Only these areas (null = every area).</param>
    /// <returns>True when a complete path exists (within the search size).</returns>
    public static bool IsReachable(WorldPosition from, WorldPosition to, uint agentType = 0, NavAreaMask? areas = null)
    {
        Span<WorldPosition> corners = stackalloc WorldPosition[64];
        return FindPath(from, to, corners, out bool complete, agentType, areas) > 0 && complete;
    }

    // ---------------------------------------------------------------- plumbing

    private static void* Host => (void*)CurrentWorld.NativeHost;
    private static int IsServer => CurrentWorld.IsServer ? 1 : 0;
    private static uint Bits(NavAreaMask? areas) => (areas ?? NavAreaMask.All).Bits;

    // -1 from the engine: no navigation here (a client without the mesh, a map that was not baked, an unknown agent type)
    private static int Check(int result, uint agentType)
    {
        if (result != -1) return result;
        byte* buffer = stackalloc byte[512];
        int length = NativeError(Host, IsServer, agentType, buffer, 512);
        string message = length > 0 ? System.Text.Encoding.UTF8.GetString(buffer, length) : "navigation is not available here";
        throw new InvalidOperationException(message);
    }
}
