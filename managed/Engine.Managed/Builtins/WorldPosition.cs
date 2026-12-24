using System.Numerics;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>
/// A place in a world of any size (<see cref="Transform.Position"/>). It is used like a <see cref="Vector3"/> and turns
/// into one by itself, but it also keeps what rounding to 32 bits leaves out: a <c>float</c> has steps of 1 mm at 16 km
/// from the origin, 8 mm at 100 km and 6 cm at 1000 km. Adding a small step to a place far away is not lost, and the
/// difference of two places is exact.
/// </summary>
/// <example>
/// <code>
/// t.Position += t.Forward * speed * dt;                    // exact, 5 km or 5000 km from the origin
/// Vector3 way = other.Position - t.Position;               // exact too
/// float distance = WorldPosition.Distance(a, b);           // like Vector3.Distance, without the rounding
/// t.Position = new Vector3(10, 0, 5);                      // a Vector3 is a place as well
/// </code>
/// </example>
[StructLayout(LayoutKind.Sequential)]
public struct WorldPosition : IEquatable<WorldPosition>, IFormattable
{
    /// <summary>To the right, in meters, rounded to a float.</summary>
    public float X;
    /// <summary>Up, in meters, rounded to a float.</summary>
    public float Y;
    /// <summary>Backwards, in meters, rounded to a float.</summary>
    public float Z;
    private Vector3 _rest;  // what rounding X, Y and Z left out (C++: me::WorldPosition, the same layout)

    /// <summary>The origin (0, 0, 0).</summary>
    public static WorldPosition Zero => default;

    /// <summary>A place from three numbers.</summary>
    /// <param name="x">To the right (m).</param>
    /// <param name="y">Up (m).</param>
    /// <param name="z">Backwards (m).</param>
    public WorldPosition(float x, float y, float z)
    {
        X = x;
        Y = y;
        Z = z;
        _rest = default;
    }

    /// <summary>A place from three numbers with the precision of a <c>double</c>.</summary>
    /// <param name="x">To the right (m).</param>
    /// <param name="y">Up (m).</param>
    /// <param name="z">Backwards (m).</param>
    /// <returns>The place.</returns>
    public static WorldPosition FromDoubles(double x, double y, double z)
    {
        var p = new WorldPosition((float)x, (float)y, (float)z);
        p._rest = new Vector3((float)(x - p.X), (float)(y - p.Y), (float)(z - p.Z));
        return p;
    }

    /// <summary>The place with the precision of a <c>double</c>, for example to write it into a file.</summary>
    public readonly (double X, double Y, double Z) ToDoubles() => (Exact(X, _rest.X), Exact(Y, _rest.Y), Exact(Z, _rest.Z));

    // A rest longer than half a step of the float is out of date: X, Y or Z was written on its own.
    private static double Exact(float value, float rest) => MathF.Abs(rest) <= MathF.Abs(value) * 5.9604645e-8f ? (double)value + rest : value;

    /// <summary>The meters between two places, exact however far from the origin they are.</summary>
    /// <param name="a">One place.</param>
    /// <param name="b">The other place.</param>
    /// <returns>The distance (m).</returns>
    public static float Distance(WorldPosition a, WorldPosition b) => (a - b).Length();

    /// <summary>The square of <see cref="Distance"/>: cheaper, enough to compare distances.</summary>
    /// <param name="a">One place.</param>
    /// <param name="b">The other place.</param>
    /// <returns>The distance times itself (m²).</returns>
    public static float DistanceSquared(WorldPosition a, WorldPosition b) => (a - b).LengthSquared();

    /// <summary>The place a part of the way from one to another.</summary>
    /// <param name="a">Where <paramref name="amount"/> is 0.</param>
    /// <param name="b">Where <paramref name="amount"/> is 1.</param>
    /// <param name="amount">How far along the way.</param>
    /// <returns>The place in between.</returns>
    public static WorldPosition Lerp(WorldPosition a, WorldPosition b, float amount) => a + (b - a) * amount;

    /// <summary>The distance from the origin (m).</summary>
    public readonly float Length() => ((Vector3)this).Length();

    /// <summary>The square of <see cref="Length"/> (m²).</summary>
    public readonly float LengthSquared() => ((Vector3)this).LengthSquared();

    /// <summary>The place rounded to a <see cref="Vector3"/>.</summary>
    /// <param name="p">The place.</param>
    public static implicit operator Vector3(WorldPosition p) => new(p.X, p.Y, p.Z);

    /// <summary>A <see cref="Vector3"/> as a place.</summary>
    /// <param name="v">The vector from the origin (m).</param>
    public static implicit operator WorldPosition(Vector3 v) => new(v.X, v.Y, v.Z);

    /// <summary>The place a step away, without losing a small step far from the origin.</summary>
    /// <param name="p">The place.</param>
    /// <param name="step">The way from it (m).</param>
    public static WorldPosition operator +(WorldPosition p, Vector3 step)
    {
        var (x, y, z) = p.ToDoubles();
        return FromDoubles(x + step.X, y + step.Y, z + step.Z);
    }

