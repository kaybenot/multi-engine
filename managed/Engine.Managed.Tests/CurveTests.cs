using System.Runtime.InteropServices;
using System.Text.Json;
using MultiEngine.Interop;

namespace MultiEngine.Tests;

internal static unsafe partial class Program
{
    // The engine's table of curves (me/core/Curve.h) without the slopes it computes: the samples set all of theirs by hand.
    private static class FakeCurves
    {
        public static readonly List<(CurveKey[] Keys, int Before, int After)> All = [];
        public static int Reads;

        [UnmanagedCallersOnly]
        public static ulong Add(CurveKey* keys, int count, int before, int after)
        {
            var sorted = new ReadOnlySpan<CurveKey>(keys, count).ToArray().OrderBy(k => k.Time).ToArray();
            int at = All.FindIndex(c => c.Before == before && c.After == after && c.Keys.AsSpan().SequenceEqual(sorted));
            if (at < 0)
            {
                at = All.Count;
                All.Add((sorted, before, after));
            }
            return 1000ul + (ulong)at;
        }

        [UnmanagedCallersOnly]
        public static int Read(ulong id, CurveKey* output, int capacity, int* before, int* after)
        {
            if (id < 1000 || id - 1000 >= (ulong)All.Count) return 0;
            Reads++;
            var (keys, b, a) = All[(int)(id - 1000)];
            *before = b;
            *after = a;
            for (int i = 0; i < keys.Length && i < capacity; i++) output[i] = keys[i];
            return keys.Length;
        }
    }

    private static void Curves()
    {
        var saved = Native.Api;
        var api = (NativeApi*)NativeMemory.AllocZeroed((nuint)sizeof(NativeApi));
        api->CurveAdd = &FakeCurves.Add;
        api->CurveRead = &FakeCurves.Read;
        Native.Api = api;
        try
        {
            Check(sizeof(CurveKey) == 28 && sizeof(Curve) == 8, "layout as in the engine");
            Curve none = default;
            Check(none.IsEmpty && none.Evaluate(5) == 0f && none.Keys.IsEmpty && none == Curve.Lines(), "no keys: 0");

            var lines = Curve.Lines((60, 10), (0, 40), (20, 40));
            Check(lines.StartTime == 0 && lines.EndTime == 60 && lines.Evaluate(10) == 40 && MathF.Abs(lines.Evaluate(40) - 25) < 1e-4f, "lines");
            Check(lines == Curve.Lines((0, 40), (20, 40), (60, 10)) && lines != lines.WithWrap(CurveWrap.Loop, CurveWrap.Loop), "equal curves are equal");
            Check(Curve.Steps((0, 1), (1, 2)).Evaluate(0.9f) == 1 && Curve.Constant(3).Evaluate(-7) == 3, "steps, constant");
            Check(MathF.Abs(Curve.EaseInOut(0, 0, 1, 1).Evaluate(0.25f) - 0.15625f) < 1e-5f, "ease in and out");

            // the same numbers as in C++ (tests/curves.json, written by curve_tests)
            using var stream = typeof(Program).Assembly.GetManifestResourceStream("curves.json")!;
            using var samples = JsonDocument.Parse(stream);
            float worst = 0;
            int points = 0;
            foreach (var entry in samples.RootElement.EnumerateArray())
            {
                var curve = entry.GetProperty("curve").Deserialize<Curve>();
                foreach (var p in entry.GetProperty("points").EnumerateArray())
                {
                    worst = MathF.Max(worst, MathF.Abs(curve.Evaluate(p[0].GetSingle()) - p[1].GetSingle()));
                    points++;
                }
                Check(JsonSerializer.Deserialize<Curve>(JsonSerializer.Serialize(curve)) == curve, "JSON round trip");
            }
            Check(points > 500 && worst < 1e-3f, $"as the engine evaluates them (off by {worst})");
            Check(JsonSerializer.Serialize(Curve.Lines((0, 1), (2, 3))) == "[[0,1],[2,3]]", "lines are pairs in JSON");
            bool threw = false;
            try { JsonSerializer.Deserialize<Curve>("5"); } catch (JsonException) { threw = true; }
            Check(threw, "not a curve: JsonException");

            // reading allocates nothing and asks the engine once
            int reads = FakeCurves.Reads;
            float sum = 0;
            long before = GC.GetAllocatedBytesForCurrentThread();
            for (int i = 0; i < 1000; i++) sum += lines.Evaluate(i * 0.1f);
            Check(GC.GetAllocatedBytesForCurrentThread() == before && FakeCurves.Reads == reads && sum > 0, "Evaluate allocates nothing");
        }
        finally
        {
            Native.Api = saved;
        }
    }
}
