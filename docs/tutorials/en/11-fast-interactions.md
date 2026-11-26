# 10. Fast interactions over the network: a block that counts as you saw it

A training dummy stands on the level and swings a blow every second and a half. The player defends with a key: if
they guarded in time **on their own screen**, the blow is blocked, whatever their ping. The player's client knows the
result at once (it predicts it with the same code as the server), and at the moment of contact both characters stop for
an instant until the result comes. The rule of the fight (what blocks, what hits) is your code: the engine only says who
saw what and when.

| Term | What it is |
|---|---|
| **action** (`.action`) | a move with a timeline and named windows (e.g. a `Guard` window for the first 180 ms) |
| **interaction** | something between two entities at the moment of contact (a blow, an arrow), resolved by game code |
| **judge** | the player whose view counts; `TargetView`: the target - what the target saw |
| **high-fidelity group** | entities close to each other (`NetFidelity`): every client shows them with one small delay, and the server keeps their history |

What exactly each side sees: [What the source, the target and a watcher see](source-target-watcher.md).

## Project settings

1. **Window → Packages**: enable `me.actions` and `me.interactions`.
2. **Project Settings → Input**, map `Player`: add the action `Guard` (a button, e.g. the `F` key) and tick **Network (input stream)**: the server gets every press with the moment it was read.
3. **Project Settings → Actions**: add the tags `Attack` and `Guard`.
4. **Project Settings → Interactions**: add the type `Slash`, judged **TargetView**, compensation limit `200 ms`.

## Two actions

1. In the Project window: **Create → Action**, named `Slash.action`. In the Action window set the length to `0.7 s` and add an `Attack` track with the range `0.30–0.38 s`: that is when the blade lands.
2. **Create → Action**, `Guard.action`: length `0.5 s`, a `Guard` track with the range `0–0.18 s`: how long a guard works.

## The dummy and the player in a group

1. **Entity → 3D Object → Cube**, named `Dummy`, Position `0, 0, 2`, Scale `0.8, 1.8, 0.8`.
2. Add the **NetFidelity** component (Reach `3`): it forms a high-fidelity group with anyone who comes within 3 m.
3. Open `Player.prefab` and add **NetFidelity** (Reach `3`) and **HistoryShape** (radius `0.4`, height `1.8`) too.

In `Scripts/Shared` create the file `Sparring.cs`: the dummy's component and the rule of a blow. The rule is shared, because both sides run it.

```csharp
using MultiEngine;

namespace FirstGame;

/// <summary>A training dummy: the blow it swings, the guard players use against it.</summary>
[Component]
public partial struct Sparring : IComponent
{
    [AssetType(AssetKind.Action)] public AssetRef Slash;
    [AssetType(AssetKind.Action)] public AssetRef Guard;
    public float Timer;
}

public static class SparringRules
{
    public const uint Hit = 1, Blocked = 2;

    // The target judges: JudgeTime is the moment it saw the contact on its own screen.
    [InteractionResolver(InteractionTypes.Slash)]
    static InteractionResult Slash(in InteractionContext ctx) =>
        Actions.IsInWindow(ctx.Target, ActionTags.Guard, ctx.JudgeTime) ? InteractionResult.Of(Blocked) : InteractionResult.Of(Hit);
}
```

Give `Dummy` the component **FirstGame → Sparring** and drag `Slash.action` and `Guard.action` onto its fields.

## The server: the guard from the press, the blow at the contact

In `Scripts/Server` create the system `SparringSystem`:

