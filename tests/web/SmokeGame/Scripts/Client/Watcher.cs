using MultiEngine;
namespace WebSmoke;
// The client: reads the replicated angle and shows it as the camera's background (run-smoke.sh checks the log lines).
// It plays streamed music and a beep twice a second (smoke.cjs listens to what the page plays).
// T takes the player to the map Arena, whose mesh and sound the page downloads only then.
public sealed class Watcher : ClientSystem
{
    static readonly AssetRef Beep = new(0x3eb50c0000000011), Music = new(0x3eb50c0000000012);
    int _frames;
    float _untilBeep;
    public override void OnStart()
    {
        Audio.PlayOneShot(Music);
        LoadingScreen.SetVar("tip", "Built in pieces, behind the game's own screen");
        _ = Build();
    }
    // Heavy work without a change of map: behind the loading screen, in pieces, so that frames are drawn meanwhile.
    async Task Build()
    {
        while (LoadingScreen.IsShown || !World.Query<Spin>().Any()) await Work.NextFrame();
        bool covered = false;
        int from = _frames, to = 0;
        await LoadingScreen.Run("Building", async load =>
        {
            covered = load.IsCovered;
            for (int i = 0; i < 200; i++)
            {
                long end = Environment.TickCount64 + 2;
                while (Environment.TickCount64 < end) { }
                load.Progress = (i + 1) / 200f;
                await Work.Yield();
            }
            to = _frames;
        });
        Log.Info($"web smoke: built behind the loading screen: covered {covered}, drawn meanwhile {to - from > 3}, gone {!LoadingScreen.IsShown}");
    }
    [Handler] void OnMapChanged(in MapChanged e) => Log.Info($"web smoke: in the map {e.Map}");
    [Handler] void OnHidden(in LoadingScreenHidden e) => Log.Info($"web smoke: the player sees {e.Map}");
    public override void OnTick(float dt)
    {
        ++_frames;
        if ((_untilBeep -= dt) <= 0)
        {
            _untilBeep = 0.5f;
            Audio.PlayOneShot(Beep);
        }
        float angle = -1;
        foreach (var e in World.Query<Spin>())
        {
            angle = World.Get<Spin>(e).Angle;
            if (Input.WasPressed(Key.T)) Net.Send(new Travel(e));
        }
        // proof on screen: the camera's background turns from dark to a green that pulses with the server's spin
        foreach (var c in World.Query<Camera>())
        {
            ref var camera = ref World.Get<Camera>(c);
            camera.ClearColor = angle < 0 ? new Color32(40, 0, 0, 255) : new Color32(20, (byte)(120 + 100 * MathF.Sin(angle)), 60, 255);
        }
        if (_frames % 30 == 0) Log.Info($"web smoke: client frame {_frames}, spin {angle:F2}");
    }
}
