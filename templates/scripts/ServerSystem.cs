using System.Numerics;
using MultiEngine;

namespace {{NAMESPACE}};

/// <summary>Server-side logic (authoritative). One instance per server world.</summary>
public sealed class {{NAME}} : ServerSystem
{
    public override void OnStart()
    {
    }

    public override void OnTick(float dt)
    {
        // foreach (var e in World.Query<SomeComponent>()) { ref var c = ref World.Get<SomeComponent>(e); ... }
    }

    // [Handler] private void OnSomething(Player from, SomeMessage msg) { }
}