```csharp
using System.Collections.Generic;
using System.Numerics;
using MultiEngine;

namespace FirstGame;

public sealed class SparringSystem : ServerSystem
{
    readonly List<(EntityId Source, EntityId Target, long Contact)> _blows = new();
    int _guard;

    public override void OnStart() => _guard = Inputs.Channel("Player/Guard");

    public override void OnTick(float dt)
    {
        foreach (var dummy in World.Query<Sparring>())
        {
            var s = World.Get<Sparring>(dummy);  // a copy: Actions.Start adds components to entities
            // players: the guard from the moment the player pressed it (not when it arrived)
            foreach (var hero in World.Query<CharacterController>())
                foreach (var e in Inputs.ThisTick(World.OwnerOf(hero)))
                    if (e.Channel == _guard && e.Pressed) Actions.Start(hero, s.Guard, at: e.Time);

            // the dummy: a blow every 1.5 s at the nearest player; the contact in the Attack window
            ref float timer = ref World.Get<Sparring>(dummy).Timer;
            if ((timer -= dt) > 0) continue;
            timer = 1.5f;
            var target = Nearest(dummy);
            if (!target.IsValid) continue;
            long start = Actions.Start(dummy, s.Slash);
            if (start != NetTime.None && Actions.NextWindow(s.Slash, ActionTags.Attack, 0, out long begin, out _))
                _blows.Add((dummy, target, start + begin));
        }
        // the blade reaches its target: the interaction at that moment
        for (int i = _blows.Count - 1; i >= 0; i--)
            if (NetTime.Now >= _blows[i].Contact)
            {
                Interactions.Request(_blows[i].Source, _blows[i].Target, InteractionTypes.Slash, _blows[i].Contact);
                _blows.RemoveAt(i);
            }
    }

    [Handler]
    void OnResolved(in InteractionResolved r) =>
        Log.Info(r.Outcome == SparringRules.Blocked ? "Blocked!" : "Hit");

    EntityId Nearest(EntityId from)
    {
        var at = World.Get<Transform>(from).Position;
        EntityId best = EntityId.None;
        float distance = 3f;
        foreach (var hero in World.Query<CharacterController>())
        {
            float d = Vector3.Distance(at, World.Get<Transform>(hero).Position);
            if (d < distance) (best, distance) = (hero, d);
        }
        return best;
    }
}
```

Two moments matter: `Actions.Start(..., at: e.Time)` starts the guard from the moment it was pressed on the player's screen, and `Interactions.Request(..., contact)` asks for an interaction at the moment the blade reaches the target. The server waits until it has the player's inputs up to the moment the player saw the contact (at most 200 ms) and then calls `SparringRules.Slash`.

## The client: a moment of stillness

In `Scripts/Client` create the system `SparringEffects`:

```csharp
using System;
using MultiEngine;

namespace FirstGame;

public sealed class SparringEffects : ClientSystem
{
    // the contact shows on this screen: both stand still until the result comes (50-220 ms)
    [Handler]
    void OnContact(in InteractionContact c)
    {
        Span<EntityId> both = stackalloc EntityId[] { c.Source, c.Target };
        Presentation.HitStop(both, 50, 220, c.Id);
    }

    // the judge's client knows the result at once
    [Handler]
    void OnPredicted(in InteractionPredicted p) =>
        Log.Info(p.Outcome == SparringRules.Blocked ? "Blocked (at once)" : "Hit (at once)");
}
```

## Try it with a bad network

1. In **Play settings** set 2 clients, and in **Simulated network** tick *per client*: client 0 - the preset *Good (20 ms)*, client 1 - *Poor (150 ms)*.
2. Press **Play** and walk both characters up to the dummy. Guard (`F`) when the blade comes down on your screen: the block counts the same at 20 and at 150 ms.
3. **Window → Network → Interaction Debugger** shows every resolution: who judged it, how much later it saw the contact, whether it had all its inputs and what its client predicted.

## Next

Arrows you can deflect: package [me.projectiles](package:me.projectiles). A complete sample with AI and arrows: **Window → Packages → Interactions → Interaction Sandbox → Import**.

[Actions.Start](api:Actions.Start), [Actions.IsInWindow](api:Actions.IsInWindow), [Interactions.Request](api:Interactions.Request), [InteractionResolver](api:InteractionResolverAttribute), [Presentation.HitStop](api:Presentation.HitStop), [Inputs.ThisTick](api:Inputs.ThisTick), [NetFidelity](api:NetFidelity), the pages of packages [Actions](package:me.actions) and [Interactions](package:me.interactions).
