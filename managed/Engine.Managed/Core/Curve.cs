using System.Collections.Concurrent;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Text.Json.Serialization;
using MultiEngine.Interop;

namespace MultiEngine;

/// <summary>How a <see cref="Curve"/> goes from a key to the next one.</summary>
public enum CurveInterpolation : byte
{
    /// <summary>Holds the key's value until the next key.</summary>
    Constant,
    /// <summary>A straight line.</summary>
    Linear,
    /// <summary>A smooth (cubic) curve that leaves and arrives with the keys' tangents.</summary>
    Cubic,
}

/// <summary>How the tangents of a <see cref="CurveKey"/> are set.</summary>
public enum CurveTangent : byte
{
    /// <summary>From the neighbours: smooth, never past their values, flat at the ends (the default).</summary>
    Clamped,
    /// <summary>From the neighbours: smooth, may go a little past their values.</summary>
    Auto,
    /// <summary>By hand: <see cref="CurveKey.InTangent"/> and <see cref="CurveKey.OutTangent"/> are one slope.</summary>
    Free,
    /// <summary>By hand, a slope before the key and another one after it (a corner).</summary>
    Broken,
}

/// <summary>What a <see cref="Curve"/> does before its first and after its last key.</summary>
public enum CurveWrap : byte
{
    /// <summary>Holds the value of the key at the end.</summary>
    Hold,
    /// <summary>Starts again.</summary>
    Loop,
    /// <summary>Goes back and forth.</summary>
    PingPong,
    /// <summary>Goes straight on in the direction it had at the end.</summary>
    Extend,
}

/// <summary>A key of a <see cref="Curve"/>.</summary>
[StructLayout(LayoutKind.Sequential, Size = 28)]
public struct CurveKey : IEquatable<CurveKey>
{
    /// <summary>Where the key is: seconds, meters, a share, whatever the curve is read with.</summary>
    public float Time;
    /// <summary>The value there.</summary>
    public float Value;
    /// <summary>The slope the curve arrives with, value per unit of time (<see cref="CurveTangent.Free"/> and Broken; else computed).</summary>
    public float InTangent;
    /// <summary>The slope the curve leaves with.</summary>
    public float OutTangent;
    /// <summary>How far the handle before the key reaches, as a share of the segment (0..1). 1/3 is a plain cubic curve.</summary>
    public float InWeight;
    /// <summary>How far the handle after the key reaches (0..1).</summary>
    public float OutWeight;
    /// <summary>How the curve goes from this key to the next one.</summary>
    public CurveInterpolation Interpolation;
    /// <summary>How the slopes are set.</summary>
    public CurveTangent Tangent;

    /// <summary>A key whose slopes follow from its neighbours.</summary>
    /// <param name="time">Where the key is.</param>
    /// <param name="value">The value there.</param>
    /// <param name="interpolation">How the curve goes on from here.</param>
    /// <param name="tangent">How the slopes are set.</param>
    public CurveKey(float time, float value, CurveInterpolation interpolation = CurveInterpolation.Cubic, CurveTangent tangent = CurveTangent.Clamped)
    {
        Time = time;
        Value = value;
        InTangent = OutTangent = 0f;
        InWeight = OutWeight = 1f / 3f;
        Interpolation = interpolation;
        Tangent = tangent;
    }

    /// <summary>A key with slopes set by hand.</summary>
    /// <param name="time">Where the key is.</param>
    /// <param name="value">The value there.</param>
    /// <param name="inTangent">The slope the curve arrives with.</param>
    /// <param name="outTangent">The slope it leaves with.</param>
    public CurveKey(float time, float value, float inTangent, float outTangent)
        : this(time, value, CurveInterpolation.Cubic, inTangent == outTangent ? CurveTangent.Free : CurveTangent.Broken)
    {
        InTangent = inTangent;
        OutTangent = outTangent;
    }

