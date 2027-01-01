using MultiEngine;
using MultiEngine.Runtime;

namespace MultiEngine.Tests;

// Callbacks that come hundreds of times a tick go only to the systems that have code for them.
internal static partial class Program
{
    private abstract class Quiet : ClientSystem { public override void OnTick(float dt) { } }
    private sealed class Deaf : Quiet { }
    private sealed class Listener : ClientSystem { public override void OnComponentChanged(EntityId entity, ComponentType type, ulong fieldMask) { } }
    private abstract class ListeningBase : ClientSystem { public override void OnEntitySpawned(EntityId entity) { } }
    private sealed class Heir : ListeningBase { }
    private sealed class OnServer : ServerSystem { }

    private static void SystemsToldOfChanges()
    {
        GameSystem[] all = { new Deaf(), new Listener(), new OnServer(), new Heir(), new Listener() };
        var changed = WorldContext.Overriding<ClientSystem>(all, s => s.OnComponentChanged);
        Check(changed.Length == 2 && changed[0] == all[1] && changed[1] == all[4], "only those with code of their own, in order");
        var spawned = WorldContext.Overriding<ClientSystem>(all, s => s.OnEntitySpawned);
        Check(spawned.Length == 1 && spawned[0] == all[3], "code of a base class of the game counts too");
        Equal(0, WorldContext.Overriding<ClientSystem>(all, s => s.OnComponentRemoved).Length, "nobody");
    }
}
