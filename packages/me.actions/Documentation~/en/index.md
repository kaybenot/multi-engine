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
- **clip**: a model or `.clip` file (drag it from the Project window) and the clip's name (empty: the file's first clip); the action's clip plays on an entity with an `AnimationPlayer` from the moment the action started (a start that arrives late enters at the right phase). On an entity whose `Animator` plays, the clip is laid over the state machine's pose until the action ends (`AnimationPlayer.EndTick`, moved earlier when the action is interrupted) and then fades back by the player's `fade`; one action right after another (a combo) cross-fades between their clips; **Body mask** (`clip.mask`: `upperBody`, `lowerBody`, `head`, `arms`, `leftArm`, `rightArm`, `legs`) limits the clip over the `Animator` to those bones, so a guard or a swing on the upper body leaves the legs to the locomotion,
- **root motion**: none, manual keys or **baked from the clip**,
- **volumes**: a bone, a radius and a segment in the bone's space; **Bake from clip** stores where they are 60 times a second (capsules in the entity's space at the start of the action; the segment is in metres in the bone's space without the bone's scale, as `Attachment` places a weapon), so the server checks hits without poses,
- **preview**: the entity selected in the scene with a model shows the clip at the playhead, with the volumes and the root motion path; Ctrl+Z undoes changes.

The file is readable JSON (`length`, `clip`, `tracks`, `events`, `rootMotion`, `volumes`); the editor compiles it into `Library/Imported/<id>.action` (game builds copy compiled actions to the server and the clients). An AI assistant changes it with the MCP tool `action_asset`.

## Root motion that moves the character (drive)

With a **drive** (`rootMotion.drive`, the **Drive** section of the Action window) the action's root motion moves the entity's `CharacterController`: a dash, a dodge, a launch, a knockback. The owner's client predicts that movement in its own steps, the server moves the character the same way in the same steps, so the dash is on the owner's screen at once and the server confirms it without a correction.

```json
"rootMotion": {
  "source": "manual",
  "keys": [[0, 0,0,0, 0], [0.28, 0,0,-3, 0], [0.4, 0,0,-3, 0]],
  "drive": {
    "mode": "controller",
    "range": [0, 0.28],
    "horizontal": "curve",
    "vertical": "none",
    "gravity": 1,
    "control": 0,
    "jump": false,
    "direction": "param",
    "impulses": [{ "time": 0, "velocity": [0, 7, 0], "set": true }]
  }
}
```

| Field | Meaning |
|---|---|
| `range` | the phases (seconds) in which the curve drives; outside it the character walks and falls as usual (default: the whole action) |
| `horizontal` | `curve`: the curve's x/z movement replaces walking; `none`: walking stays (an action with only impulses) |
| `vertical` | `curve`: the curve's y movement replaces falling (no gravity); `none`: gravity works |
| `gravity` | gravity scale while the curve drives (with `vertical: none`) |
| `control` | 0..1: how much of the player's walking is added to the curve |
| `jump` | whether the jump button works while the curve drives |
| `direction` | where the curve's forward (−z) points: `param` (the yaw in the start's `param`, [Actions.DirectionParam](api:Actions.DirectionParam)), `facing` (the character's yaw when the drive begins), `start` (the entity's rotation when the action was started), `world` (−z of the world) |
| `impulses` | at a phase the velocity is set to (`set`) or gets added this vector, in the drive's space (x right, y up, −z forward); each fires exactly once, also when the server learned of the start late. A launch of 7 m/s up reaches exactly v²/2g |

Start such an action on the owner's client and on the server **at the time of the same input** (as in the example above), with the same `param`. A dodge to where the stick points carries its direction in the param:

```csharp
// client
uint param = Actions.DirectionParam(MathF.Atan2(-move.X, -move.Z));
Inputs.Record(_dodge, BitConverter.GetBytes(param));
Actions.Start(hero, Dodge, at: NetTime.Now, param: param);
// server, from the input
Actions.Start(hero, Dodge, at: e.Time, param: e.Word(0));
```

Prefer `param` or `facing` for actions the player starts: `start` reads the rotation each side had when it called `Start`, which may differ by a frame. An action the server starts by itself (a knockback from a hit) reaches the owner a round trip later: its prediction is corrected once and blended on its screen. A start the server refuses (its game code does not start it) costs one correction back. Network settings: **Movement waits for inputs** (Project Settings → Network → Network time and input stream, on by default) makes the server move a player's character only after its game code has seen that player's inputs up to the movement's time, so an action started from an input is there for the right step; without it a start the server learns late enters at the next step (one correction). `play_status` shows each client's corrections and driven steps; `net_telemetry` the server's `drivenSteps` and `commandsHeld`.