    /// <summary>Same key.</summary>
    public readonly bool Equals(CurveKey o) =>
        Time == o.Time && Value == o.Value && InTangent == o.InTangent && OutTangent == o.OutTangent && InWeight == o.InWeight && OutWeight == o.OutWeight &&
        Interpolation == o.Interpolation && Tangent == o.Tangent;
    /// <inheritdoc/>
    public override readonly bool Equals(object? obj) => obj is CurveKey o && Equals(o);
    /// <inheritdoc/>
    public override readonly int GetHashCode() => HashCode.Combine(Time, Value, InTangent, OutTangent, Interpolation, Tangent);
    /// <summary>Same key.</summary>
    public static bool operator ==(CurveKey a, CurveKey b) => a.Equals(b);
    /// <summary>Different key.</summary>
    public static bool operator !=(CurveKey a, CurveKey b) => !a.Equals(b);
}

/// <summary>
/// A value that changes along something: damage over distance, a jump's speed over time, a price over the level. As a field
/// of a component it is edited in the inspector, saved in scenes and synchronized like any other field; read it with
/// <see cref="Evaluate"/>.
/// </summary>
/// <remarks>
/// <para>A curve never changes and has any number of keys: assigning a field another curve is how it changes. It takes 8 bytes
/// in the component, because equal curves are kept once per process, until the process ends. Do not make thousands of
/// different curves while playing; move the time or scale the value instead.</para>
/// <para><c>default</c> is a curve without keys: 0 everywhere. A curve cannot be in a message or inside another struct of a
/// component.</para>
/// </remarks>
/// <example>
/// <code>
/// [Component]
/// public partial struct Gun : IComponent
/// {
///     public Curve DamageOverDistance;
///
///     public Gun() => DamageOverDistance = Curve.Lines((0, 40), (20, 40), (60, 10));
/// }
///
/// // in a system
/// float damage = World.Get&lt;Gun&gt;(gun).DamageOverDistance.Evaluate(hit.Distance);
/// </code>
/// </example>
[JsonConverter(typeof(CurveJsonConverter))]
[StructLayout(LayoutKind.Sequential, Size = 8)]
public readonly unsafe struct Curve : IEquatable<Curve>
{
    private readonly ulong _id;  // me::CurveId

    private Curve(ulong id) => _id = id;

    /// <summary>A curve from keys in any order.</summary>
    /// <param name="keys">The keys; their computed slopes are filled in.</param>
    /// <param name="before">What it does before its first key.</param>
    /// <param name="after">What it does after its last key.</param>
    public Curve(ReadOnlySpan<CurveKey> keys, CurveWrap before = CurveWrap.Hold, CurveWrap after = CurveWrap.Hold) => _id = CurveTable.Add(keys, before, after);

    /// <summary>Straight lines through points (time, value).</summary>
    /// <param name="points">The points, in any order.</param>
    public static Curve Lines(params ReadOnlySpan<(float Time, float Value)> points) => Through(points, CurveInterpolation.Linear);

    /// <summary>A smooth curve through points (time, value) that never goes past them.</summary>
    /// <param name="points">The points, in any order.</param>
    public static Curve Smooth(params ReadOnlySpan<(float Time, float Value)> points) => Through(points, CurveInterpolation.Cubic);

    /// <summary>Steps: each value holds until the next point.</summary>
    /// <param name="points">The points, in any order.</param>
    public static Curve Steps(params ReadOnlySpan<(float Time, float Value)> points) => Through(points, CurveInterpolation.Constant);

    /// <summary>One value everywhere.</summary>
    /// <param name="value">The value.</param>
    public static Curve Constant(float value) => Through([(0f, value)], CurveInterpolation.Linear);

    /// <summary>From one value to another, slow at the start and at the end.</summary>
    /// <param name="startTime">Where it starts.</param>
    /// <param name="startValue">The value at the start.</param>
    /// <param name="endTime">Where it ends.</param>
    /// <param name="endValue">The value at the end.</param>
    public static Curve EaseInOut(float startTime, float startValue, float endTime, float endValue) => Smooth((startTime, startValue), (endTime, endValue));

    private static Curve Through(ReadOnlySpan<(float Time, float Value)> points, CurveInterpolation interpolation)
    {
        var keys = new CurveKey[points.Length];
        for (int i = 0; i < keys.Length; i++) keys[i] = new CurveKey(points[i].Time, points[i].Value, interpolation);
        return new Curve(keys);
    }

    /// <summary>The same keys with other ends.</summary>
    /// <param name="before">What it does before its first key.</param>
    /// <param name="after">What it does after its last key.</param>
    public Curve WithWrap(CurveWrap before, CurveWrap after) => new(Keys, before, after);

    /// <summary>The keys, sorted by time.</summary>
    public ReadOnlySpan<CurveKey> Keys => CurveTable.Get(_id).Keys;
    /// <summary>What it does before its first key.</summary>
    public CurveWrap Before => CurveTable.Get(_id).Before;
    /// <summary>What it does after its last key.</summary>
    public CurveWrap After => CurveTable.Get(_id).After;
    /// <summary>True without keys (the default value).</summary>
    public bool IsEmpty => _id == 0;
    /// <summary>The time of the first key (0 without keys).</summary>
    public float StartTime => Keys is [var first, ..] ? first.Time : 0f;
    /// <summary>The time of the last key (0 without keys).</summary>
    public float EndTime => Keys is [.., var last] ? last.Time : 0f;

    /// <summary>The value at a time; 0 without keys.</summary>
    /// <param name="time">Where to read it: seconds, meters, whatever the curve is made for.</param>
    public float Evaluate(float time) => CurveTable.Get(_id).Evaluate(time);

    /// <summary>Same curve.</summary>
    public bool Equals(Curve other) => _id == other._id;
    /// <inheritdoc/>
    public override bool Equals(object? obj) => obj is Curve other && Equals(other);
    /// <inheritdoc/>
    public override int GetHashCode() => _id.GetHashCode();
    /// <summary>"Curve(3 keys, 0..60)".</summary>
    public override string ToString() => FormattableString.Invariant($"Curve({Keys.Length} keys, {StartTime}..{EndTime})");
    /// <summary>Same curve.</summary>
    public static bool operator ==(Curve a, Curve b) => a._id == b._id;
    /// <summary>Different curve.</summary>
    public static bool operator !=(Curve a, Curve b) => a._id != b._id;
}

