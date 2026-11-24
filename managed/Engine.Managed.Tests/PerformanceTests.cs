using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using MultiEngine;
using MultiEngine.Interop;

namespace MultiEngine.Tests;

// MultiEngine.Performance without the C++ engine: a fake ring behind the native API (values 1..100),
// enough to check that reading statistics, history and spikes, setting metrics and measuring allocate nothing,
// and that the native numbers reach the C# structs in the right places.
internal static unsafe partial class Program
{
    private static class FakePerf
    {
        public static double Added;
        private static readonly byte[] Name = "Test metric\0"u8.ToArray();
        private static readonly GCHandle Pinned = GCHandle.Alloc(Name, GCHandleType.Pinned);

        [UnmanagedCallersOnly] public static int Count() => 40;
        [UnmanagedCallersOnly] public static byte* NameOf(int id) => (byte*)Pinned.AddrOfPinnedObject();
        [UnmanagedCallersOnly] public static int Info(int id) => 1 | 2 << 8;  // milliseconds, time
        [UnmanagedCallersOnly] public static void Set(int id, double v) => Added = v;
        [UnmanagedCallersOnly] public static void Add(int id, double v) => Added += v;
        [UnmanagedCallersOnly] public static float Value(int id) => 100;
        [UnmanagedCallersOnly] public static double Current(int id) => Added;
        [UnmanagedCallersOnly] public static int Active() => 0;
        [UnmanagedCallersOnly] public static uint FramesIn(double seconds) => 60;
        [UnmanagedCallersOnly]
        public static int Stats(int id, uint frames, float* o)
        {
            o[0] = 50.5f; o[1] = 1; o[2] = 100; o[3] = 50.5f; o[4] = 95.05f; o[5] = 99.01f; o[6] = 1; o[7] = 100; o[8] = 100;  // no allocation in the fake either
            return 1;
        }
        [UnmanagedCallersOnly]
        public static uint History(int id, float* o, uint capacity)
        {
            uint n = Math.Min(capacity, 100u);
            for (uint i = 0; i < n; i++) o[i] = 100 - n + i + 1;
            return n;
        }
        [UnmanagedCallersOnly]
        public static uint Spikes(NativeSpike* o, uint capacity)
        {
            uint n = Math.Min(capacity, 2u);
            for (uint i = 0; i < n; i++)
            {
                o[i] = default;
                o[i].Frame = 10 + i;
                o[i].FrameMs = 40;
                o[i].ZoneCount = 1;
                o[i].Zones[0] = new NativeSpikeZone { Metric = 33, Ms = 30 };
            }
            return n;
        }
    }

    private static void PerformanceWithoutAllocations()
    {
        var saved = Native.Api;
        var api = (NativeApi*)NativeMemory.AllocZeroed((nuint)sizeof(NativeApi));
        try
        {
            api->Log = &FakeWorld.Log;
            api->PerfCount = &FakePerf.Count;
            api->PerfName = &FakePerf.NameOf;
            api->PerfGroup = &FakePerf.NameOf;
            api->PerfInfo = &FakePerf.Info;
            api->PerfSet = &FakePerf.Set;
            api->PerfAdd = &FakePerf.Add;
            api->PerfValue = &FakePerf.Value;
            api->PerfCurrent = &FakePerf.Current;
            api->PerfStats = &FakePerf.Stats;
            api->PerfHistory = &FakePerf.History;
            api->PerfFramesIn = &FakePerf.FramesIn;
            api->PerfSpikes = &FakePerf.Spikes;
            api->ProfileActive = &FakePerf.Active;
            Native.Api = api;

            Metric frame = Stat.FrameTime;
            var custom = Performance.MetricAt(33);
            Check(custom.IsValid && custom.Name == "Test metric" && custom.Unit == Unit.Milliseconds && custom.Kind == MetricKind.Time, "a metric's description");
            var s = Performance.Stats(Stat.FrameTime, 100);
            Check(s.Average == 50.5f && s.Min == 1 && s.Max == 100 && s.Median == 50.5f && s.P95 == 95.05f && s.P99 == 99.01f &&
                  s.Low1Percent == 1 && s.High1Percent == 100 && s.Samples == 100, "statistics reach C# in their places");
            Span<float> history = stackalloc float[16];
            Check(frame.History(history) == 16 && history[15] == 100 && history[0] == 85, "history: the newest last");
            Span<Spike> spikes = stackalloc Spike[4];
            Check(Performance.Spikes(spikes) == 2 && spikes[1].Frame == 11 && spikes[1].CauseCount == 1 &&
                  spikes[1].Cause(0).Metric.Id == 33 && spikes[1].Cause(0).Milliseconds == 30, "spikes with their causes");
            FakePerf.Added = 0;
            using (custom.Measure()) Thread.SpinWait(1000);
            Check(FakePerf.Added > 0, "Measure adds the elapsed milliseconds");

            // once warm, nothing of this allocates
            float sum = 0;
            for (int warm = 0; warm < 3; warm++) sum += Work(custom, history, spikes);
            long before = GC.GetAllocatedBytesForCurrentThread();
            for (int i = 0; i < 1000; i++) sum += Work(custom, history, spikes);
            long allocated = GC.GetAllocatedBytesForCurrentThread() - before;
            Check(allocated == 0 && sum > 0, $"reading statistics, history and spikes, setting and measuring metrics allocates nothing (allocated {allocated} bytes)");
        }
        finally
        {
            Native.Api = saved;
            NativeMemory.Free(api);
        }
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static float Work(Metric custom, Span<float> history, Span<Spike> spikes)
    {
        float sum = Performance.Value(Stat.Fps) + Performance.Stats(Stat.FrameTime, 120).P99 + custom.StatsOver(1.0).Average;
        sum += custom.History(history);
        sum += Performance.Spikes(spikes);
        custom.Set(sum);
        custom.Add(1);
        using (custom.Measure()) sum += 1;
        sum += (float)custom.Current;
        return sum;
    }
}
