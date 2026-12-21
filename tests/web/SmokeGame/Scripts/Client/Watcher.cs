using MultiEngine;
namespace WebSmoke;
// The client: reads the replicated angle and shows it as the camera's background (run-smoke.sh checks the log lines).
public sealed class Watcher : ClientSystem
{
    int _frames;
    public override void OnTick(float dt)
    {
        ++_frames;
        float angle = -1;
        foreach (var e in World.Query<Spin>()) angle = World.Get<Spin>(e).Angle;
        // proof on screen: the camera's background turns from dark to a green that pulses with the server's spin
        foreach (var c in World.Query<Camera>())
        {
            ref var camera = ref World.Get<Camera>(c);
            camera.ClearColor = angle < 0 ? new Color32(40, 0, 0, 255) : new Color32(20, (byte)(120 + 100 * MathF.Sin(angle)), 60, 255);
        }
        if (_frames % 30 == 0) Log.Info($"web smoke: client frame {_frames}, spin {angle:F2}");
    }
}
