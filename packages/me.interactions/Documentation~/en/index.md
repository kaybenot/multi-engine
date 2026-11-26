# Interactions (me.interactions)

Judging fast interactions between entities (a blow, a shot, a grab) as one of the parties saw them. The engine does not know what a hit, a block or a parry is: game code **requests** an interaction (source, target, type, the moment of contact, data) and **resolves** it with its own rule — a resolver, a pure function of a context that returns an outcome. The engine decides **when**, and **in whose view**.

## Judging policies

The project defines its interaction types (**Project Settings → Interactions**, `InteractionTypes.*` in C#), each with a policy:

| Policy | Judged | Example |
|---|---|---|
| `TargetView` | as the target saw it: its delay of the group and its inputs up to the moment it saw the contact | a block, a parry, a dodge |
| `SourceView` | as the source saw it | aiming a shot |
| `ServerTime` | on the server's time, no compensation | AI, the environment |

A party without a client (AI) has no view delay: `TargetView` with an AI target is `ServerTime`.

## How it goes

1. Game code on the server detects a contact (a sweep of an action's volume, a projectile) and calls [Interactions.Request](api:Interactions.Request).
2. The interaction waits until the server has **all of the judge's inputs** up to the moment it saw the contact (the input stream's watermark), or until the type's **compensation limit** passed (200 ms after that moment by default; then without the missing inputs: holding packets back gives no defense).
3. The resolver ([InteractionResolver](api:InteractionResolverAttribute)) gets an [InteractionContext](api:InteractionContext): the parties as the judge saw them, the moment it saw it (`JudgeTime`), its inputs (`ctx.Inputs`), whether the source's action was interrupted before or after the contact.
4. Results are applied in a fixed order (the moment in the judge's view, the type's priority, source, target, number) and go out as [InteractionResolved](api:InteractionResolved) to the server's game code and to every client that sees a party.

The judge's client gets the request at once and runs **the same resolver on the same data** the moment it sees the contact: it shows the result immediately ([InteractionPredicted](api:InteractionPredicted)). If the server decides otherwise, `InteractionResolved` comes with `Corrected`.

## Example

```csharp
// Scripts/Shared: the game's rule (the server and the judge's client)
public static class CombatRules
{
    [InteractionResolver(InteractionTypes.Hit)]
    static InteractionResult Hit(in InteractionContext ctx)
    {
        if (ctx.SourceInterrupted && !ctx.SourceInterruptedAfterView) return InteractionResult.Of(Outcomes.None);
        if (Actions.IsInWindow(ctx.Target, ActionTags.Parry, ctx.JudgeTime)) return InteractionResult.Of(Outcomes.Parried);
        return InteractionResult.Of(Outcomes.Hit);
    }
}

// Scripts/Server: a request at the contact, the result when it is resolved
public sealed class CombatSystem : ServerSystem
{
    [Handler] void OnAction(in ActionEvent e)
    {
        if (e.Name == "hit" && FindTarget(e.Entity) is { } target)
            Interactions.Request(e.Entity, target, InteractionTypes.Hit, e.Time);
    }
    [Handler] void OnResolved(in InteractionResolved r)
    {
        if (r.Outcome == Outcomes.Hit) World.Get<Health>(r.Target).Value -= 10;
    }
}
```

## Causality (1v1v1)

What the judge saw counts. If a third entity interrupted the source's action **before** the moment of contact (on the judge's axis — the same order as on the server's), the blow never landed: the context has `SourceInterrupted` without `SourceInterruptedAfterView`. An interruption **after** the contact gives `SourceInterruptedAfterView`: the game decides whether that is a trade of blows.

## Tools

The MCP tool `interaction_log` returns the newest resolutions with their reasons (type, policy, judge, when it saw the contact, its view delay, whether its inputs were complete, the outcome and the game's reason code, how long the server waited). The Instances window shows waiting, resolved, resolved at the limit and the cost per tick.
