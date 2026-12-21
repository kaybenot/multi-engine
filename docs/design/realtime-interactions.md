# Fast interactions over the network: network time, inputs, timed actions, history, resolution, projectiles

Design note for extending `me.netcode` and three new packages (`me.actions`, `me.interactions`,
`me.projectiles`) that make fast, precise network combat possible without a game project changing the engine.
The engine contains no combat mechanics: it provides network time, an input stream, timed actions (data with windows
and events), state history, high-fidelity groups with view delay tiers, deferred resolution of
interactions with judging policies, projectiles and presentation helpers. The game rules (what is a hit, what is a block, how much
damage) are written by the project in C#.

Each stage is a separate commit ("Network interactions, stage N: …"). Status: [Progress](#12-progress). Measurements:
[realtime-interactions-benchmark.md](realtime-interactions-benchmark.md).

---

## 1. Starting state (checked in the code)

| Area | What exists | Where |
|---|---|---|
| Ticks and server time | `MapInstance::tick()` every `1/tickRate` (default 20 Hz, a local game 60 Hz). The state after the tick with `currentTick() == T` goes out with number `T+1`, so the state numbered `N` describes the moment `N/tickRate`. `LocalServer::update` calls `ServerHost::tick()` from an accumulator (the tick `T→T+1` runs at the moment `(T+1)/tickRate` of the process clock). An empty instance ticks every Nth tick (`emptyTickInterval`), so its tick counter is not a wall clock. Pause stops ticks. | `MapInstance.cpp:90`, `LocalServer.cpp:106` |
| Client clock | **No clock synchronization.** `serverTickEstimate_` grows with `dt` and is pulled up to the newest heard tick; `renderTick() = estimate − interpolationDelay·tickRate`. The estimate is therefore "server time − one-way delay", not server time. RTT is measured only by movement prediction (command → acknowledgement) and the transport (`TransportStats`). | `ClientHost.cpp:390` |
| Inputs on the server | The only input the engine sends by itself is character movement: `MoveCommand {sequence, x, z, buttons}` at 60 Hz (`kCommandRate`), each command repeated in several packets (`kMaxCommandsPerMessage = 8`). No timestamps. The server processes commands at its own pace (at most as many per tick as follows from time, plus a margin). Other inputs the game sends with its own RPCs. Input actions (`Input.json`: maps, actions, bindings) are computed by the client's C# (`InputActions.cs`) from `InputState`. | `Protocol.h`, `ClientPrediction.cpp`, `MapInstance.cpp:265` |
| Prediction | Only your own character with a `CharacterController`: commands simulated at once with the same physics as the server, `CharacterAck` from the server → a comparison with the step, a return to the server state and a replay of unacknowledged commands, a visual offset decaying exponentially (`correctionSmoothing`), large differences snap (`snapDistance`). No general mechanism for components and C# systems. | `ClientPrediction.cpp` |
| Interpolation | A history of `Transform` samples per entity (`std::deque`), `sampleTransform` interpolates at `renderTick()`. One delay for all entities. | `ClientHost.cpp:720–900` |
| Replication | Component shadows per player, change masks, `Reliable` fields as `ReliableUpdate` (reliable, ordered), `Unreliable` in snapshots with a byte budget. AOI: `InterestGrid` + hysteresis. RPC: an opaque payload, a per-player queue sent after replication (so an entity's spawn is always before an RPC from the same tick). | `MapInstance.cpp` |
| Protocol extensions | None: each new message is a new `Msg` in `Protocol.h` (the protocol version in `Hello`, an incompatible version = `Reject`). Packages extend networking only through components, RPCs and `NetcodeHooks`. | `Protocol.h` |
| Simulated network | `LoopbackNetwork`: latency, jitter, loss, **shared by all connections**. No duplication and no separate reordering (reordering comes only from jitter). | `LoopbackTransport.h` |
| Play mode | `PlaySession`: server + N clients in one process (`clientCount`, `addClient`), shared `NetConditions`, the "Play settings" window sets the client count and the network. Any N, so 3 clients (1v1v1) already work. | `PlaySession.h` |
| me.animation | `AnimationPlayer.startTick/startTime` and `Animator.startTick` (written by the server), the client computes the phase from `renderTick()`; a late joiner has the right phase at once. Clip events with a server flag; `ClipVelocity`, layers, the mask of driven fields (`setDrivenFields`): the "animation editing" task is complete (stages 0–8). A clip has no baked bone trajectories. | `AnimationComponents.h`, `docs/design/animation-editing.md` |
| Threads | Instances tick in parallel in a pool (`instanceThreads`), an instance on one thread at a time, the result does not depend on the thread count (the maps stage 11 test: 1 and 4 threads → the same bytes at the clients). | `ServerHost.h`, `maps-and-streaming.md` |
| Package C# | A package has its own assembly (`Managed/*.csproj`), calls its library through `[DllImport("me.<package>")]` with `CurrentWorld.NativeHost` (`MapInstance*` / `ClientHost*`). A package's C# systems (`ServerSystem` / `ClientSystem`) are created like game systems. Constants from project settings are generated by `ProjectNamesGenerator` (`PhysicsLayers`, `NavAreas`, `InputActions`). | `Animation.cs`, `Engine.Generators` |

## 2. Decisions and plan changes

1. **Network time: `int64` microseconds since the instance started (`NetTime`).** `TickToTime(T) = T·10⁶ / tickRate`
   (integer division, the same on both sides), `TimeToTick(t) = ⌊t·tickRate / 10⁶⌋`. Instance time is the time of
   its ticks, not a wall clock: pause stops it, the time scale (`Simulation.TimeScale`) does not change it (players'
   inputs come in real time, like movement commands). The server's "now" at the time a message is received and during the
   tick `T→T+1` is `TickToTime(T+1)`: exactly the moment of the process clock at which the tick runs (see
   `LocalServer`), and the same number the state will go out to clients with. The mapping is thus consistent with `renderTick()`.
   After a map change (a new epoch) the client synchronizes the clock anew (another instance = another clock).
2. **Clock synchronization is new** (there was none): the client sends `TimeRequest(t0)` (unreliably, 20 times per second
   until it has 32 samples, then 4 times), the server replies `TimeResponse(t0, ts)` on receipt (ts = the "now"
   of the player's instance), in the same tick. The client averages the offsets of the **better half** of a 32-sample window (by RTT);
   the visible clock catches up with the target by changing its rate (at most ±5%) and never goes back (the only jump: the first sample).
   A change against the first version (one sample with the smallest RTT): with ±15 ms jitter in each direction such a
   sample can be asymmetric (an error of up to 15 ms); the average of the dozen or so best has an error of ~2–3 ms. The client reads the network once
   per frame, so `t3` is late by half a frame on average: it subtracts that (without this correction a constant error of −6.6 ms).
3. **The existing interpolation stays unchanged** for entities outside groups (the `renderTick()` axis, based on received
   ticks). Entities in high-fidelity groups are shown by the client on the axis `view_time = NetTime.Now − D`, where `Now` is
   the synchronized server time. `D` has to cover the one-way delay + the send interval + jitter, so for
   groups it is computed from measurements (§4.6), not from `interpolationDelay`.
4. **Inputs: a separate stream next to movement commands.** `MoveCommand` stays (movement prediction works and is
   tested), it only gets a timestamp (the client's `NetTime` at the moment the command was created): the server records it
   in the history as the "owner time" of the character's state. The input stream carries events of input actions marked
   in `Input.json` with the flag `"network": true` (no new way of defining inputs; the Input Actions window gets a
   checkbox) and engine events (a change of a group's view offset). An event's timestamp is `NetTime.Now`
   at the moment the client's frame read the devices. Precision = the client's frame time (60–240 Hz), independent of the
   server tick rate. More precise timestamps from SDL events: "Open issues".
5. **The view offset is an event in the input stream, not a sample in a packet.** The client quantizes a group's `D` to 1 ms
   and sends an event (an engine channel) only on a change. Thanks to that `D(t)` is a step function known on both
   sides **identically** (the same event, the same redundancy and watermark as inputs), and the time at which
   the judge saw the contact is computed the same way by the server and by the client predicting the result.
6. **Protocol extensions for packages** (`Msg::Extension`, both directions): `[extension id][length][bytes]`.
   A package registers a handler in `MapInstance` / `ClientHost` (`NetcodeHooks`); unknown ids are skipped (the record has
   a length). Order: reliable extensions go in the same queue as RPCs, i.e. after the spawns from this tick.
   Protocol: version 6.
7. **Actions replicated as a reliable change of the `ActionState` component** (asset, start time, seed, parameters,
   sequence number, interruption time), not as a separate event stream. A change of a `Reliable` field is already
   an event: it goes out only on a change, reliably and in connection order; spawn and entering the AOI give
   a late joiner the current action for free (late join). Nothing goes out every tick. The full event axis (start,
   interruption, end) is in the server history (debugger, resolution).
8. **An action's start is backdated to the input time.** The predicted start at the owner has time = the timestamp of the input that
   triggered it. Game code on the server, reading that input, calls `Actions.Start(e, a, at: input.Time)`; the server
   clamps the time to `[now − limit, now]`. When the times agree, the prediction is confirmed without a correction;
   clamping or a refusal = a correction (entering at the right phase, §9).
9. **The history has two axes for player-controlled entities**: the server axis (what others see) and the owner axis
   (what the owner saw locally: the state after the last command with a timestamp ≤ t). `History.TryGetState(e, t,
   axis)`. The judge sees their own entity in the present (prediction), and others' with the delay `D`.
10. **Judging time and the compensation limit.** A contact has the time `c` on the server axis (the source's action axis). The judge `J`
    saw it at the moment `j`, the first for which `j − D_J(j) ≥ c` (usually `j = c + D_J`). The resolution happens
    when `J`'s input watermark ≥ `j`, or when server time passes `j + limit` (the interaction type's limit, default
    200 ms): then without the missing inputs. So the limit bounds how late the judge's inputs may be after what they saw,
    not the whole rewind (that is bounded separately by the range of `D` allowed for the tier, §4.6). A change against the task,
    which counted the limit from the contact: at 150 ms ping `D ≈ 110 ms` + a one-way 75 ms would give ~190 ms, i.e.
    constantly brushing against 200 ms; a limit counted this way covers latency and packet loss, not `D` itself.
11. **C# resolvers are called by the package's C# system, not by a callback from C++.** A native queue
    collects requests and decides which are ready; the `InteractionResolveSystem` system (C#, the package's `ServerSystem`, at
    the end of the order) takes the ready contexts, calls `[InteractionResolver]` and returns the results; native code sorts them
    deterministically, applies and broadcasts them. C++ resolvers (tests, packages) go the same way. The resolver
    registry is built once at startup (no lookup by name in the tick).
12. **Rate in groups: the tick of the whole instance.** The game's C# systems run once per tick and cannot be run
    partially for selected entities, so "substeps for groups only" would need a second simulation model. A project
    with fast combat sets the instance tick rate (Network > Tick rate, e.g. 60 Hz); window precision does not depend on
    the tick rate anyway (actions and projectiles are functions of time, inputs have timestamps). Groups give something else: priority
    in the snapshot budget (group members and warm-ups always first), history and view tiers. Both
    cost variants are measured (20 Hz vs 60 Hz, the same scenario) in the measurements document.
13. **The server computes groups only for entities with the `NetFidelity` component** (interaction reach; a marker, no mechanics).
    An entity without it never joins a group and has no history or cost. A game without `NetFidelity` pays nothing:
    the group system does not tick, nothing goes over the network.
14. **Shapes in the history are simple** (a capsule from the `HistoryShape` component: radius, height, offset). Since the
    network security work (stage 3 of `network-security.md`), an entity with a `HistoryShape` is always recorded, in a group
    or not, for hitscan lag compensation (`History.Raycast`).
    Queries in the past are computed with capsule/sphere/segment math, without physics. Bone hitboxes at runtime: out of
    scope (baked action volumes replace them).
15. **A projectile's course change at the client: a time delay instead of a jump.** A deflected projectile moves to the new
    owner's axis (at the deflecting player: "now"), so the position on the new path at the moment of showing is far ahead of
    the contact point (7.8 m at 150 ms). Instead of moving it spatially, the client shows it with a delay
    relative to the new axis and catches up at 1.25× speed (at most 400 ms); until the result the projectile waits at the contact point.
16. **C# input validators run once per tick, at the start of the instance tick**, before server prediction, game
    systems and judges (§9.4), instead of a callback from the receive thread: game code does not have to be multithreaded, and
    everything that reads inputs does so later in the same tick anyway.
17. **The Interaction Sandbox sample has no network simulator panel of its own.** Game C# has no access to the simulated
    network of play mode (it is an editor tool), so the sample uses the Play settings → Simulated network panel
    (per client), the MCP tool `net_simulate` and the Interaction Debugger window (§9.6).

## 3. The time model

```
server time   ──────────────c──────────────────────────────▶   (contact c: the source's action axis)
                            │
source A (D_A)   sees B with delay D_A; its own action in the present (start = the time of its input)
                            │
target B (D_B)   ───────────┼──────── j = c + D_B ────────▶   B sees A's blow on screen at the moment j (of its clock)
                            │              │ B's input (block) in [j − window, j]
                            │              └──▶ reaches the server after owd_B; watermark_B ≥ j  ⇒ resolution
                            │                                         (at the latest j + limit)
watcher S (D_S)  ───────────┼─────────────────────────── c + D_S ─▶  S shows the contact; the result arrives
                                                                       at the moment ≈ j + owd_B + owd_S
                                                                       (Observing: D_S ≥ D_B + owd_B + owd_S)
```

* `NetTime.Now` on the client = the estimated server time (`§2.2`). Your own entity: the present (prediction).
* Entities in group `g`: `view_time = Now − D(g)`. `D` is one for the whole group at a given client.
* Entities outside groups: the `renderTick()` axis as before.
* A player's input has the timestamp `Now` from the moment the devices were read; for judging its view time is `t − D(g)`.
* `Engaged`: `D = owd + send interval + k·jitter` (the minimum for smooth interpolation). `Observing`:
  `D_Engaged + margin` (default 100 ms), so that the interaction's result arrives before the contact on screen.

## 4. Packages, formats, systems

### 4.1 The package split

| Package | Contents | Dependencies |
|---|---|---|
| `me.netcode` (extension, 0.5) | `NetTime`, clock synchronization, the input stream with a watermark, state history, groups and view tiers, protocol extensions, a per-client network simulator (latency, jitter, loss, duplication, reordering) | — |
| `me.actions` (new) | the `.action` asset, compiling and baking from a clip, evaluation, `ActionState`, predicted start, integration with animation, an editor window, MCP `action_asset` | `me.netcode`, optionally `me.animation` |
| `me.interactions` (new) | types and policies, the deferred queue, the judging context, resolvers, result prediction, predicted effects, the pending result, the elastic hold, telemetry, the resolution log, the debugger | `me.netcode`, optionally `me.actions` |
| `me.projectiles` (new) | ballistic projectiles (a segmented path), projectiles simulated on the server, predicted firing | `me.netcode`, `me.interactions`, optionally `me.physics` |

Contexts of all of them: server, client, editor.

### 4.2 Protocol (version 8)

| Message | Direction, channel | Contents |
|---|---|---|
| `TimeRequest = 9` | c→s, unreliable | `t0` (µs of the client clock) |
| `InputStream = 10` | c→s, unreliable | `coveredUntil` (NetTime), `firstSeq`, events from the oldest unacknowledged: `Δt`, channel, payload (≤ 16 B) |
| `ExtensionToServer = 11` | c→s | `[package id][len][bytes]` |
| `TimeResponse = 29` | s→c, unreliable | `t0`, server time |
| `InputAck = 30` | s→c, unreliable | the highest contiguous event number |
| `PredictionAck = 31` | s→c | the state of predicted components after the step, confirmed / rejected events |
| `Groups = 32` | s→c, reliable | groups seen by the player: id, tier, members |
| `Extension = 33` | s→c | `[package id][len][bytes]` (me.actions, me.interactions, me.projectiles) |
| `Input` (movement) | c→s | as before + the command's timestamp |
| `CharacterAck` | s→c, unreliable | the character's state after the command + (since version 8) the command's time, the drive memo (`run`, `yaw`) and `final` (game code has seen all inputs up to the command's time) |

### 4.3 Formats

* `.action` (JSON, readable, asset type `Action`): `length`, `clip` (asset + name), `priority`, `tracks` (tag →
  windows), `events` (time, name, `server`, parameters), `rootMotion` (baked from a clip or manual), `volumes`
  (a bone / socket trajectory as capsules over time), cancel and input buffering tags. Compiled to
  `Library/Imported/<id>.action` (binary: times in µs, sorted windows, tags as indices).
* `ProjectSettings/Actions.json`: `tags` (names → `ActionTags.*`).
* `ProjectSettings/Interactions.json`: `types` (name, policy, limit, priority → `InteractionTypes.*`),
  groups (`radius`, `approach`, hysteresis, `sendRate`), tiers (`observingExtraMs`, `maxRate`, `D` ranges),
  `projectileTypes` (→ `ProjectileTypes.*`).

### 4.4 Order in a server tick (instance)

1. receive (ServerHost): movement commands, the input stream (buffer, watermark), `TimeRequest` → `TimeResponse`;
2. characters (commands; with `commandsWaitForInputs` a command at the moment of a fresh input or beyond the watermark waits a tick;
   before the step the `MoveDrive` provider says what drives the character in the command's window; owner axis history), C# game code (reads `Inputs`, starts actions, reports interactions),
   package systems: actions (start/end, action events), projectiles (paths, collisions, requests), interactions
   (C# `InteractionResolveSystem` at the end of the game queue: ready → resolvers → results), groups (every N ticks),
   history (recording the state after the tick);
3. physics, `++tick`, replication (groups first in the budget), extensions and `Groups`.

### 4.5 Threads and determinism

Everything is per instance (state in objects attached to the `MapInstance`), so instances still tick in parallel.
The result must not depend on the thread count: no global state, results sorted by (time on the judge's axis,
type priority, source id, target id, request number). The client and server compute the same on integers:
action phases, windows, `D(t)` as a step function, projectile paths as functions of time (`p(t) = p0 + v·t + ½g·t²`
with drag in closed form, in `double`, the same code).

Checked by the `testThreadCountDeterminism` test: 4 players, each in their own instance (Personal), in each an AI with blows
(`TargetView`, players press block at moments from their own seed) and an archer; the same run on 1 and on 4 threads
gives identical 230 resolutions (result, judge moment, complete inputs), projectile paths and history states to the bit.

### 4.6 Groups and view tiers

* Candidates: entities with `NetFidelity { reach }`. A pair is in reach when `|a−b| ≤ reach_a + reach_b + margin`;
  it leaves at `× hysteresis`. Plus `NetGroups.Hint(a, b, seconds)` and active interaction requests.
* Connected components (union-find on a spatial grid) → groups. Merging: the oldest id stays. Splitting: the id
  stays with the part with the oldest member, the others get new ones.
* Tier for a client: `Engaged` when its entity (the viewer) is in the group or within `approach` of a member;
  `Observing` for the other groups the client sees.
* Allowed `D` (clamping the report): `Engaged ∈ [0, owd_server + interval + 4·jitter + 50 ms]`,
  `Observing ∈ [0, max_Engaged + observingExtra + 50 ms]`; `owd_server` from the RTT measured by the server.
* Tier change: the group's playback rate at the client changes smoothly (speeding up to `maxRate`, default
  1.25×; slowing down only without an active window in the group), without axis jumps.

## 5. Security (rules)

* The client sends only inputs, movement commands and view offsets. The server computes results.
* An input timestamp is clamped to `[now − (rtt + jitter + limit), now + tolerance]`; the view offset to the tier's
  range. An input from the future beyond the tolerance is rejected (a metric).
* A clock that is too fast: the sum of the client's event time grows faster than server time (a 5 s window, 5% tolerance) →
  a security event and rejecting the excess.
* Holes in the stream (events older than the redundancy window): resolution without them, a metric, an event.
* Game hooks: `[InputValidator]`, per-channel rate limits.

## 6. API (a C# sketch)

```csharp
long now = NetTime.Now;
long vt = NetView.ViewTimeOf(player, group, now);
Actions.Start(e, attack, new ActionParams { Seed = s });
bool inWin = Actions.IsInWindow(e, ActionTags.WindowA, time);
if (History.TryGetState(e, time, HistoryAxis.Server, out var st)) { }
Interactions.Request(source, target, InteractionTypes.Hit, contactTime, payload);
[InteractionResolver(InteractionTypes.Hit)] static InteractionResult Resolve(in InteractionContext ctx) { ... }
var p = Projectiles.SpawnBallistic(new BallisticSpec { ... });
Presentation.HitStop(entities, minMs, maxMs, untilResolved: interactionId);
```

## 7. Stages

| Stage | Scope |
|---|---|
| 0 | investigation, this document, the scenario test environment, a benchmark skeleton |
| 1 | network time, clock synchronization, the input stream, watermark, holes, clamping, a per-client network simulator |
| 2 | own-entity prediction (`[Predicted]`), the event buffer, smoothing, predicted effects |
| 3 | `me.actions` |
| 4 | groups, history, view tiers |
| 5 | `me.interactions` (resolution) |
| 6 | `me.projectiles` |
| 7 | presentation, debugger, tools |
| 8 | security and telemetry |
| 9 | documentation and samples |

## 8. The scenario test environment

`tests/realtime/Scenario.h`: server + N clients in one process (`PlaySession` with a C++ game module), an in-memory network
with **per-client** conditions (ping, jitter, loss, duplication, reordering), a test-driven clock
(frames with a fixed or random `dt`, the client clock's offset and rate), an input script (`press(client, channel, t)`),
assertions on results. No window and no .NET (C++ resolvers). The tests of stages 1–8 (`realtime_tests`) and
the benchmark (`realtime_bench`, Release) are built on it.

## 9. Open issues

1. **Input timestamps with frame precision.** An input's time is the moment the client's frame read the devices
   (60–240 Hz). More precise would be SDL event timestamps (`SDL_Event::timestamp`) converted to network time:
   this needs carrying the timestamp from the window to `InputState` (a time per key / button event) and to input actions
   in C#. Proposal: `InputState` gets a queue of (code, time) of recent changes; `Input.Update` takes the change time
   instead of the frame time.
2. **Prediction steps are a fixed 60 Hz.** A game with another rate of predicted logic needs a project
   setting (Prediction > Step rate) passed to the client in `Welcome`, because both sides must compute the same steps.
3. **The Observing delay does not depend on the group's judges.** An Observing watcher gets the result before the contact is shown in about
   60% of cases (the rest during the elastic hold, 98.9% ≤ 250 ms). Near-100% certainty would come from the group's D at the
   watcher ≥ the server's longest wait for the judges of that group (their input delay + the compensation limit). Proposal:
   the server adds to the group list (`Groups`) for Observing watchers the longest measured input delay of the player members;
   the client takes `max(current D, that + margin)` with a limit from the settings.
4. **C# validators run after receipt, once per tick.** `[InputValidator]` sees this tick's inputs before game code,
   server prediction steps and judges (all of which read inputs later in the tick), but not before packages' native code
   reading engine channels (`0xFF00+`: view delay reports are checked separately, with a limit from the lag).
   Game channels share a rate bucket with channels 64 apart (a fixed array, no allocation): a game with more than 64
   network channels that wants separate limits would need a larger array.
5. **A fast clock is only reported.** Its inputs are clamped to `now + inputFutureMs` anyway, so it gives no
   advantage; what to do with the player (a warning, a kick) is up to the game with `NetTelemetry`.
6. **A network simulator panel in the game.** The Interaction Sandbox sample uses the editor's panel (Play settings →
   Simulated network) and `net_simulate`. A panel in the game itself would need a C# API for play mode network conditions (e.g.
   `PlaySession.SetNetwork(client, conditions)` available only in the editor, through `EditorNative`).
7. **The Instances window shows group counts, not their list.** The list of groups with members and D at each client is in
   the scene overlay and in `net_simulate`; a separate "Groups" window can be added when needed.

## 10. Out of scope

* Full rollback of a small deterministic simulation for 1v1 duels (a "duel bubble").
* Bone hitboxes computed at runtime.
* Automatic bot detection from telemetry (the engine provides the data).
* Migrating groups between instances or servers.

## 11. How it is done

### Stage 1: time and inputs

* `me/netcode/NetTime.h`: `NetTime` (µs, `int64`), `tickToTime` / `timeToTick` (integer division), `ClockSync`
  (a 32-sample window, the average of the better half, a rate change of ±5%, never backwards, a jump only at the first sample and at
  an error > 250 ms forward; after a server pause the window is cleared).
* `MapInstance::netNow() = tickToTime(currentTick() + 1)`; `TimeRequest` → `TimeResponse` in the player's unreliable queue
  (it goes out at the end of the same tick).
* `me/netcode/InputStream.h`: `ClientInputStream` (a ring of 256 events of 32 B, a packet = `covered` + the newest
  unacknowledged, at most 32; times as differences from `covered`, varint) and `InputBuffer` (a ring of 1024 by number,
  `next` = everything before it is present, watermark = the `covered` of a packet all of whose events are present; a hole when a packet
  starts beyond `next`; time clamping to `[now − maxAge, now + future]`; increasing times). `InputAck` once per tick
  in which a packet arrived.
* Limits: `maxAge = clamp(lag + 4·jitter + 50 ms, 100 ms, maxInputAgeMs)`, where `lag` = the smoothed `now − covered`
  from the player's packets (the server measures it itself, without trusting the client); `future = inputFutureMs` (30 ms).
* The client sends the stream every frame (at most `inputSendRate`, 120/s) when the clock is synchronized. Enabling:
  `ClientHost::enableRealtime()` (packages, `NetTime.Now` in C#, `Inputs.Record`, a project setting, a predicted
  component). A game without it sends nothing new.
* C#: `NetTime` (`Now`, `TickToTime`, `TimeToTick`, `Synced`, `RoundTripMs`, `JitterMs`), `Inputs` (`Channel`,
  `ThisTick`, `Range`, `Watermark`, `Lag`, `Record`), `InputEvent`; input actions with `"network": true` in `Input.json`
  (a checkbox in the Input Actions window) are sent by themselves from `Input.Update` (press, release, value change).
  Channel = the number of the network action in settings order (the same maps and actions that `InputSettingsReader` reads).
* Network simulator: per-connection conditions (`LoopbackNetwork::setLinkConditions`), duplication, reordering;
  `PlaySession::setClientNetworkConditions` / `setClientClockRate`; the Play settings window: presets and a "Per client" section
  with each client's RTT and clock jitter.

### Stage 2: own-entity prediction

* A component marked `[Predicted]` (C#) / `ComponentRegistry::setPredicted` (C++, `ComponentDesc::predicted`) on
  an entity owned by a player: it is computed by `[PredictedStep] static void Step(in PredictStep step)` methods
  (shared code, Scripts/Shared) in **fixed 60 Hz steps** on the network time axis. Step `k` = the time
  `[k·h, (k+1)·h)` and the player's inputs from that interval: the same on both sides.
* Server (`MapInstance::predictionSteps`): step `k` when the player's input watermark ≥ the end of the step (or waiting
  would exceed `maxInputAgeMs`), never before its own time; at most 16 steps per tick. After the step the state (Transform,
  if the entity has no `CharacterController`, and the predicted components) goes to the owner in a `PredictionAck`
  (unreliably, full values, once per tick). The owner does not get these components in snapshots (it changes them itself);
  other players get them through ordinary replication.
* Client (`ClientHost::predictionSteps`): after an acknowledgement it compares the server state with the copy after that step (a ring of
  128 steps); a difference → the server state and recomputing the steps after it (replay). Then the steps whose time has passed
  (final), and **the current step with the inputs so far** (temporary: shown at once, undone and computed
  again in the next frame). So a press works in the same frame, not only after the step ends.
* Smoothing: a position jump on a correction (comparing the same moment before and after the correction, not the movement between
  frames) is a presentation offset decaying with `correctionSmoothing`; `sampleTransform` adds it. Larger than
  `snapDistance` = a teleport without smoothing.
* Events from steps: `PredictStep.Emit`: the server always, the client once per key (entity, step, type, number); an event
  that the final recomputation of the step (or a replay after a correction) did not emit is **rejected**
  (`PredictionRejected`; `Presentation.Predicted(key, onRejected, onConfirmed)` undoes the attached effect: VFX, sound,
  a reaction animation); events of steps confirmed by the server are confirmed. Key tracking is in C++
  (`ClientHost::predictionEvent`, `takePredictionEffects`), C# only reads them.
* Fixes to the existing movement prediction (`CharacterController`), found by a test at 150 ms ping with jitter: (1)
  the server rejected movement commands from a packet that arrived after a newer one (reordering), so it skipped a step;
  now commands are inserted in number order, and a missing one at the front waits while the queue has fewer than 6;
  (2) the server sent `CharacterAck` also in a tick without a processed command (the state was no longer "after command N");
  now only after a command. Result: at 150 ms ping, ±15 ms jitter and 2% loss, 0 corrections (previously 31 in 3 s).

### Stage 3: timed actions (me.actions)

* `ActionAsset.h`: `ActionDef` (length, clip, priority, tag tracks with sorted, merged windows in µs,
  events, root motion, volumes as segment samples in entity space at the start). Evaluation is pure functions
  of the phase (`inWindow`: the start inclusive, the end exclusive, `nextWindow`, `rootMotionAt/Delta`, `sweep`,
  `eventsBetween`); interpolation computes the fraction from integers with one division. A JSON source file (seconds) and
  a compiled binary `MEAC` (version 1, tag names, indices resolved on load against the project settings).
* `ActionState` (a component, all fields `Reliable`): action, start, end, origin, yaw, seed, parameter, start
  number, interruption reason. This is the start / interruption "event": it goes out once, reliably, in order; spawn
  gives a late joiner the current run. Test: start = 141 B, 0 B during 1 s of the action.
* `ActionTimeline`: the last 8 runs per entity (start, end, definition), `at(e, t)`: the run active at
  moment `t` (a newer one cuts an older one). `isInWindow` queries do not touch the library (the record holds a pointer to the
  definition).
* Server (`ActionsServerSystem`): `start` backdates the time to the input (at most `maxBackdateMs`, default 250 ms),
  `interrupt`, server events emitted when instance time passes them (a backdated start: those already
  passed at once), the action's clip through `AnimationPlayer` with `kAnimationExplicitStart` (a new me.animation flag: the server does not
  overwrite `startTick/startTime`; clip time = the time since the action's start × speed, also for a late start).
* Client (`ActionsClientSystem`): a predicted start at the owner (`predictStart`, at once on the timeline and in the clip),
  confirmation when the server has the same action with the same start, a correction on a different start (clamped), a rejection
  after `1.5·RTT + 150 ms` without a server-side start (the run is removed from the timeline). Events on the axis
  on which the client shows the entity (`ClientHost::viewTime`: own entities now, others at the interpolation time, in stage 4
  groups); a start that arrived late replays the events from the last 150 ms and skips older ones.
* A change in me.animation: a clip with `kAnimationExplicitStart` plays at `viewTime(e)` instead of `renderTick()` (own entity:
  now). Other clips unchanged.
* Editor: the `Action` asset type (core), an importer (compiling + baking root motion from the clip's `rootVelocity` and
  volumes from bone trajectories 60 times per second, again after a clip import), the Action window (a timeline of tags and
  events, properties, volumes, a side preview, posing the entity selected in the scene through `PoseOverrides`, a scene
  overlay: volumes and the root motion path; undo through `SnapshotUndo`), Project Settings → Actions (tags,
  maximum backdate), the `.action` file Inspector, the MCP tool `action_asset`. A game build copies the compiled
  actions. The C# generator `ActionTags.*` from `ProjectSettings/Actions.json`.
* C#: `MultiEngine.Actions` (`Actions.Start/Interrupt/RunAt/IsInWindow/ViewTime/Length/NextWindow/RootMotion/Sweep`,
  `ActionState`, `ActionEvent`, `ActionRun`).

### Stage 4: groups, history, view tiers

* `NetFidelity { reach }` and `HistoryShape { radius, height, offset }` (me.netcode, `None` fields: server only, no schema
  change). Groups (`NetGroups`, every tick, only when an entity with `NetFidelity` exists): candidates in a dense array, a ground
  grid with a cell the size of the longest pair distance, union-find (root = the smaller index: deterministic), a pair together at
  `d ≤ reachA + reachB + margin`, and once together up to `× hysteresis` (1.25); hints (`hint`, with an expiry time; game:
  targeting, me.interactions: a pending interaction). Stable ids: a component gets the oldest (smallest) id of
  its members' previous groups; on a split the id stays with the part with the member longest in the group. Working
  buffers are fields (no allocations in the tick after warm-up).
* History (`StateHistory`): a ring per entity (capacity = tick rate × `historySeconds` + 2), dense samples
  `{server time, owner time, position, rotation, flags}`, timeline events (16 per entity), shapes.
  `tryGet`: a binary search and interpolation (position linearly, rotation nlerp) on the server or owner axis
  (the time of the last movement command: commands now carry the client's `NetTime`, protocol v7). Recording: group members
  and entities up to `lingerSeconds` after leaving a group; `overlap`, `sweep` (capsules, segmentDistance), the result sorted.
* View tiers (`writeGroups`): the client gets the list of groups it sees (it knows a member), with a tier: `Engaged` when its
  entity is in the group or closer than `approach` to a member; `Observing` for the rest. A message only on a change.
* Client (`GroupViews`): one `D` per group. `Engaged`: the age of the newest state (measured on snapshots, and bounded from
  below by half the clock's best RTT and half a tick: without movement there are no snapshots) + 2·deviation + a tick
  + 2 ms; `Observing`: + `observingExtraMs` (100 ms). `D` shrinks by playing faster (up to 1.25×), grows by playing slower
  (down to 0.8×) only without an open action window in the group (`ClientHost::setGroupBusy`, set by me.actions). An entity changing
  group (joining, merging, leaving) keeps its shown delay as an offset that drifts with the same
  limits: no image jumps. `viewTime(e)` and the interpolation (`viewTick(e)`) of group members follow `now − D`.
  Report: a change of `D` by ≥ 1 ms → an input stream event (`kInputChannelViewOffset`: group, D in µs).
* Server: reports as a step function on the client's axis, clamped to `maxViewOffset(tier)` (the player's measured input
  delay + a tick + 4·jitter + 50 ms, `Observing` + extra); `judgeTime(player, group, moment)`: the first `j`
  with `j − D(j) ≥ moment` over the function's steps. Group members come first in the snapshot budget.
* Rate variants (§2.12): measured in the benchmark (20 Hz vs 60 Hz instance with 500 entities in groups and 500
  outside them).

### Stage 5: interaction resolution (me.interactions)

* Protocol extensions (me.netcode): `Msg::Extension` / `ExtensionToServer` = `[u32 id][blob]`, a per-package handler
  (`MapInstance::setExtensionHandler`, `ClientHost::setExtensionHandler`), unknown ids skipped; reliable records
  go in the player's RPC queue (after this tick's spawns). `ClientHost::sampleTransformAt(e, time)`.
* `InteractionsSettings` (`ProjectSettings/Interactions.json`): types (name, policy, compensation limit, priority,
  input window), projectile types; the C# generator `InteractionTypes.*`, `ProjectileTypes.*`.
* `InteractionsServer::request`: the judge = the owner of the target (`TargetView`) / of the source (`SourceView`), a side without
  an owner → `ServerTime`; the other side's group; `judgeTime` from `MapInstance::judgeTime` (the step function of
  reported delays); the deadline = `judgeTime + limit`; a group hint for the pair for the waiting time; the context at once
  to the judge's client. Ready: the judge's watermark ≥ `judgeTime`, the deadline passed or the player left; `ServerTime`:
  when the contact ≤ now. Filled in at resolution: input completeness, the sides' states from the history (the judge on the
  owner axis at `judgeTime`, the other side on the server axis at the moment of contact; without history: the current state), the interruption of
  the source's action (me.actions, optionally: `startedBy(source, contact)`, `interrupted after` = the end of the run > contact).
* Resolvers: C# `[InteractionResolver(type)]` (the package's C# system at the end of the tick takes the ready ones, `submit`), C++
  `setResolver` (tests, packages); the remaining ready ones are resolved by `update` (a C++ resolver or result 0). Applying:
  sorting (judgeTime, −priority, source, target, number), an `InteractionResolved` event on the server, a record to the
  judge and every player who knows the source or the target, a log (a `logSize` ring).
* The judge's client: in the first frame with `netNow ≥ judgeTime` it fills in the context with its own data (its own entity
  now, the other side from interpolation samples at the moment of contact), computes the same resolver on its inputs (the same as
  on the server) and emits `InteractionPredicted`; it compares the server's result (agreeing / a correction → `Corrected`).
* MCP `interaction_log` (an editor tool), the Project Settings → Interactions page.

### Stage 6: projectiles (me.projectiles)

* Path: `positionAt(segment, g, drag, t)` in closed form (`double`, linear drag: `p0 + (v0 − g/k)(1 − e^{−kτ})/k
  + (g/k)τ`), up to 8 segments (the oldest drops out). `ProjectilePool`: a dense array + an index by id.
* Server every tick: the static world with a raycast from the position in the previous tick to the current one (characters and entities with
  `NetFidelity` skipped: clients do not have their bodies), the end of lifetime; entities with history: for a player's entity, the axis of their
  time (up to the time of the last command or the input watermark, minus their delay for the projectile owner's group), for
  others the server axis; the path segment from the tick's step versus the target's capsule; a hit → `Interactions.Request(owner,
  target, the projectile's interaction type, the moment of contact on the path, projectile id)`. The game resolves it (end, deflection, takeover).
* Network: extension records (start, segment, end) reliable, to players within sight; nothing in flight.
* Client: the path on the owner's view axis (`viewTime(owner)`: own shots now), a predicted shot
  replaced by the server's start (matched by type, owner and start time; a different start → a decaying offset),
  a late segment → the projectile continues from the shown place, with a time delay relative to the new owner's axis
  (one deflected towards the player moves to their "now" axis), caught up at 1.25× speed (at most 400 ms); the rest in
  space is faded by an offset (~12/s). A hit waiting for a result: the projectile stands at the contact point until the result (and up to
  100 ms after it: a course change from game code can come a tick later). The static world is on the client side too (the end
  shown at once).
* Cost (after a Release measurement): hit targets (entities with history, with the player's axis and view delay) computed once per
  tick, a distance test for each pair (player: the part of the path from the last 1.2 s, movement up to 8 m/s), the check state in a map
  only for close pairs, component ids once: 2000 projectiles: 0.24 ms / tick (previously 2.74 ms).

### Stage 7: presentation

* Elastic hold: `GroupViews::hold/release`: the entity stands on the view axis from the moment of the hold for at least
  `minimum`, at most `maximum`, and with a token (the interaction number) until it is released; then it catches up at a rate like on
  a D change. `ClientHost::holdEntity/releaseHold`, C# `Presentation.HitStop`. Own entities do not stand (the "now" axis).
* Contact on screen: the server sends a pending interaction message to the judge and everyone who sees either side;
  the client emits `InteractionContact` when its view of the source reaches the moment of contact (the judge: at its moment),
  and records whether the result was already there before the contact or arrived during the hold. `stopUntilResolved` holds
  the sides until the result; the result releases the hold.
* Interaction Debugger (an editor window, Window → Network): recording in play mode (also with the window closed),
  a timeline of resolutions with the moments of contact, judge and result, a table with the reason, the judges' predictions; saving a session
  to `Saved/InteractionSessions` and replaying.
* Scene view overlays (the Gizmos menu): groups (server: members and their history from the last 0.5 s; client: groups
  as it shows them, Engaged / Observing and D), recent interactions (the sides at the contact point from history, the colour of
  the result), projectile paths (a second ahead).
* The Instances window: group and history statistics (`MapInstance::describeRealtime`: groups, members, entities in history,
  KB, merges, splits, ms per tick). Fixed along the way: `me.actions`, `me.interactions` and `me.projectiles`
  gave values as a JSON object instead of `[name, number]` pairs, so the window did not show them.
* MCP: `net_simulate` (network conditions shared or for one client, presets, the measured RTT and group D at each client),
  `interaction_log`.

### Stage 8: security and telemetry

* `InputBuffer`: a game channel event limit (a token bucket on event times: increasing and clamped, so
  lying about time gains nothing; the default from settings, a custom one from `setChannelRate`), rejecting an event
  (`kInputEventRejected`: it is not in `takeNew`, `forEachInRange`), `ClockRateCheck` (the rate of `covered` relative to server
  time in 3 s windows; suspicious after two windows in a row > 1.03), the furthest "lead".
* `MapInstance`: `setInputRate`, `rejectInput` (also removes it from the tick's inputs), a counter of clamped view delay
  reports, `countJudged` (me.interactions counts judged ones and ones at the limit), `telemetry` / `telemetryJson` (players +
  aggregates: average, p95, maximum of RTT and input delay, sums, suspects); RTT and loss from the transport through
  `IInstanceHost::transportStats`.
* C#: `[InputValidator]` (a runner before prediction and game systems in the instance tick), `Inputs.SetRate`,
  `NetTelemetry.Of` / `ExportJson`, `PlayerTelemetry`. MCP: `net_telemetry` (with saving to a file). Settings:
  Network → Input events per second / at once.

### Stage 10: an action's root motion drives the character controller (E27, option A)

* `MoveDrive` in `MoveIntent` (me.physics, `PhysicsWorld.h`): `Horizontal` (an x/z velocity instead of walking, plus
  `control` × intent), `Vertical` (y instead of falling), `Impulse` (set / add; after it half a step of gravity, so the
  jump height is exactly v²/2g), `gravityScale`, `NoJump`. Handled in `JoltPhysicsWorld::moveCharacter`.
* me.netcode (`MoveDrive.h`): a movement command has a time window `[the previous one's time, its own time)`; `DriveMemo` (`run`:
  the start of the run the step entered; `yaw`: the direction fixed on entry), `MoveDriveQuery`, a provider per world
  (`MapInstance` / `ClientHost::setMoveDriveProvider`). The server asks for every player command and every NPC tick;
  the client for every predicted step and in the replay. `CharacterAck` carries the time, the memo and `final`; the client compares the memo
  (`DriveMemo::agrees`: the same run, yaw within 0.01 rad) next to the position error and replays from the server's memo.
* Rejection vs. a late start: the client's step skips a run when the acknowledgement was `final`, its time passed the start,
  and the server's memo did not enter that run (the server refused). When it was not `final` (the server may not have seen the input),
  the run enters through the memo in the server's next step, impulses from phase 0: once.
* The wait rule (`Network.realtime.commandsWaitForInputs`, default yes): a command waits when a fresh input of the
  tick (game and package channels) has a time ≤ the command's time, or the command's time > the watermark; at most the player's `maxAge`.
  The client sends the input stream in every frame with commands (without a rate limit), so an input arrives
  together with the command of its time. The `commandsHeld` counter in telemetry.
* me.actions: `rootMotion.drive` in `.action` (compiled file v3), a pure `evaluateDrive` (`src/ActionDrive.cpp`):
  the run `startedBy(to − 1)`, directions `param` / `start` / `facing` / `world`, impulses in `[p0, p1)` (on entry
  from 0), a curve over part of the window in `range`; the provider registered in `ActionsServerSystem` / `ActionsClientSystem`. C#:
  `Actions.HasDrive`, `DirectionParam`, `ParamDirection`. Editor: a Drive section in the Action window; root motion
  baking no longer overwrites `drive` (`copyBakedRootMotion`). `play_status`: per client `prediction{corrections,
  lastError, unacknowledged, drivenSteps}`.

## 12. Progress

* **Stage 0**: investigation (§1), decisions (§2), the time model (§3), the design (§4–7), the scenario test environment
  (§8), a benchmark skeleton.
* **Stage 1**: network time, clock synchronization, the input stream with a watermark, holes, clamping, a per-client network
  simulator, C# `NetTime` / `Inputs`, network actions in Input.json, project settings (§11). Tests:
  clock convergence (20/80/150 ms, jitter ±15 ms: average error 2–3 ms, worst 6 ms), the watermark with 10% loss,
  10% reordering and 5% duplicates (all events once, in order, with the client's time), inputs from
  the future (client clock 1.3×) and too old (a 1.2 s lag switch) clamped, a hole detected.
* **Stage 2**: prediction steps (`[Predicted]`, `[PredictedStep]`, acknowledgements, replay, the temporary step,
  smoothing, events once / rejected / confirmed, `Presentation.Predicted`), movement prediction fixes (§11).
  Tests at 150 ms: a press visible in the same frame, ~200 steps confirmed without a correction; a correction after
  the server changes the state: replay, a 0.4 m jump smoothed (the worst visible step 0.09 m), a predicted event
  rejected; character movement: 0.2 m after 50 ms (server 0), 0 corrections from jitter, a 0.5 m push smoothed.
* **Stage 3**: the `me.actions` package (§11). Tests: evaluation and the compiled file (window boundaries, root motion,
  sweep, the same result after saving and reading), replication with one change (0 B during the action), identical `IsInWindow`
  answers from the server and 3 clients (20/80/150 ms, jitter) for ~700 moments, a late join during an action,
  a predicted start at 150 ms (visible in the same frame, confirmed without a correction; a disallowed one rejected),
  the clip from the moment the action started (a start late by 120 ms enters at the right phase), events once (server: only
  server ones, clients: all).
* **Stage 4**: groups, history, view tiers (§11). Tests: creating, merging (the older id stays), hysteresis,
  splitting, hints; history (interpolation on both axes, shapes in the past); at each client one
  delay for all group members (Engaged: 42 ms at 20 ms ping, 68 ms at 80 ms; Observing: 208 ms at
  150 ms), the server knows the reported delay to within 1 ms; a watcher approaches a group: Observing → Engaged,
  a third entity joins the group (the same id), a rate between 0.95× and 1.25× (no jump); a game without `NetFidelity`: no
  groups, history or messages.
* **Stage 5**: the `me.interactions` package and protocol extensions (§11). Tests: `TargetView` at 20/80/150 ms (jitter
  15 ms, 2% loss), 402 resolutions: the result agrees with what the player saw on screen in 100% (cases within
  3 ms of a window edge skipped), the judge's client prediction agrees with the server in 100% (133/133 at every
  ping; for 1 resolution per client the result came before the prediction: the first one, before the client synchronized the group);
  a lag switch (packets held for 0.6 s) → resolution at the limit without inputs, the block does not count; 1v1v1:
  interrupting the source 30 ms before the contact voids the blow, 30 ms after, the blow counts; an AI side → `ServerTime`
  in the same tick.
* **Stage 6**: the `me.projectiles` package (§11). Tests: 2000 projectiles in flight, 0 B during 1.5 s of flight, paths identical to
  the bit on the server and 2 clients (4000 comparisons); a projectile flying at a player who deflects it on their screen: the contact
  detected on the target's axis (−8 ms from the moment the path reached the target), the target saw it 62 ms later (its group
  delay), the result "deflected", a new segment with the new owner at both clients from the moment of contact; the projectile leaves the contact
  point without a jump (0.00 m; previously 7.8 m), 179 / 109 ms behind the new owner's axis, caught up at 1.25× speed.
* **Stage 7**: the elastic hold, `InteractionContact`, Interaction Debugger, overlays, statistics in Instances,
  `net_simulate` (§11). Test: watchers of a fight
  (3 judging players at 20/80/150 ms, jitter 15 ms, 2% loss): an Engaged watcher (80 ms, D 69 ms): 267 contacts,
  the result before the contact 42%, during the hold (≤ 250 ms) 100%, an average wait of 68 ms; an Observing watcher (150 ms,
  D 200 ms): the result before the contact 62%, during the hold 98.9%; no watcher saw a corrected result.
* **Stage 8**: limits, validators, fast clock detection, telemetry (§11). Tests: an inflated view delay
  (reported 800 ms) accepted as 123 ms (as much as the player's lag at 80 ms ping allows), 178 reports clamped, an honest
  client 0; an input backdated by 400 ms moved to −20 ms relative to the moment of sending (limit 150 ms, never before
  the previous input); a 1.3× clock detected (measured 1.23×, 3 windows), clients at 20/80/150 ms with 15 ms jitter and
  2% loss: 0 false alarms in 22 s; a 10/s channel (2 at once): 21 of 120 events, 99 over the limit; the validator
  rejected 60 of 60 bad ones, none reached the tick or the range read by the judge.
* **Stage 9**: documentation: the package pages of `me.actions`, `me.interactions`, `me.projectiles` and new sections of
  `me.netcode` (groups, elastic hold, security and telemetry); tutorial 10
  "Fast interactions over the network"; the manual page "What the source, the target and a watcher see" with a timeline diagram; README
  (a section and the package table); the **Interaction Sandbox** sample of the `me.interactions` package (a player, an AI with a sword, an AI
  archer, an attack action with a block window, a deflectable arrow; rules only in the sample's code), compiled together with the
  tutorial code in `build.bat test`. The `testThreadCountDeterminism` test (§4.5). Release measurements:
  [realtime-interactions-benchmark.md](realtime-interactions-benchmark.md).
* **Stage 10**: an action's root motion drives `CharacterController` (E27, §11). Tests: `character drive` in engine_tests
  (a dash of 11 m/s × 0.28 s = 3.08 m, `control`, a 7 m/s impulse at gravity ×1 and ×2: 2.497 / 1.248 m, a wall,
  `NoJump`); realtime: evaluation (windows of any size give 3.000 m, an impulse once, also 100 ms after the start),
  a dash at 150 ms (jitter 15 ms, 2% loss) in 3 directions: the client moves in the next frame (0.18 m after 50 ms),
  the server after the ping, both 3.000 m, 0 corrections; a launch at 150 ms: the server's peak 2.497 m (v²/2g), 0 corrections; a knockback
  started by the server: 1 correction, the worst visible step 0.098 m, 1.500 m; a dash rejected by the server:
  1 correction, the prediction rejected; a 20 Hz server, 6 launches: with the wait rule 0 corrections (6 commands held), without
  it 6/6 full height (memo), 4 corrections (at most 1 per late start).