/// <summary>The keys behind the numbers in <see cref="Curve"/> values: a copy of the engine's table (me/core/Curve.h), filled as curves are read.</summary>
internal static unsafe class CurveTable
{
    internal sealed class Data
    {
        public CurveKey[] Keys = [];
        public CurveWrap Before, After;

        // The same as me::Curve::evaluate.
        public float Evaluate(float time)
        {
            var keys = Keys;
            if (keys.Length == 0) return 0f;
            ref readonly var first = ref keys[0];
            ref readonly var last = ref keys[^1];
            if (time <= first.Time || time >= last.Time || float.IsNaN(time))
            {
                bool before = time <= first.Time;
                float end = before ? first.Time : last.Time, value = before ? first.Value : last.Value, span = last.Time - first.Time;
                var wrap = before ? Before : After;
                if (wrap == CurveWrap.Hold || time == end || !(span > 0f) || !float.IsFinite(time)) return value;
                if (wrap == CurveWrap.Extend) return value + (before ? EndSlope(keys[0], keys[1], false) : EndSlope(keys[^2], keys[^1], true)) * (time - end);
                float period = wrap == CurveWrap.PingPong ? 2f * span : span;
                float along = (time - first.Time) % period;
                if (along < 0f) along += period;
                if (along > span) along = 2f * span - along;
                time = Math.Clamp(first.Time + along, first.Time, last.Time);
                if (time >= last.Time) return last.Value;
            }
            int low = 0, high = keys.Length;  // the first key after `time`
            while (low < high)
            {
                int middle = (low + high) / 2;
                if (time < keys[middle].Time) high = middle;
                else low = middle + 1;
            }
            ref readonly var k0 = ref keys[low - 1];
            ref readonly var k1 = ref keys[low];
            float dt = k1.Time - k0.Time;
            if (dt <= 0f) return k1.Value;
            float s = (time - k0.Time) / dt;
            return k0.Interpolation switch
            {
                CurveInterpolation.Constant => k0.Value,
                CurveInterpolation.Linear => k0.Value + (k1.Value - k0.Value) * s,
                _ => Cubic(k0, k1, dt, s),
            };
        }