    /// <summary>The place a step away, without losing a small step far from the origin.</summary>
    /// <param name="step">The way from it (m).</param>
    /// <param name="p">The place.</param>
    public static WorldPosition operator +(Vector3 step, WorldPosition p) => p + step;

    /// <summary>The sum of two places as vectors from the origin (for the middle of several places).</summary>
    /// <param name="a">One place.</param>
    /// <param name="b">The other place.</param>
    public static WorldPosition operator +(WorldPosition a, WorldPosition b)
    {
        var (x, y, z) = b.ToDoubles();
        var (ax, ay, az) = a.ToDoubles();
        return FromDoubles(ax + x, ay + y, az + z);
    }

    /// <summary>The way from <paramref name="b"/> to <paramref name="a"/>, exact however far from the origin both are.</summary>
    /// <param name="a">Where it ends.</param>
    /// <param name="b">Where it starts.</param>
    public static Vector3 operator -(WorldPosition a, WorldPosition b)
    {
        var (x, y, z) = a.ToDoubles();
        var (bx, by, bz) = b.ToDoubles();
        return new Vector3((float)(x - bx), (float)(y - by), (float)(z - bz));
    }

    /// <summary>The place a step back.</summary>
    /// <param name="p">The place.</param>
    /// <param name="step">The way to it (m).</param>
    public static WorldPosition operator -(WorldPosition p, Vector3 step) => p + -step;

    /// <summary>The way from <paramref name="p"/> to a point.</summary>
    /// <param name="point">Where it ends.</param>
    /// <param name="p">Where it starts.</param>
    public static Vector3 operator -(Vector3 point, WorldPosition p) => (WorldPosition)point - p;

    /// <summary>The place on the other side of the origin.</summary>
    /// <param name="p">The place.</param>
    public static WorldPosition operator -(WorldPosition p) => p * -1f;

    /// <summary>A place scaled around the origin.</summary>
    /// <param name="scale">How many times as far from the origin.</param>
    /// <param name="p">The place.</param>
    public static WorldPosition operator *(float scale, WorldPosition p) => p * scale;

    /// <summary>The place scaled away from the origin.</summary>
    /// <param name="p">The place.</param>
    /// <param name="scale">Times how much.</param>
    public static WorldPosition operator *(WorldPosition p, float scale)
    {
        var (x, y, z) = p.ToDoubles();
        return FromDoubles(x * scale, y * scale, z * scale);
    }

    /// <summary>The place scaled towards the origin.</summary>
    /// <param name="p">The place.</param>
    /// <param name="divisor">Divided by how much.</param>
    public static WorldPosition operator /(WorldPosition p, float divisor)
    {
        var (x, y, z) = p.ToDoubles();
        return FromDoubles(x / divisor, y / divisor, z / divisor);
    }

    /// <summary>The same place?</summary>
    /// <param name="a">One place.</param>
    /// <param name="b">The other place.</param>
    public static bool operator ==(WorldPosition a, WorldPosition b) => a.ToDoubles() == b.ToDoubles();

    /// <summary>Different places?</summary>
    /// <param name="a">One place.</param>
    /// <param name="b">The other place.</param>
    public static bool operator !=(WorldPosition a, WorldPosition b) => !(a == b);

    /// <summary>Whether a place is exactly at a vector.</summary>
    /// <param name="a">The place.</param>
    /// <param name="b">The vector.</param>
    public static bool operator ==(WorldPosition a, Vector3 b) => a == (WorldPosition)b;

    /// <summary>Whether a place is anywhere else than at a vector.</summary>
    /// <param name="a">The place.</param>
    /// <param name="b">The vector.</param>
    public static bool operator !=(WorldPosition a, Vector3 b) => !(a == (WorldPosition)b);

    /// <summary>Whether a place is exactly at a vector.</summary>
    /// <param name="a">The vector.</param>
    /// <param name="b">The place.</param>
    public static bool operator ==(Vector3 a, WorldPosition b) => (WorldPosition)a == b;

    /// <summary>Whether a place is anywhere else than at a vector.</summary>
    /// <param name="a">The vector.</param>
    /// <param name="b">The place.</param>
    public static bool operator !=(Vector3 a, WorldPosition b) => !((WorldPosition)a == b);

    /// <inheritdoc/>
    public readonly bool Equals(WorldPosition other) => this == other;
    /// <inheritdoc/>
    public override readonly bool Equals(object? obj) => obj is WorldPosition p && this == p;
    /// <inheritdoc/>
    public override readonly int GetHashCode() => ToDoubles().GetHashCode();
    /// <inheritdoc/>
    public override readonly string ToString() => ((Vector3)this).ToString();
    /// <inheritdoc/>
    public readonly string ToString(string? format, IFormatProvider? formatProvider) => ((Vector3)this).ToString(format, formatProvider);
}
