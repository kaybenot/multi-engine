using System.Numerics;
using MultiEngine;

namespace {{NAMESPACE}};

/// <summary>Client-side logic: presentation, input, UI. One instance per client world.</summary>
public sealed class {{NAME}} : ClientSystem
{
    public override void OnTick(float dt)
    {
    }

    public override void OnComponentChanged(EntityId entity, ComponentType type, ulong fieldMask)
    {
    }

    // [Handler] private void OnSomething(SomeMessage msg) { }
}
