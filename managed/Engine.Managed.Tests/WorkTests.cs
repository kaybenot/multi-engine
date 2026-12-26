using System.Diagnostics;
using MultiEngine.Runtime;

namespace MultiEngine.Tests;

internal static partial class Program
{
    // MultiEngine.Work.Yield: the time of a frame is kept, several jobs get on in turn, a job's order stays.
    private static void WorkInPieces()
    {
        var sync = new WorldSyncContext();
        var log = new List<string>();
        async Task Job(string name, int pieces, int spinMs)
        {
            for (int i = 0; i < pieces; i++)
            {
                if (spinMs > 0) Spin(spinMs);
                log.Add(name + i);
                await new MultiEngine.Work.YieldAwaitable(sync, nextFrame: false);
            }
            log.Add(name + "!");
        }
        void Frame(float budgetMs)
        {
            sync.Pieces.BeginFrame(budgetMs, covered: false);
            sync.Run(ex => throw ex);
        }

        // time left and nobody else waits: it goes on at once
        sync.Pieces.BeginFrame(1000f, covered: false);
        using (sync.Enter()) _ = Job("a", 5, 0);
        Equal("a0 a1 a2 a3 a4 a!", string.Join(' ', log), "one job, enough time: no waiting");
        Check(!sync.HasWork, "nothing left");

        // no time: a piece a frame, never none
        log.Clear();
        sync.Pieces.BeginFrame(0f, covered: false);
        using (sync.Enter()) _ = Job("a", 3, 0);
        Equal(1, log.Count, "the first piece runs where the job started");
        Frame(0f);
        Equal(2, log.Count, "one piece a frame without time");
        Frame(0f);
        Frame(0f);
        Equal("a0 a1 a2 a!", string.Join(' ', log), "to its end");

        // two jobs take turns
        log.Clear();
        sync.Pieces.BeginFrame(0f, covered: false);
        using (sync.Enter())
        {
            _ = Job("a", 3, 0);
            _ = Job("b", 3, 0);
        }
        Frame(1000f);
        Equal("a0 b0 a1 b1 a2 b2 a! b!", string.Join(' ', log), "in turn");

        // the time of a frame is kept: about 5 pieces of 2 ms in 10 ms
        log.Clear();
        sync.Pieces.BeginFrame(0f, covered: false);
        using (sync.Enter()) _ = Job("a", 60, 2);
        int before = log.Count;
        Frame(10f);
        Check(log.Count - before is >= 1 and <= 6, $"pieces in 10 ms: {log.Count - before}");
        Check(sync.HasWork, "the rest waits");

        // NextFrame waits also when there is time
        int step = 0;
        async Task Steps()
        {
            step = 1;
            await new MultiEngine.Work.YieldAwaitable(sync, nextFrame: true);
            step = 2;
            await new MultiEngine.Work.YieldAwaitable(sync, nextFrame: true);
            step = 3;
        }
        var other = sync;
        sync = new WorldSyncContext();
        sync.Pieces.BeginFrame(1000f, covered: false);
        using (sync.Enter()) _ = Steps();
        Equal(1, step, "not in this frame");
        Frame(1000f);
        Equal(2, step, "the next one");
        Frame(1000f);
        Equal(3, step, "and the one after");

        // a world that ended drops its jobs
        int had = log.Count;
        other.Close();
        other.Run(ex => throw ex);
        Equal(had, log.Count, "nothing runs after Close");
        Check(MultiEngine.Work.Yield().IsCompleted && MultiEngine.Work.Budget == 0f, "outside of a world: nothing to wait for");
    }

    private static void Spin(int ms)
    {
        long end = Stopwatch.GetTimestamp() + ms * Stopwatch.Frequency / 1000;
        while (Stopwatch.GetTimestamp() < end) { }
    }
}
