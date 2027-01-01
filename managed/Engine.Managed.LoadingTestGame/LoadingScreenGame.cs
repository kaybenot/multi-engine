namespace MultiEngine.LoadingTestGame;

// The game that the C++ test managed_loading_tests plays: loading screens shown by game code, and work in pieces. What
// happened is in the component Test.Loading of the player's entity (the server's part) and in the screen's variables (the
// client's part).

/// <summary>What the server's part of the test does and did.</summary>
[Component("Test.Loading")]
public partial struct LoadingProbe : IComponent
{
    /// <summary>Set by the test: 1 moves the player behind their screen, 2 does it with work that throws.</summary>
    [Sync] public int Order;
    /// <summary>1 once the work of the order runs, 2 once it is over.</summary>
    [Sync] public int State;
    /// <summary>The player was behind the screen when the work ran.</summary>
    [Sync] public int Behind;
    /// <summary>PlayerLoaded events.</summary>
    [Sync] public int Loaded;
    /// <summary>Ticks the work took.</summary>
    [Sync] public int Ticks;
}

internal sealed class LoadingServer : ServerSystem
{
    private readonly Dictionary<Player, EntityId> _entities = new();

    public override void OnPlayerConnected(Player player)
    {
        var e = World.Create();
        World.Add(e, new Transform { Position = new WorldPosition(1, 0, 1) });
        World.Add(e, new LoadingProbe());
        World.SetOwner(e, player);
        Net.SetViewer(player, e);
        _entities[player] = e;
    }

    [Handler]
    private void OnLoaded(in PlayerLoaded e) => World.Get<LoadingProbe>(_entities[e.Player]).Loaded++;

    public override void OnTick(float dt)
    {
        foreach (var (player, e) in _entities)
        {
            ref var probe = ref World.Get<LoadingProbe>(e);
            if (probe.Order == 0) continue;
            int order = probe.Order;
            probe.Order = 0;
            _ = Move(player, e, order);
        }
    }

    private async Task Move(Player player, EntityId e, int order)
    {
        try
        {
            await Net.LoadingScreen(player, "@test.travel", async load =>
            {
                uint from = Net.Tick;
                Set(e, state: 1, behind: Net.IsLoading(player) ? 1 : 0);
                Work.Budget = 0.000001f;  // a piece a tick: less than any piece takes (a microsecond is enough for two on a fast machine)
                for (int i = 0; i < 10; i++)
                {
                    load.Progress = i / 10f;
                    await Work.Yield();
                }
                Work.Budget = 0f;
                World.Get<LoadingProbe>(e).Ticks = (int)(Net.Tick - from);
                World.Get<Transform>(e).Position = new WorldPosition(50, 0, 60);
                if (order == 2) throw new InvalidOperationException("the test's");
            });
        }
        catch (InvalidOperationException) { }
        Set(e, state: 2, behind: null);
    }

    private void Set(EntityId e, int state, int? behind)
    {
        ref var probe = ref World.Get<LoadingProbe>(e);
        probe.State = state;
        if (behind is { } b) probe.Behind = b;
    }
}

internal sealed class LoadingClient : ClientSystem
{
    private int _shown, _hidden, _spawned, _changed;

    public override void OnStart() => _ = Prepare();
    public override void OnEntitySpawned(EntityId entity) => LoadingScreen.SetVar("spawned", (double)++_spawned);
    public override void OnComponentChanged(EntityId entity, ComponentType type, ulong fieldMask)
    {
        if (type.Is<Transform>()) LoadingScreen.SetVar("changed", (double)++_changed);
    }

    // without a change of map, as soon as the game starts
    private async Task Prepare()
    {
        LoadingScreen.SetVar("tip", "A tip");
        while (!Net.Self.IsValid || LoadingScreen.IsShown) await Work.NextFrame();
        bool covered = false;
        await LoadingScreen.Run("@test.planet", async load =>
        {
            covered = load.IsCovered && LoadingScreen.Step == "@test.planet";
            for (int i = 0; i < 20; i++)
            {
                load.Progress = (i + 1) / 20f;
                await Work.Yield();
            }
            LoadingScreen.SetVar("progress_seen", LoadingScreen.Progress);
        });
        LoadingScreen.SetVar("covered", covered);
        LoadingScreen.SetVar("gone", !LoadingScreen.IsShown);
        try { await LoadingScreen.Run("fails", _ => throw new InvalidOperationException("the test's")); }
        catch (InvalidOperationException) { LoadingScreen.SetVar("threw", true); }
        LoadingScreen.SetVar("done", true);
    }

    [Handler] private void OnShown(in LoadingScreenShown e) => LoadingScreen.SetVar("shown", (double)++_shown);
    [Handler] private void OnHidden(in LoadingScreenHidden e) => LoadingScreen.SetVar("hidden", (double)++_hidden);
}
