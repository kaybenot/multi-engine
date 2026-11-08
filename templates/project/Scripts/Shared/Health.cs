using MultiEngine;

namespace {{NAMESPACE}};

// A component: plain data. Fields marked [Sync] are replicated to clients.
[Component]
public partial struct Health : IComponent
{
    [Sync(SyncMode.Reliable)] public int Current;
    [Sync(SyncMode.Reliable)] public int Max;

    public Health()
    {
        Current = Max = 100;
    }
}
