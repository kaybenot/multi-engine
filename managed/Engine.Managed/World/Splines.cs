using System.Numerics;
using System.Runtime.CompilerServices;
using MultiEngine.Interop;

namespace MultiEngine;

/// <summary>How a <see cref="Spline"/> goes from point to point.</summary>
public enum SplineKind : uint
{
    /// <summary>Through every point, smooth by itself, without loops or dents where points are unevenly far apart (centripetal Catmull-Rom).</summary>
    CatmullRom = 0,
    /// <summary>Through every point, with <see cref="Spline.Handles"/> that say which way and how far it swings (cubic Bezier).</summary>
    Bezier = 1,
    /// <summary>Near the points, only through the first and the last one: the smoothest, for cameras and fast tracks (cubic B-spline).</summary>
    BSpline = 2,
    /// <summary>Straight from point to point.</summary>
    Linear = 3,
    /// <summary>Through every point, the same share of the way between each two (uniform Catmull-Rom): what roads and rivers of terrains are.</summary>
    UniformCatmullRom = 4,
}

/// <summary>How the two handles of a point of a <see cref="SplineKind.Bezier"/> curve go together.</summary>
public enum SplineHandleMode : uint
{
    /// <summary>The handles are not used: a smooth curve by itself.</summary>
    Auto = 0,
    /// <summary>In one line, each with a length of its own: no corner. The editor keeps them so; from code, set both.</summary>
    Aligned = 1,
    /// <summary>Each its own way: a corner.</summary>
    Free = 2,
}

/// <summary>The handles of a point of a <see cref="SplineKind.Bezier"/> curve, relative to the point, in the entity's space.</summary>
/// <param name="incoming">Where the curve comes from.</param>
/// <param name="outgoing">Where it goes to. The longer, the wider the bend.</param>
/// <param name="mode">How they go together.</param>
public struct SplineHandles(Vector3 incoming, Vector3 outgoing, SplineHandleMode mode = SplineHandleMode.Free)
{
    /// <summary>Where the curve comes from, relative to the point.</summary>
    public Vector3 In = incoming;
    /// <summary>Where the curve goes to, relative to the point.</summary>
    public Vector3 Out = outgoing;
    /// <summary>How they go together; <see cref="SplineHandleMode.Auto"/>: neither is used.</summary>
    public SplineHandleMode Mode = mode;

    /// <summary>A smooth bend: the curve goes through the point in the direction of <paramref name="outgoing"/>, as wide on both sides.</summary>
    /// <param name="outgoing">Where the curve goes to, relative to the point.</param>
    public static SplineHandles Smooth(Vector3 outgoing) => new(-outgoing, outgoing, SplineHandleMode.Aligned);
}

/// <summary>The handles of the points of one <see cref="Spline"/> component: index it or use it as a span.</summary>
[InlineArray(SplinePoints.Capacity)]
public struct SplineHandleList
{
    private SplineHandles _first;
}

/// <summary>A point of a <see cref="Spline"/>.</summary>
/// <param name="position">Where the curve passes, in the entity's space.</param>
/// <param name="roll">How the curve banks there, in radians: to the right when looking along it.</param>
public struct SplinePoint(Vector3 position, float roll = 0f)
{
    /// <summary>Where the curve passes, in the entity's space.</summary>
    public Vector3 Position = position;
    /// <summary>How the curve banks here, in radians: to the right when looking along it.</summary>
    public float Roll = roll;

    /// <summary>A point without a roll.</summary>
    /// <param name="position">Where the curve passes.</param>
    public static implicit operator SplinePoint(Vector3 position) => new(position);
}

/// <summary>The points of one <see cref="Spline"/> component: index it or use it as a span.</summary>
[InlineArray(Capacity)]
public struct SplinePoints
{
    /// <summary>How many points one component holds; <see cref="Spline.Next"/> adds more, without a limit.</summary>
    public const int Capacity = 32;
    private SplinePoint _first;
}

/// <summary>
/// A curve through points: rails, a lift's shaft or a cable that bodies ride on (package Physics), the way of a camera, or anything
/// else that follows a line. For a value that changes over time see <see cref="Curve"/>. Drawn and edited in the scene view. The points are in the entity's space, so moving the entity moves
/// the whole curve. <see cref="Splines"/> makes curves of any number of points and finds places along them.
/// </summary>
[Component("MultiEngine.Spline")]
public partial struct Spline : IComponent
{
    /// <summary>Points used (2 .. <see cref="SplinePoints.Capacity"/>).</summary>
    public uint Count;
    /// <summary>1 = the last point is joined to the first.</summary>
    public uint Closed;
    /// <summary>
    /// Which way is up along the curve. 0: as close to the entity's Y as the curve allows (rails, roads, cables). 1: carried along
    /// the curve without twisting, so it goes over the top of a loop upside down (roller coasters).
    /// </summary>
    public uint CarryUp;
    /// <summary>Another spline whose points continue this one's, in this entity's space (its other fields are not used).</summary>
    public EntityId Next;
    /// <summary>The points; the first <see cref="Count"/> of them are used.</summary>
    public SplinePoints Points;
    /// <summary>How the curve goes from point to point.</summary>
    public SplineKind Kind;
    /// <summary><see cref="SplineKind.Bezier"/>: the handles of each point.</summary>
    public SplineHandleList Handles;

