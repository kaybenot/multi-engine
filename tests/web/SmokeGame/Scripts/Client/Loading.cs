using MultiEngine;
namespace WebSmoke;
// Loading screens in a browser: the game's own (Assets/Ui/Loading.meui), and heavy work behind it without a change of map.
// In a file of its own: scripts/docker/smoke.sh tries the last released engine with this game and leaves it out.
public sealed class Loading : ClientSystem
{
    int _frames;
    public override void OnStart()
    {
        LoadingScreen.SetVar("tip", "Built in pieces, behind the game's own screen");
        _ = Build();
    }
    public override void OnTick(float dt) => ++_frames;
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
    [Handler] void OnHidden(in LoadingScreenHidden e) => Log.Info($"web smoke: the player sees {e.Map}");
}
