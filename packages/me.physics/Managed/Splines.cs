using System.Numerics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace MultiEngine;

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
/// A smooth curve through points: what a <see cref="Joint.Path"/> joint moves along (rails, a lift's shaft, a cable), or anything
/// else that follows a line. Drawn and edited in the scene view. The points are in the entity's space, so moving the entity moves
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

    /// <summary>Two points, 10 m apart along -Z.</summary>
    public Spline()
    {
        Count = 2;
        Closed = 0;
        CarryUp = 0;
        Next = default;
        Points = default;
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
    [DllImport("me.physics", EntryPoint = "mePhysicsSplineLength")]
    private static extern float NativeLength(void* host, int isServer, uint entity);

    [DllImport("me.physics", EntryPoint = "mePhysicsSplinePlace")]
    private static extern int NativePlace(void* host, int isServer, uint entity, float distance, float* place);

    [DllImport("me.physics", EntryPoint = "mePhysicsSplineClosest")]
    private static extern float NativeClosest(void* host, int isServer, uint entity, float* point);

    /// <summary>A new entity with a curve through any number of points in world space.</summary>
    /// <param name="points">The points, in order (at least two; three for a closed curve).</param>
    /// <param name="closed">Joins the last point to the first.</param>
    /// <param name="carryUp">Over the top of loops upside down, see <see cref="Spline.CarryUp"/>.</param>
    /// <returns>The entity: give it to <see cref="Joint.Path"/>.</returns>
    [OverloadResolutionPriority(1)]  // [new(0, 0, 0), ...] are positions
    public static EntityId Create(ReadOnlySpan<Vector3> points, bool closed = false, bool carryUp = false) => Create(WithoutRoll(points), closed, carryUp);

    /// <summary>A new entity with a curve through any number of points in world space that may bank.</summary>
    /// <param name="points">The points, in order (at least two; three for a closed curve).</param>
    /// <param name="closed">Joins the last point to the first.</param>
    /// <param name="carryUp">Over the top of loops upside down, see <see cref="Spline.CarryUp"/>.</param>
    /// <returns>The entity: give it to <see cref="Joint.Path"/>.</returns>
    public static EntityId Create(ReadOnlySpan<SplinePoint> points, bool closed = false, bool carryUp = false)
    {
        var world = CurrentWorld.World;
        var spline = world.Create();
        world.Add(spline, new Transform());
        world.Add(spline, new Spline { Closed = closed ? 1u : 0u, CarryUp = carryUp ? 1u : 0u });
        SetPoints(spline, points);
        return spline;
    }

    /// <summary>
    /// Changes the points of a curve, in its entity's space. What rides on it stays on it, at the place nearest to where it was.
    /// More points than one component holds go to entities of their own (<see cref="Spline.Next"/>), made and removed as needed.
    /// </summary>
    /// <param name="spline">The entity with the <see cref="Spline"/>.</param>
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
    public static float Length(EntityId spline) => NativeLength((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, spline.Value);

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
    ///     World.Add(sleeper, new Model());
    /// }
    /// </code>
    /// </example>
    public static SplinePlace Place(EntityId spline, float distance)
    {
        float* p = stackalloc float[10];
        if (NativePlace((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, spline.Value, distance, p) == 0)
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
        return NativeClosest((void*)CurrentWorld.NativeHost, CurrentWorld.IsServer ? 1 : 0, spline.Value, p);
    }

    private static SplinePoint[] WithoutRoll(ReadOnlySpan<Vector3> points)
    {
        var all = new SplinePoint[points.Length];
        for (int i = 0; i < all.Length; i++) all[i] = points[i];
        return all;
    }
}