        private static float EndSlope(in CurveKey k0, in CurveKey k1, bool end)
        {
            float dt = k1.Time - k0.Time;
            if (dt <= 0f || k0.Interpolation == CurveInterpolation.Constant) return 0f;
            if (k0.Interpolation == CurveInterpolation.Linear) return (k1.Value - k0.Value) / dt;
            return end ? k1.InTangent : k0.OutTangent;
        }

        private static bool Weighted(float w) => MathF.Abs(w - 1f / 3f) > 1e-4f;

        private static float Cubic(in CurveKey k0, in CurveKey k1, float dt, float s)
        {
            float w0 = Math.Clamp(k0.OutWeight, 0f, 1f), w1 = Math.Clamp(k1.InWeight, 0f, 1f);
            float y0 = k0.Value, y1 = k0.Value + k0.OutTangent * w0 * dt, y2 = k1.Value - k1.InTangent * w1 * dt, y3 = k1.Value;
            float u = s;
            if (Weighted(w0) || Weighted(w1))
            {
                // the time axis is a Bézier too: Newton, kept inside a shrinking bracket
                float x1 = w0, x2 = 1f - w1, lo = 0f, hi = 1f;
                for (int i = 0; i < 8; i++)
                {
                    float n = 1f - u;
                    float fx = 3 * n * n * u * x1 + 3 * n * u * u * x2 + u * u * u - s;
                    if (MathF.Abs(fx) < 1e-6f) break;
                    if (fx > 0) hi = u;
                    else lo = u;
                    float d = 3 * n * n * x1 + 6 * n * u * (x2 - x1) + 3 * u * u * (1f - x2);
                    float next = d > 1e-6f ? u - fx / d : (lo + hi) * 0.5f;
                    if (next <= lo || next >= hi) next = (lo + hi) * 0.5f;
                    u = next;
                }
            }
            float m = 1f - u;
            return m * m * m * y0 + 3 * m * m * u * y1 + 3 * m * u * u * y2 + u * u * u * y3;
        }
    }

    private static readonly Data Empty = new();
    private static readonly ConcurrentDictionary<ulong, Data> Known = new();

    public static Data Get(ulong id)
    {
        if (id == 0) return Empty;
        return Known.TryGetValue(id, out var data) ? data : Read(id);
    }

    public static ulong Add(ReadOnlySpan<CurveKey> keys, CurveWrap before, CurveWrap after)
    {
        if (keys.IsEmpty) return 0;
        var api = Native.Api;
        if (api == null) throw new InvalidOperationException("curves need the running engine");
        fixed (CurveKey* p = keys) return api->CurveAdd(p, keys.Length, (int)before, (int)after);
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static Data Read(ulong id)
    {
        var api = Native.Api;
        if (api == null) return Empty;
        int before = 0, after = 0;
        int count = api->CurveRead(id, null, 0, &before, &after);
        var data = new Data { Keys = new CurveKey[count], Before = (CurveWrap)before, After = (CurveWrap)after };
        fixed (CurveKey* p = data.Keys) api->CurveRead(id, p, count, &before, &after);
        return count == 0 ? Empty : Known.GetOrAdd(id, data);
    }
}

/// <summary><see cref="Curve"/> in JSON, as in scene files: [[time, value], ...] for straight lines, else keys as objects.</summary>
internal sealed class CurveJsonConverter : JsonConverter<Curve>
{
    private static readonly string[] Interpolations = ["constant", "linear", "cubic"], Tangents = ["clamped", "auto", "free", "broken"],
                                     Wraps = ["hold", "loop", "pingPong", "extend"];

