# Actions (me.actions)

Timed actions for fast networked gameplay: an `.action` file has a length, tracks of **tagged ranges**, **events**, **root motion** and **volumes** (the path of a bone or a weapon as a series of capsules), baked from an animation clip. Every machine evaluates an action from its start time, with integers (network time in µs), so the server and every client answer "was the action in range X at time T" the same way. An action goes over the network as **one reliable change** of the [ActionState](api:ActionState) component when it starts (and when it is interrupted), never per tick.

The engine does not know what a parry, a block or a dodge is: the project names its tags (**Project Settings → Actions**, `ActionTags.*` in C#), and game code asks [Actions.IsInWindow](api:Actions.IsInWindow).

## Example

```csharp
// Scripts/Shared: a rule both the server and the client run
public static class Combat
{
    public static bool Blocked(EntityId defender, long contactTime) =>
        Actions.IsInWindow(defender, ActionTags.Block, contactTime);
}

// Scripts/Server: the attack starts from the player's input, at the moment it was pressed
public sealed class AttackSystem : ServerSystem
{
    int _attack;
    public override void OnStart() => _attack = Inputs.Channel(InputActions.Player.Attack);
    public override void OnTick(float dt)
    {
        foreach (var (player, hero) in Heroes())
            foreach (var e in Inputs.ThisTick(player))
                if (e.Channel == _attack && e.Pressed) Actions.Start(hero, World.Get<Hero>(hero).Slash, at: e.Time);
    }
}

// Scripts/Client: the owner starts the action at once (predicted), with the input's time
public sealed class AttackInput : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (Input.Action(InputActions.Player.Attack).WasPressed && OwnHero() is { } hero)
            Actions.Start(hero, World.Get<Hero>(hero).Slash, at: NetTime.Now);
    }
}
```

The `Attack` input action has **Network (input stream)** checked, so the server gets the press with its exact time ([Inputs](api:Inputs)). The server's start is back-dated to that time (at most **Max back-dating**, 250 ms by default); the start the owner predicted has the same time, so the server confirms it. A start the server did not make goes back after about one round trip.

## The .action file

Create one with **Create → Action** in the Project window. Double-click opens the **Action** window (Window → Gameplay → Action):

- **timeline**: a track per tag (one of the project's tags), ranges: double-click adds, dragging moves, the edges resize, right click removes; the events row (red: server, gameplay; blue: cosmetic, clients only),
- **clip**: a model or `.clip` file (drag it from the Project window) and the clip's name; the action's clip plays on an entity with an `AnimationPlayer` from the moment the action started (a start that arrives late enters at the right phase),
- **root motion**: none, manual keys or **baked from the clip**,
- **volumes**: a bone, a radius and a segment in the bone's space; **Bake from clip** stores where they are 60 times a second (capsules in the entity's space at the start of the action), so the server checks hits without poses,
- **preview**: the entity selected in the scene with a model shows the clip at the playhead, with the volumes and the root motion path; Ctrl+Z undoes changes.

The file is readable JSON (`length`, `clip`, `tracks`, `events`, `rootMotion`, `volumes`); the editor compiles it into `Library/Imported/<id>.action` (game builds copy compiled actions to the server and the clients). An AI assistant changes it with the MCP tool `action_asset`.

## API

| You want | Use |
|---|---|
| start / interrupt an action | [Actions.Start](api:Actions.Start), [Actions.Interrupt](api:Actions.Interrupt) |
| was the entity's action in a range of a tag at time T | [Actions.IsInWindow](api:Actions.IsInWindow) |
| the time a client shows an entity at (its own: now, others: behind) | [Actions.ViewTime](api:Actions.ViewTime) |
| the run of an action at time T (start, end, seed, parameter) | [Actions.RunAt](api:Actions.RunAt) |
| root motion between phases | [Actions.RootMotion](api:Actions.RootMotion) |
| the capsules of a volume between phases (for sweeps) | [Actions.Sweep](api:Actions.Sweep) |
| an action's events | `[Handler] void OnAction(in ActionEvent e)` ([ActionEvent](api:ActionEvent)) |

The server emits events marked server when the action's time passes them; clients emit every event on the time axis they show the entity on. The Instances window shows the entities with actions, starts, interruptions, events and the cost per tick.
