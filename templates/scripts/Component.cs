using System.Numerics;
using MultiEngine;

namespace {{NAMESPACE}};

/// <summary>
/// Component = data only. Add it to entities in the editor (Inspector > Add component).
/// [Sync] fields are sent to clients: Unreliable (often changing), Reliable, OwnerOnly.
/// Fields without [Sync] stay on the server.
/// </summary>
[Component]
public partial struct {{NAME}} : IComponent
{
    [Sync(SyncMode.Reliable)] public int Value;
    public float Timer;

    public {{NAME}}()
    {
        Value = 0;
        Timer = 0;
    }
}
