using MultiEngine;
namespace WebSmoke;
// The local server: one replicated entity whose angle grows every tick; the player views the world from it.
public sealed class Spinner : ServerSystem
{
    EntityId _box;
    public override void OnStart()
    {
        _box = World.Create();
        World.Add(_box, new Transform { Position = new System.Numerics.Vector3(0, 0, 0), Rotation = System.Numerics.Quaternion.Identity, Scale = System.Numerics.Vector3.One });
        World.Add(_box, new Spin());
        Log.Info("web smoke: server started");
    }
    public override void OnPlayerConnected(Player player)
    {
        World.SetOwner(_box, player);
        Net.SetViewer(player, _box);  // the player sees the world from the box
    }
    public override void OnTick(float dt) { ref var s = ref World.Get<Spin>(_box); s.Angle += dt; }
}
