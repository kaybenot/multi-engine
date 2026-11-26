# Projectiles (me.projectiles)

Projectiles on a known path. A ballistic projectile goes over the network **once**, when it starts (position, velocity, gravity, drag, seed, time, owner, type); every machine computes where it is as a function of time, so nothing is sent while it flies. Thousands of projectiles live in dense arrays, without allocations.

- **A path in segments**: a change of course (a deflection, a capture, a new owner) adds a segment from a moment ([Projectiles.Redirect](api:Projectiles.Redirect)); a client that hears of it late catches the new path up smoothly.
- **The static world** is hit on every machine (the same colliders); **entities** only on the server — as an interaction request ([me.interactions](package:me.interactions)) with the projectile's number in the data. With `TargetView` the projectile's place on the target's time axis (what the target saw) comes straight from the path, the target's place from the history.
- **A predicted shot**: the shooter's client shows the projectile at once ([Projectiles.SpawnBallistic](api:Projectiles.SpawnBallistic) on the client); the server's game code creates it from the input, at the input's time (back-dated at most by the compensation limit), and the server's start replaces the prediction without a visible change.
- **Projectiles simulated on the server** (homing, channelled, areas) are ordinary entities with [NetFidelity](api:NetFidelity): replicated and recorded into the history like members of groups; their hits are the same interaction requests.

## Example

```csharp
// server: an arrow from the player's input, from the moment it was pressed
foreach (var e in Inputs.ThisTick(player))
    if (e.Channel == _shoot && e.Pressed)
        Projectiles.SpawnBallistic(new BallisticSpec {
            Origin = bow, Velocity = aim * 40f, Gravity = new(0, -9.81f, 0), Radius = 0.05f, MaxLifetime = 4f,
            Owner = archer, Type = ProjectileTypes.Arrow, Interaction = InteractionTypes.Shot, Start = e.Time });

// the game's rule (shared): a block in its window deflects the arrow
[InteractionResolver(InteractionTypes.Shot)]
static InteractionResult Shot(in InteractionContext ctx) =>
    Actions.IsInWindow(ctx.Target, ActionTags.Block, ctx.JudgeTime) ? InteractionResult.Of(Outcomes.Deflected) : InteractionResult.Of(Outcomes.Hit);

// server: the result
[Handler] void OnResolved(in InteractionResolved r)
{
    uint arrow = Projectiles.FromPayload(r);  // the projectile's number from the request's data
    if (r.Outcome == Outcomes.Deflected) Projectiles.Redirect(arrow, -velocity, newOwner: r.Target, at: r.Contact);
    else Projectiles.Remove(arrow);
}
```

The project names its kinds of projectiles in **Project Settings → Interactions → Projectile types** (`ProjectileTypes.*`). A client draws projectiles itself: [Projectiles.All](api:Projectiles.All) gives each one's position and velocity as it is shown. The end of a flight: the [ProjectileEnded](api:ProjectileEnded) event.
