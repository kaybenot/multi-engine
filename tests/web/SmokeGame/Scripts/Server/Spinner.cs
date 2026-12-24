using MultiEngine;
namespace WebSmoke;
// The local server: one replicated entity whose angle grows every tick; the player views the world from it.
public sealed class Spinner : ServerSystem
{
    EntityId _box;
    public override void OnStart()
    {
        MakeBox();
        Log.Info("web smoke: server started");
    }
    void MakeBox()
    {
        _box = World.Create();
        World.Add(_box, new Transform { Position = new System.Numerics.Vector3(0, 0, 0), Rotation = System.Numerics.Quaternion.Identity, Scale = System.Numerics.Vector3.One });
        World.Add(_box, new Spin());
    }
    public override void OnPlayerConnected(Player player)
    {
        if (!World.IsAlive(_box)) MakeBox();  // the last player took it to the other map
        World.SetOwner(_box, player);
        Net.SetViewer(player, _box);  // the player sees the world from the box
    }
    public override void OnPlayerArrived(Player player, EntityId entity)
    {
        World.Destroy(_box);
        _box = entity;  // the player's own box travelled along
        Log.Info($"web smoke: a player arrived in {Maps.Current.Map}");
    }
    [Handler] void OnTravel(Player from, Travel msg)
    {
        if (msg.Traveller == _box) Maps.Transfer(from, "Arena");
    }
    public override void OnTick(float dt)
    {
        if (!World.IsAlive(_box)) return;  // its player went to the other map
        ref var s = ref World.Get<Spin>(_box); s.Angle += dt;
    }
}