    public override Curve Read(ref Utf8JsonReader reader, Type typeToConvert, JsonSerializerOptions options)
    {
        using var document = JsonDocument.ParseValue(ref reader);
        var root = document.RootElement;
        if (root.ValueKind == JsonValueKind.Null) return default;
        CurveWrap before = 0, after = 0;
        if (root.ValueKind == JsonValueKind.Object)
        {
            before = (CurveWrap)IndexOf(root, "before", Wraps, 0);
            after = (CurveWrap)IndexOf(root, "after", Wraps, 0);
            if (!root.TryGetProperty("keys", out root)) throw new JsonException("not a curve (\"keys\" expected)");
        }
        if (root.ValueKind != JsonValueKind.Array) throw new JsonException("not a curve (an array of keys expected)");
        var keys = new List<CurveKey>();
        foreach (var k in root.EnumerateArray())
        {
            if (k.ValueKind == JsonValueKind.Array && k.GetArrayLength() == 2)
            {
                keys.Add(new CurveKey(k[0].GetSingle(), k[1].GetSingle(), CurveInterpolation.Linear));
                continue;
            }
            if (k.ValueKind != JsonValueKind.Object || !k.TryGetProperty("t", out _)) throw new JsonException("not a key of a curve");
            keys.Add(new CurveKey(Number(k, "t", 0f), Number(k, "v", 0f), (CurveInterpolation)IndexOf(k, "interp", Interpolations, 2), (CurveTangent)IndexOf(k, "tangent", Tangents, 0))
            {
                InTangent = Number(k, "in", 0f), OutTangent = Number(k, "out", 0f),
                InWeight = Number(k, "inWeight", 1f / 3f), OutWeight = Number(k, "outWeight", 1f / 3f),
            });
        }
        return new Curve(CollectionsMarshal.AsSpan(keys), before, after);
    }

    public override void Write(Utf8JsonWriter writer, Curve value, JsonSerializerOptions options)
    {
        bool plain = value.Before == CurveWrap.Hold && value.After == CurveWrap.Hold, lines = true;
        foreach (var k in value.Keys) lines &= k.Interpolation == CurveInterpolation.Linear && k.Tangent == CurveTangent.Clamped;
        if (!plain)
        {
            writer.WriteStartObject();
            if (value.Before != CurveWrap.Hold) writer.WriteString("before", Wraps[(int)value.Before]);
            if (value.After != CurveWrap.Hold) writer.WriteString("after", Wraps[(int)value.After]);
            writer.WritePropertyName("keys");
        }
        writer.WriteStartArray();
        foreach (var k in value.Keys)
        {
            if (lines)
            {
                writer.WriteStartArray();
                writer.WriteNumberValue(k.Time);
                writer.WriteNumberValue(k.Value);
                writer.WriteEndArray();
                continue;
            }
            writer.WriteStartObject();
            writer.WriteNumber("t", k.Time);
            writer.WriteNumber("v", k.Value);
            if (k.Interpolation != CurveInterpolation.Cubic) writer.WriteString("interp", Interpolations[(int)k.Interpolation]);
            if (k.Tangent != CurveTangent.Clamped) writer.WriteString("tangent", Tangents[(int)k.Tangent]);
            if (k.Tangent is CurveTangent.Free or CurveTangent.Broken)
            {
                writer.WriteNumber("in", k.InTangent);
                writer.WriteNumber("out", k.OutTangent);
            }
            if (MathF.Abs(k.InWeight - 1f / 3f) > 1e-4f) writer.WriteNumber("inWeight", k.InWeight);
            if (MathF.Abs(k.OutWeight - 1f / 3f) > 1e-4f) writer.WriteNumber("outWeight", k.OutWeight);
            writer.WriteEndObject();
        }
        writer.WriteEndArray();
        if (!plain) writer.WriteEndObject();
    }

    private static float Number(JsonElement e, string name, float fallback) =>
        e.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.Number ? v.GetSingle() : fallback;

    private static int IndexOf(JsonElement e, string name, string[] names, int fallback)
    {
        int i = e.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.String ? Array.IndexOf(names, v.GetString()) : -1;
        return i < 0 ? fallback : i;
    }
}