## Aim: an action that turns towards its target

An action with **aim** (`"aim"`, the **Aim** section of the Action window) turns a chain of bones (usually the spine) by an angle given at the start: an attack in the air tilts down at an enemy below, a thrust turns up at a taller one. The angle travels with the start like `param`; every client turns the pose it shows (package me.animation: `AnimationAim`) and `Actions.Sweep` turns the volumes the chain carries the same way, so the server's hits follow what players see.

```json
"aim": {
  "chain": ["mixamorig:Spine", "mixamorig:Spine1", "mixamorig:Spine2"],
  "weights": [0.25, 0.35, 0.4],
  "pitch": [-0.6, 0.2],
  "yaw": [0, 0],
  "range": [0.1, 0.5],
  "blend": 0.08
}
```

| Field | Meaning |
|---|---|
| `chain` | up to 4 bones, parents first; each turns about its own joint, the bones below follow |
| `weights` | each bone's share of the rotation (default: equal shares) |
| `pitch`, `yaw` | limits of the start's angles (radians; pitch: up +, yaw: left +); the start's aim is clamped to them |
| `range`, `blend` | the phases it turns in, blending in from the beginning and out before the end over `blend` seconds |

The chain's joints are baked from the clip with the volumes (bake again after changing the chain). Start the action on the owner's client and on the server with the same aim, recorded with the input:

```csharp
// client: tilt down at the enemy's chest
var to = enemyChest - myChest;
uint aim = Actions.Aim(MathF.Atan2(to.Y, new Vector2(to.X, to.Z).Length()));
Inputs.Record(_attack, BitConverter.GetBytes(aim));
Actions.Start(hero, AirSlash, at: NetTime.Now, aim: aim);
// server, from the input (validate it: the action clamps it to its limits)
Actions.Start(hero, AirSlash, at: e.Time, aim: e.Word(0));
// server: the blade's capsules turned as every client shows them
int n = Actions.Sweep(run.Action, "blade", from, to, capsules, run.Aim);
```

## Volumes where the entity really was

`Actions.Sweep` places a volume by the baked root motion from the run's start (`run.Origin`, `run.Yaw`). That is where the entity is only while the clip moves it: an action whose drive leaves the height to the physics (an impulse up, gravity), the player's control during it, or an entity that walks while it runs, is elsewhere. `Actions.SweepAt` places each capsule where the entity really was at its phase:

- **server**: its history on the owner's axis (package me.netcode: what the player did with it, members of high-fidelity groups). The owner's commands for the newest phases may still be on their way: `knownTo` says how far it placed them; sweep from there again in a later tick.
- **client**: where this client showed the entity (its own: the predicted pose, others: interpolated), recorded frame by frame for entities with a run of the last second.
- An entity neither side keeps is placed by the baked root motion, as `Sweep`.

```csharp
// server, every tick: the blade from where it was swept to, as far as the owner's commands reached
Span<ActionCapsule> capsules = stackalloc ActionCapsule[64];
Span<long> phases = stackalloc long[64];
int n = Actions.SweepAt(hero, run, "blade", sweptTo - run.Start, now - run.Start, capsules, phases, out long known);
// test capsules[0..n) against each target where it was at run.Start + phases[i]
sweptTo = run.Start + known;
```

## API

| You want | Use |
|---|---|
| start / interrupt an action | [Actions.Start](api:Actions.Start), [Actions.Interrupt](api:Actions.Interrupt) |
| was the entity's action in a range of a tag at time T | [Actions.IsInWindow](api:Actions.IsInWindow) |
| the time a client shows an entity at (its own: now, others: behind) | [Actions.ViewTime](api:Actions.ViewTime) |
| the run of an action at time T (start, end, seed, parameter) | [Actions.RunAt](api:Actions.RunAt) |
| root motion between phases | [Actions.RootMotion](api:Actions.RootMotion) |
| whether an action moves the character controller; a direction in a start's param | [Actions.HasDrive](api:Actions.HasDrive), [Actions.DirectionParam](api:Actions.DirectionParam), [Actions.ParamDirection](api:Actions.ParamDirection) |
| the capsules of a volume between phases (for sweeps) | [Actions.Sweep](api:Actions.Sweep) |
| the same, placed where the entity really was at each phase | [Actions.SweepAt](api:Actions.SweepAt) |
| an action's events | `[Handler] void OnAction(in ActionEvent e)` ([ActionEvent](api:ActionEvent)) |

The server emits events marked server when the action's time passes them; clients emit every event on the time axis they show the entity on. The Instances window shows the entities with actions, starts, interruptions, events and the cost per tick.
