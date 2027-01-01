# Netcode

The multiplayer core of the engine. The **server is authoritative**: it runs the game logic and owns the state; clients send what the player wants to do and receive what they can see. Everything that travels between them goes through this package:

- **Replication** of components: fields marked [Sync](api:SyncAttribute) reach clients automatically, only for entities within the *view distance* of the player (interest management), as deltas against what the client already has, quantized ([Quantize](api:QuantizeAttribute)) and packed into a per-tick budget. What moved by less than one step of its quantization is not sent: a car at rest that trembles on its springs costs nothing, nor do the parts attached to it.
- **Messages (RPC)**: [ServerRpc](api:ServerRpcAttribute) from a client to the server, [ClientRpc](api:ClientRpcAttribute) from the server to clients, received by [Handler](api:HandlerAttribute) methods.
- **Prediction** of the player's own character: the client moves it at once, the server confirms or corrects (with smoothing).
- **Play mode**: the editor runs a server and several clients in one process over an in-memory network with simulated latency, jitter and packet loss (Play settings panel).

- **Several people on one screen**: each has a client, and so a connection, an account and a world, of their own ([LocalPlayers](api:LocalPlayers); [the manual](single-and-multiplayer.md#several-people-on-one-screen)). To the server they are players like any others.

The transport is separate: [UDP transport (ENet)](package:me.net.enet) in game builds, the in-memory one in the editor.

## Usage example

A chat in three files (the **Chat** sample below has it ready to import). Messages are partial records; the source generator writes their serialization:

```csharp
// Scripts/Shared/ChatMessages.cs
[ServerRpc] public partial record SayRequest(FixedString64 Text);       // client -> server
[ClientRpc] public partial record ChatLine(Player From, FixedString64 Text); // server -> clients
```

The server validates what a client sends (never trust a client) and broadcasts it:

```csharp
// Scripts/Server/ChatServerSystem.cs
public sealed class ChatServerSystem : ServerSystem
{
    [Handler]
    void OnSay(Player from, SayRequest msg)
    {
        string text = ((string)msg.Text).Trim();
        if (text.Length > 0) Net.Broadcast(new ChatLine(from, text));
    }
}
```

A client sends on a key press and logs what arrives:

```csharp
// Scripts/Client/ChatClientSystem.cs
public sealed class ChatClientSystem : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (Input.WasPressed(Key.T)) Net.Send(new SayRequest("hello"));
    }

    [Handler] void OnChatLine(ChatLine line) => Log.Info($"<{line.From}> {line.Text}");
}
```

State that everybody should see is a component, not a message:

```csharp
[Component]
public partial struct Health : IComponent
{
    [Sync(SyncMode.Reliable)] public int Current;  // every client that sees the entity gets it
    [Sync(SyncMode.OwnerOnly)] public int Gold;    // only the owning player's client
    public float RegenTimer;                       // server only
}
```

Change it on the server through `ref` ([World.Get](api:World.Get)); replication picks the change up by itself.

## Maps and instances

A **map** is one or more scenes plus how the server runs copies of it. Each map is a file in the project's `Assets` (`Assets/Maps/Dungeon_Crypt.map`; the map is called by the file's name), and **Project Settings → Maps** lists the project's maps and the default one, where players start. A running copy is a **map instance**, with its own world; the map's **policy** decides how many there are:

| Policy | Instances |
|---|---|
| Shared | one world for everybody |
| Channels | a new channel whenever the open ones are full (max players; 100 when 0) |
| PerParty | one per party |
| Personal | one per player |
| Manual | only the ones game code or the editor opens |

A map also has spawn points, whether its instances stay open when empty (persistent) or close after a while, and whether it streams (an open world split into cells). The game server takes `--map Name` to start players in another map, or `--scene Assets/Scenes/X.scene` to run one scene as a map. Projects from before maps run their startup scene as the map "Main" until the maps are saved in Project Settings.

**Open worlds.** A map with streaming on is split into square cells (Project Settings → Maps → Open world): its entities are kept per cell next to the map file (`Assets/Maps/<map>.cells/`), the editor edits all of them or a region (the cell map in the map's settings) and saves every cell back. The server loads every cell; a client loads the cells around its camera in the background: near ones with colliders, farther ones without, far ones as a baked HLOD (one merged, simplified mesh per cell: **Build HLODs**); the terrain covers the horizon. F3 in the game client (Play Settings → Streaming overlay in the editor) shows the loaded cells, their memory and loading times.

## Network time and the input stream

For fast interactions (a block, a dodge, a parry judged as the player saw it) the engine gives a shared time axis and inputs with exact times (design: `docs/design/realtime-interactions.md`):

- [NetTime.Now](api:NetTime.Now): network time in microseconds (`long`) since the map instance started. On the server it is the tick's time, on a client an estimate of the server's: the client synchronizes its clock (a few samples a second, the better half of a window is used, the clock catches up smoothly and never goes backwards). [NetTime.TickToTime](api:NetTime.TickToTime) and [TimeToTick](api:NetTime.TimeToTick) convert ticks.
- **The input stream**: input actions with **Network (input stream)** checked in the Input Actions window reach the server as events with the time the devices were read (every press, release and change of value), repeated in every packet until the server confirms them. The precision does not depend on the server's tick rate.
- On the server [Inputs.ThisTick](api:Inputs.ThisTick) gives a player's inputs that arrived in this tick, [Inputs.Range](api:Inputs.Range) the inputs of a span of time, and [Inputs.Watermark](api:Inputs.Watermark) the time up to which the server has all of a player's inputs. An action's channel: [Inputs.Channel](api:Inputs.Channel) (once, in `OnStart`).

```csharp
public sealed class BlockSystem : ServerSystem
{
    readonly List<Player> _players = new();
    int _block;
    public override void OnStart() => _block = Inputs.Channel(InputActions.Player.Block);
    public override void OnPlayerConnected(Player player) => _players.Add(player);
    public override void OnPlayerDisconnected(Player player) => _players.Remove(player);
    public override void OnTick(float dt)
    {
        foreach (var player in _players)
            foreach (var e in Inputs.ThisTick(player))
                if (e.Channel == _block && e.Pressed) Log.Info($"{player} blocked at {e.Time} (now {NetTime.Now})");
    }
}
```

The server keeps input times plausible (an input from the future, or held back longer than the player's measured lag plus a margin, is moved and marked [Clamped](api:InputEvent.Clamped)); events the client could not repeat any more are a gap ([AfterGap](api:InputEvent.AfterGap), counted by [Inputs.Lag](api:Inputs.Lag)). A game without network actions and without packages that need them sends nothing extra; **Project Settings → Network → Network time and input stream** turns them on from the start and sets the limits.

**Predicting your own components.** A component marked [Predicted](api:PredictedAttribute) on a player's entity is computed by both sides with the same code: [PredictedStep](api:PredictedStepAttribute) methods (`static void Step(in PredictStep step)` in Scripts/Shared) in fixed 60 Hz steps from the player's inputs of that step. The player's client computes a step at once (a press works in the same frame), the server computes the same step once it has all the inputs and sends its state back; a difference is a correction: the server's state, the following steps computed again, the jump of the position blended out. Events of a step ([PredictStep.Emit](api:PredictStep.Emit)) go out once; one the server did not confirm is rejected ([PredictionRejected](api:PredictionRejected)), and the effect tied to it with [Presentation.Predicted](api:Presentation.Predicted) (a sound, particles, a reaction's animation) goes back.

```csharp
[Component, Predicted] public partial struct Stamina { [Sync] public float Value; }

public static class StaminaRules
{
    [PredictedStep]
    static void Step(in PredictStep step)
    {
        ref var stamina = ref step.World.Get<Stamina>(step.Entity);
        stamina.Value = MathF.Min(100, stamina.Value + 5 * step.Dt);
    }
}
```

**Movement driven by actions.** The player's character moves in 60 Hz movement commands; each covers a window of network time (from the previous command's time to its own). Before a step, the client's prediction and the server ask the same question: what drives the character in this window? With [Actions](package:me.actions) the answer is the root motion of an action with a drive (a dash, a launch, a knockback), so the owner sees it at once and the server moves the same. The server's confirmation of a command carries what it decided there (which action's run it entered, in which direction), so an action the server learned of late costs at most one correction and its impulses fire exactly once. **Project Settings → Network → Network time and input stream → Movement waits for inputs** (on by default): the server moves a player's character by a command only once its game code has seen that player's inputs up to the command's time (at most the player's maximum input age; the commands then wait a tick, counted as `commandsHeld` in the telemetry), so an action started from an input is there for the right step and nothing is corrected.

**High-fidelity groups and the history.** An entity with the [NetFidelity](api:NetFidelity) component (players, enemies, projectiles simulated on the server) joins a group with the entities within its `Reach`: the server records their states into the history ([History.TryGetState](api:History.TryGetState), [History.Sweep](api:History.Sweep), [History.Overlap](api:History.Overlap) — the shape from [HistoryShape](api:HistoryShape)) and every client shows all members of a group with **one** delay: a small one when the player may interact with them soon (`Engaged`), a bigger one when it only watches (`Observing`; results then arrive before the contact shows). The server knows the delay a player saw a group with ([NetView.JudgeTime](api:NetView.JudgeTime)), so it can judge what the player saw at the moment it decided. A game without `NetFidelity` has no groups, no history and no extra messages.

**Elastic stop.** [Presentation.HitStop](api:Presentation.HitStop) stops entities on a client's screen for at least `minMs`, at most `maxMs` (with an interaction's number: until its result), then they catch up by playing faster. It fills the wait for a result at the source and for watchers.

```csharp
public sealed class Impacts : ClientSystem
{
    public void Show(EntityId attacker, EntityId target) => Presentation.HitStop(new[] { attacker, target }, 60, 150);
}
```

**Security and telemetry.** The server does not trust a client's times: it clamps them to the range its measured lag allows, cuts a reported view delay of a group down to what the player's lag allows, and detects a client clock that runs faster than the server's (two windows of 3 s in a row more than 3 % fast). A limit of events per channel: **Project Settings → Network → Input events per second**, or [Inputs.SetRate](api:Inputs.SetRate) for one channel. The game's own rules: a static method with [InputValidator](api:InputValidatorAttribute) gets every input before game code sees it; `false` refuses it (it is not in `Inputs.ThisTick`, `Inputs.Range`, nor in what an interaction's judge pressed). What the server measured: [NetTelemetry.Of](api:NetTelemetry.Of) (ping, loss, input lag, clamped, over the rate, refused, cut-down delays, clock rate, judged interactions) and [NetTelemetry.ExportJson](api:NetTelemetry.ExportJson) (every player and the instance's aggregates). The engine only measures: what to do with a suspect is the game's decision.

```csharp
public static class AimRules
{
    // an aim direction must be a unit vector
    [InputValidator("Player/Aim")]
    static bool Aim(Player player, in InputEvent e) => MathF.Abs(e.X * e.X + e.Y * e.Y - 1f) < 0.01f;
}

public sealed class Watchdog : ServerSystem
{
    public override void OnPlayerDisconnected(Player player)
    {
        var t = NetTelemetry.Of(player);
        if (t.FastClock || t.Rejected > 0) Log.Warn($"{player}: clock {t.ClockRate:F2}x, refused {t.Rejected}");
    }
}
```

In play mode, **Play settings → Simulated network** has presets (LAN, good, average, poor, bad) and latency, jitter, loss, duplicates, reordering and bandwidth, for everyone or **per client** (a 1v1v1 with three different pings).

## Settings

Project Settings → **Network**: UDP port, tick rate (20 Hz by default), view distance, maximum players, snapshot budget (bytes per client per tick: where each player starts; **Adapt the budget to each player** lets it grow while the connection takes more and shrink when packets queue up or get lost, between the two limits in KB/s), the interpolation delay of clients and sleeping cells (cell size, how long a cell stays awake after the last player left, how often far cells tick). **Crowds** (for players with a snapshot budget, so not the player of a local game): numbers (integers, quantized floats and positions) go as differences to the values the client confirmed when that is shorter; entities farther than the full rate distance (40 m) are sent less often, up to every 3rd tick at the view distance, and clients show them a little further back so they still move smoothly (the player's own entities, members of high-fidelity groups and entities with a `HistoryShape` always go every tick); and component types can have a priority: when the budget runs out, entities whose changed components have a higher priority go first. Details and measurements: the design note `docs/design/crowd-replication.md` in the engine's repository. Project Settings → **Prediction**: when and how smoothly a client corrects its predicted character.

| You want | Use |
|---|---|
| send to one player / everybody near an entity / everybody | [ServerNet.Send](api:ServerNet.Send), [SendNearby](api:ServerNet.SendNearby), [Broadcast](api:ServerNet.Broadcast) |
| which entity a player looks from (view distance center) | [ServerNet.SetViewer](api:ServerNet.SetViewer) |
| an entity sent to everybody regardless of distance | the [AlwaysRelevant](api:AlwaysRelevant) component |
| some component types first when bandwidth is short (projectiles before cosmetic state) | `[Component(NetPriority = 4)]` ([NetPriority](api:ComponentAttribute.NetPriority), 1: normal); Project Settings → Network → Crowds → **Component priorities** wins over it; a package in C++: `ComponentRegistry::setNetPriority` |
| hundreds or thousands of NPCs in view | the [CrowdMember](api:CrowdMember) component on each: see [Crowds](#crowds) |
| fewer bytes for a float field that changes every tick | `[Quantize(min, max, bits)]` on it: quantized numbers go as differences to what the client confirmed. The linter points at floats sent in full (rule ME110) |
| a different view distance for one entity (a landmark seen from afar, a pebble only up close) | the [Relevance](api:Relevance) component: its radius instead of the view distance (server only; a change counts from the next tick) |
| skip work where no player is (sleeping cells) | [Simulation.ShouldTick](api:Simulation.ShouldTick) / [Simulation.Lod](api:Simulation.Lod); catch up in a handler of the [CellWoke](api:CellWoke) event. NPC characters in sleeping cells stand still by themselves |
| a scene entity on the server only (spawner, start point) | the `ServerOnly` component (Entity → Server-only Marker) |
| a scene entity on clients only, each with its own copy (camera, decoration, effects) | the `ClientOnly` component (Entity → Camera adds it): the server does not create it, every client creates it with a local id before the game code starts |
| level geometry that never moves and has no game data (terrain, rocks, buildings, trees) | the [Static](api:Static) component (Inspector → **Mark Static**, Hierarchy → **Select Static candidates**; new terrains have it): never replicated, so it costs no bandwidth. The server and every client load it from the scene themselves; the server keeps only what it simulates with (colliders, terrain, water), clients keep everything, with local ids |
| move the player's character with prediction | [ClientNet.SetMoveIntent](api:ClientNet.SetMoveIntent) + a CharacterController ([Physics](package:me.physics)) |
| a smooth position of a remote entity between snapshots | [ClientNet.TryGetInterpolated](api:ClientNet.TryGetInterpolated) |

## Crowds

Add [CrowdMember](api:CrowdMember) to entities that are one of many: passers-by, a horde, a shoal. Farther from a player than Project Settings → Network → Crowds → **Simplify distance** (60 m, or the component's own `Distance`), that player gets them simplified:

- The client has only the components that make up their look: `Transform`, `Model`, `MaterialValues`, animation, lights and effects, and the ones you add under **Look of simplified entities**. Everything else (health, a name, a state) is not there until they come closer, so client code should ask with `World.Has` or a query and not expect it on everybody. The entity and its id stay the same.
- Their places come twice a second (**Simplified send interval**) rounded to 10 cm (**Simplified precision**), together with everybody's around them. Clients show them that much further back, so they walk smoothly.

```csharp
// an entity of a crowd (server)
World.Add<CrowdMember>(npc);
```

A thousand walking NPCs then cost a fraction of the bytes. Entities with a `HistoryShape` (hit by lag-compensated shots) or in a high-fidelity group, the player's own ones and everything in a local game always go in full. To see a crowd from farther than the view distance, give its members a [Relevance](api:Relevance) radius.

### Many entities at once

When thousands of entities come into a player's view in one moment (the player joins, or teleports into a city), they are spawned over several ticks: the closest first, a component's [NetPriority](api:ComponentAttribute.NetPriority) counting as if the entity was that much closer. The pace starts at 80 KB/s, grows within a few ticks up to 512 KB/s while the player's client confirms what it gets in time, and drops when it does not, so the rest of the game keeps moving on a slow connection too. Project Settings → Network → Crowds → **Spread spawns over ticks** has the numbers and turns it off.

- A few entities (4 KB, about 30) never wait.
- Entities linked to each other (an `Attachment`, several colliders of one body, a vehicle and its wheels) come together, and what is attached to the player's own character comes with it.
- The player's own entities, [AlwaysRelevant](api:AlwaysRelevant) ones, entities without a `Transform` and members of high-fidelity groups come at once.
- A message that names an entity can therefore arrive before the entity when it is one of thousands: client code should check it with [World.IsAlive](api:World.IsAlive). [SendNearby](api:ServerNet.SendNearby) reaches only players who already have the entity.
- The player of a local game (no snapshot budget) gets everything in one tick, as there is no connection to spare.

To try a slow connection, set **Bandwidth** under Play settings → Simulated network.

## No built-in ceilings

The settings start with values that fit most games and can be set to any number: players, friends in host co-op, tick rate, view distance, snapshot budget (0: no limit) and its limits per player, how rarely far entities are sent, message size. Two of them are about the world itself (Project Settings → Network):

- **World size:** positions are sent within ±16 km of the origin by default. A game with a bigger world sets a bigger one; each doubling costs one bit per axis (1000 km at 2 mm: 30 bits instead of 24). `Transform.Position` is exact at any distance, on the server, in physics and on the screen.
- **Position precision:** 2 mm by default.

What stays fixed, and why, is listed in the design note `docs/design/limits.md`.

## Security

The server protects itself from clients that flood or fuzz it (Project Settings → Network → **Security**):

- **RPCs:** at most 60 a second per player (120 at once); more are dropped.
- **Upload:** at most 256 KB a second per player; more is dropped.
- **Strikes:** a malformed message, an unknown message type or an unknown RPC is 5 points, a dropped RPC 1, a dropped message up to 2. Points fade at 1 a second; at 20 the player is removed with the Reject code `protocol` (`RejectCodes.Protocol` in [me.auth](package:me.auth)).
- **Connections:** at most 16 from one IP address; before the handshake a message may be at most 20 KB.
- **Messages:** at most 512 KB each (Biggest message from a player).

These numbers are defaults, and each can be set to anything; 0 switches a rate, the strikes and the connections per address off.

The player of a local game has no limits; friends who join it over the network (co-op with a host) do. Play mode in the editor is limited like a dedicated server, so a game that calls too many RPCs shows a warning in the log there first. Raise the limits for a game that really needs more (an RPC per frame from every player), or send such data in the input stream instead.

### Lag compensation for hitscan weapons

A player sees other entities a little in the past (the interpolation delay plus the way the snapshots took). Without help, a shot aimed perfectly on its screen misses on the server, where the target has already moved on. [History.Raycast](api:History.Raycast) asks what the shot hit **as the shooter saw the world**: every entity with a [HistoryShape](api:HistoryShape) (a capsule; entities with one are always recorded, about a second back) is rewound to the time the shooter's client showed it, and walls (the physics world as it is now) stop the shot.

```csharp
// client: the shot with the times it saw
Net.Send(new Fire { Origin = eye, Direction = aim, ShotTime = NetTime.Now, ViewTime = NetView.ViewTimeOf(target) });

// server
if (History.Raycast(from, msg.ShotTime, msg.ViewTime, msg.Origin, msg.Direction, 80f, out var hit, ignore: shooterEntity) && !hit.World)
    Damage(hit.Entity, 25);
```

The server does not take the client's word for it: the shot's time is clamped to the player's input age, and the rewind to what the player's measured lag allows and to **Max rewind** (Security, 250 ms by default). A player with a worse connection has to lead its targets beyond that. Members of high-fidelity groups are rewound by the delay the shooter's client reported for their group. Ignore the shooter's own entity (`ignore`), or its capsule stops the shot at the muzzle.

Connections over the network are **encrypted** (Security → Encrypt connections, on by default): a key exchange when a player connects, then every packet encrypted and signed, so nobody on the way can read chat or RPCs or slip packets into a game. How clients make sure they talk to your server (its key in `client.json`) is on the [UDP transport](package:me.net.enet) page. The in-memory network of play mode and local games is never encrypted. Design and what comes next: [network security](https://github.com/kaybenot/multi-engine/blob/main/docs/design/network-security.md).

## In C++: hooking into server and client worlds

A native package hears about every map instance (a server world) and client world created in its process by also deriving from `me::NetcodeHooks` (`onServerCreated` is for the server process as a whole) - that is how [Physics](package:me.physics) gives each world its simulation:

```cpp
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/replication/MapInstance.h"

class StatsPackage final : public me::Package, public me::NetcodeHooks {
    // a server runs any number of map instances (channels, dungeons): each has its own World
    void onInstanceCreated(me::MapInstance& instance) override { me::logInfo("{} up", instance.name()); }
    void onClientCreated(me::ClientHost& client) override { /* attach something to the client */ }
};
```

The package lists `"me.netcode"` in its `dependencies`, so it is loaded after it and the hooks are called in dependency order.

What drives a character's movement step comes from one provider per world (`me/netcode/MoveDrive.h`): `MapInstance::setMoveDriveProvider` and `ClientHost::setMoveDriveProvider` take a function of the step's window (`MoveDriveQuery`: entity, `[from, to)`, the state before the step, on the client what the server confirmed) and a small `DriveMemo` it passes from step to step; it fills the step's `MoveDrive` ([Physics](package:me.physics)). It must compute the same on both sides from what both have (me.actions: the timeline of actions). Players' steps are asked per command, NPCs' per tick.