    /// <summary>Two points, 10 m apart along -Z.</summary>
    public Spline()
    {
        Count = 2;
        Closed = 0;
        CarryUp = 0;
        Next = default;
        Points = default;
        Kind = SplineKind.CatmullRom;
        Handles = default;
        Points[1] = new Vector3(0, 0, -10);
    }
}

/// <summary>A place on a curve (<see cref="Splines.Place"/>), in world space.</summary>
/// <param name="Position">Where it is.</param>
/// <param name="Rotation">Looking along the curve (-Z) with the curve's up as Y: what a rail, a sleeper or a cart there is turned to.</param>
/// <param name="Tangent">The direction the curve goes, unit length.</param>
public readonly record struct SplinePlace(Vector3 Position, Quaternion Rotation, Vector3 Tangent);

/// <summary>
/// Making curves and finding places along them: rails and pylons along a track, a camera on a dolly, how far a cart is from its
/// station. Distances are in meters from the first point; on a closed curve they go round. Works on the server and on clients.
/// </summary>
public static unsafe class Splines
{
    /// <summary>A new entity with a curve through any number of points in world space.</summary>
    /// <param name="points">The points, in order (at least two; three for a closed curve).</param>
    /// <param name="closed">Joins the last point to the first.</param>
    /// <param name="carryUp">Over the top of loops upside down, see <see cref="Spline.CarryUp"/>.</param>
    /// <param name="kind">How the curve goes from point to point.</param>
    /// <returns>The entity with the curve.</returns>
    [OverloadResolutionPriority(1)]  // [new(0, 0, 0), ...] are positions
    public static EntityId Create(ReadOnlySpan<Vector3> points, bool closed = false, bool carryUp = false, SplineKind kind = SplineKind.CatmullRom) =>
        Create(WithoutRoll(points), closed, carryUp, kind);

    /// <summary>A new entity with a curve through any number of points in world space that may bank.</summary>
    /// <param name="points">The points, in order (at least two; three for a closed curve).</param>
    /// <param name="closed">Joins the last point to the first.</param>
    /// <param name="carryUp">Over the top of loops upside down, see <see cref="Spline.CarryUp"/>.</param>
    /// <param name="kind">How the curve goes from point to point.</param>
    /// <returns>The entity with the curve.</returns>
    public static EntityId Create(ReadOnlySpan<SplinePoint> points, bool closed = false, bool carryUp = false, SplineKind kind = SplineKind.CatmullRom)
    {
        var world = CurrentWorld.World;
        var spline = world.Create();
        world.Add(spline, new Transform());
        world.Add(spline, new Spline { Closed = closed ? 1u : 0u, CarryUp = carryUp ? 1u : 0u, Kind = kind });
        SetPoints(spline, points);
        return spline;
    }

    /// <summary>A new entity with a curve through points in world space whose bends you set yourself (<see cref="SplineKind.Bezier"/>).</summary>
    /// <param name="points">The points, in order (at least two; three for a closed curve).</param>
    /// <param name="handles">The handles of each point, as many as points; <c>default</c> for a point that bends by itself.</param>
    /// <param name="closed">Joins the last point to the first.</param>
    /// <param name="carryUp">Over the top of loops upside down, see <see cref="Spline.CarryUp"/>.</param>
    /// <returns>The entity with the curve.</returns>
    /// <example>
    /// <code>
    /// // a wide bend to the right
    /// var way = Splines.Create([new SplinePoint(new(0, 0, 0)), new SplinePoint(new(10, 0, -10))],
    ///                          [SplineHandles.Smooth(new(0, 0, -6)), SplineHandles.Smooth(new(6, 0, 0))]);
    /// </code>
    /// </example>
    public static EntityId Create(ReadOnlySpan<SplinePoint> points, ReadOnlySpan<SplineHandles> handles, bool closed = false, bool carryUp = false)
    {
        var spline = Create(points, closed, carryUp, SplineKind.Bezier);
        SetHandles(spline, handles);
        return spline;
    }

    /// <summary>
    /// Changes the points of a curve, in its entity's space. What rides on it stays on it, at the place nearest to where it was.
    /// More points than one component holds go to entities of their own (<see cref="Spline.Next"/>), made and removed as needed.
    /// </summary>
    /// <param name="spline">The entity with the <see cref="Spline"/>.</param>
    /// <remarks>The handles of a <see cref="SplineKind.Bezier"/> curve stay with the number of their point; those of new points are <see cref="SplineHandleMode.Auto"/>.</remarks>
    /// <param name="points">All of its points, in order.</param>
    public static void SetPoints(EntityId spline, ReadOnlySpan<SplinePoint> points)
    {
        var world = CurrentWorld.World;
        var at = spline;
        while (true)
        {
            int count = Math.Min(points.Length, SplinePoints.Capacity);
            var next = world.Get<Spline>(at).Next;
            bool more = points.Length > count;
            if (more && (!world.IsAlive(next) || !world.Has<Spline>(next)))
            {
                next = world.Create();  // (moves components: no references kept across it)
                world.Add(next, new Transform());
                world.Add(next, new Spline { Count = 0 });
            }
            ref var part = ref world.Get<Spline>(at);
            part.Count = (uint)count;
            Span<SplinePoint> own = part.Points;
            points[..count].CopyTo(own);
            own[count..].Clear();
            ((Span<SplineHandles>)part.Handles)[count..].Clear();
            part.Next = more ? next : default;
            points = points[count..];
            if (more)
            {
                at = next;
                continue;
            }
            DestroyFrom(world, next, spline);  // entities that continued it and are not needed any more
            return;
        }
    }

    /// <summary>Changes the handles of a <see cref="SplineKind.Bezier"/> curve, in its entity's space.</summary>
    /// <param name="spline">The entity with the <see cref="Spline"/>.</param>
    /// <param name="handles">The handles of its points, in order. Points beyond them keep theirs.</param>
    public static void SetHandles(EntityId spline, ReadOnlySpan<SplineHandles> handles)
    {
        var world = CurrentWorld.World;
        var first = spline;
        for (var at = spline; !handles.IsEmpty && world.IsAlive(at) && world.Has<Spline>(at);)
        {
            ref var part = ref world.Get<Spline>(at);
            int count = Math.Min(handles.Length, (int)Math.Min(part.Count, SplinePoints.Capacity));
            handles[..count].CopyTo(part.Handles);
            handles = handles[count..];
            at = part.Next;
            if (at == first) break;  // a chain that comes back to itself
        }
    }

    /// <summary>Destroys an entity with a curve, and those that hold the rest of its points.</summary>
    /// <param name="spline">The entity with the <see cref="Spline"/>.</param>
    public static void Destroy(EntityId spline)
    {
        var world = CurrentWorld.World;
        if (!world.IsAlive(spline)) return;
        if (world.Has<Spline>(spline)) DestroyFrom(world, world.Get<Spline>(spline).Next, spline);
        world.Destroy(spline);
    }

    private static void DestroyFrom(World world, EntityId part, EntityId first)
    {
        while (part != first && world.IsAlive(part) && world.Has<Spline>(part))
        {
            var after = world.Get<Spline>(part).Next;
            world.Destroy(part);
            part = after;
        }
    }

    /// <summary>The length of an entity's curve in meters; 0 when it has none.</summary>
    /// <param name="spline">The entity with the <see cref="Spline"/>.</param>
    public static float Length(EntityId spline) => Native.Api->SplineLength(CurrentWorld.World.Handle, spline.Value);

    /// <summary>The place some way along a curve, in world space. An entity without a curve: where the entity itself is.</summary>
    /// <param name="spline">The entity with the <see cref="Spline"/>.</param>
    /// <param name="distance">Meters from its first point. Before the start and after the end: the ends; a closed curve goes round.</param>
    /// <example>
    /// <code>
    /// // a sleeper every meter of the track
    /// for (float at = 0; at &lt; Splines.Length(track); at += 1f)
    /// {
    ///     var place = Splines.Place(track, at);
    ///     var sleeper = World.Create();
    ///     World.Add(sleeper, new Transform { Position = place.Position, Rotation = place.Rotation, Scale = new Vector3(1.6f, 0.1f, 0.25f) });
    /// }
    /// </code>
    /// </example>
    public static SplinePlace Place(EntityId spline, float distance)
    {
        float* p = stackalloc float[10];
        if (Native.Api->SplinePlace(CurrentWorld.World.Handle, spline.Value, distance, p) == 0)
        {
            var world = CurrentWorld.World;
            var t = world.IsAlive(spline) && world.Has<Transform>(spline) ? world.Get<Transform>(spline) : new Transform();
            return new SplinePlace(t.Position, t.Rotation, Vector3.Transform(-Vector3.UnitZ, t.Rotation));
        }
        return new SplinePlace(new Vector3(p[0], p[1], p[2]), new Quaternion(p[3], p[4], p[5], p[6]), new Vector3(p[7], p[8], p[9]));
    }

    /// <summary>How far along a curve the place nearest to a position is, in meters from its first point.</summary>
    /// <param name="spline">The entity with the <see cref="Spline"/>.</param>
    /// <param name="position">A position in world space.</param>
    public static float Closest(EntityId spline, Vector3 position)
    {
        float* p = stackalloc float[3] { position.X, position.Y, position.Z };
        return Native.Api->SplineClosest(CurrentWorld.World.Handle, spline.Value, p);
    }

    private static SplinePoint[] WithoutRoll(ReadOnlySpan<Vector3> points)
    {
        var all = new SplinePoint[points.Length];
        for (int i = 0; i < all.Length; i++) all[i] = points[i];
        return all;
    }
}
