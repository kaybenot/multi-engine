# Crowd replication: differences, priorities, distance-based send rate, adaptive budget, simplified far crowds, spawns over several ticks

Status: **implemented** (ROADMAP item 9; sections 1 to 7 stage 2, sections 8 and 9 stage 3, sections 7 and 10 stage 4). Measurements: [crowd-replication-benchmark.md](crowd-replication-benchmark.md).
Concerns: `me.netcode` (`MapInstance::replicate`, `ClientHost::applySnapshot`, `me/replication/Protocol.h`, settings), the core's
`ComponentDesc`, the editor's Project Settings → Network → Crowds.

## 1. Starting state

| Area | How it was |
|---|---|
| What goes in a snapshot | per client and component, the unreliable fields that differ from what the client acknowledged (`CompShadow::acked`), each **in full** (a 24-bit quantized position axis, a varint, ...) |
| Order when the budget runs out | most starved first (ticks with pending changes that did not fit), then closest; members of high-fidelity groups before everything |
| Send rate | every changed entity every tick, near or far |

A crowd (hundreds of NPCs walking in view) therefore costs the same bytes per entity whether it is next to the player or at the
edge of the view distance, and a walking NPC sends three 24-bit axes every tick although it moved a few centimetres.

## 2. Decisions

1. **Differences in the quantized domain.** A numeric field (Int, UInt, quantized Float, each axis of a quantized Vec3) is sent as
   the difference of the *integers the full encoding sends*, not of floats. Both sides then agree on every bit: the value a client
   decodes from a difference is exactly what it would decode from the full encoding (checked in `testDeltaFields`).
   Angles (`kFieldAngle`) wrap: the difference goes the short way round. Unquantized floats and quaternions stay in full (an XOR
   of float bits saves little; "smallest three" is already 32 bits).
2. **Per field baseline, named by tick.** The server already knew, per field, the value the client acknowledged. It now also keeps
   the tick that value came in (`CompShadow::fieldTicks`, set in `applyAck`). A field goes as `1, age (5 bits), length, lanes`
   where `age = now - that tick` (1..31). The client keeps the lanes it received in the last 32 ticks per entity and component
   (`proto::DeltaHistory`, a ring indexed by tick). Approaches considered:
   - *Quake 3 style, one baseline snapshot per client:* simple on the client, but the baseline must contain every field, so a
     field not resent since then has to be resent. Our shadows already merge acknowledged fields from different ticks.
   - *Baseline = the component's last acknowledged tick:* wrong when fields of one component were acknowledged in different
     ticks (a field that did not change in that tick is not in it).
   - *Per field tick (chosen):* exact, 5 bits per numeric field, no extra state on the server beyond one tick per field.
3. **Only when shorter.** The server compares the bits of the difference with the full encoding and sends the shorter (a flag bit
   says which). Small quantized fields (a 10-bit angle) or big jumps (a teleport) go in full.
4. **Never a value the client might not have.** The server names only ticks the client acknowledged, at most 31 ticks old; the
   client records every snapshot it applies (and only applied ones are acknowledged), also for components whose reliable
   Spawn / AddComponent has not arrived yet, and keeps its ring across a re-spawn (a snapshot may overtake the reliable Despawn /
   Spawn). If a difference still names a value the client lacks, the client applies what it could read and does **not**
   acknowledge the snapshot, so the server keeps to older values or falls back to full ones: it heals without a resync message.
5. **Priorities per component type multiply the wait.** The order of a snapshot is now: high-fidelity groups, then
   `priority × (ticks waited + 1)`, then distance. `priority` is the highest `ComponentDesc::netPriority` of the entity's changed
   components (1 by default; a package sets it with `ComponentRegistry::setNetPriority`, a project overrides it per type in
   Project Settings → Network → Crowds). Multiplying the wait keeps a low priority entity from starving: it comes once it waited
   long enough.
6. **Send interval by distance, told to the client.** Beyond `fullRateDistance` (40 m) the interval grows linearly to
   `farSendInterval` (3) ticks at the view distance (any number; above 7 it takes a byte more per entity). Entities of the player, in high-fidelity groups or with a
   `HistoryShape` (lag compensation must see them where the shooter saw them) are always sent every tick. Every entity of a
   snapshot carries its interval (3 bits). The client
   - interpolates over a gap of up to the interval instead of holding the old position until the tick before the new one (the
     hold is for entities that stopped and started again), and
   - shows such an entity `interval - 1` ticks further back (`ClientHost::viewTick`), eased in over a few tenths of a second, so
     there are two samples to interpolate between; an entity coming closer does not jump ahead.
7. **Only where there is a budget.** A player without a snapshot budget (the in-memory player of a local game) gets every change,
   every tick, in full: there is no bandwidth to save and the CPU is better spent elsewhere.

## 3. Wire format (protocol 9)

```
Snapshot: tick, then per entity:
  entity (varuint), send interval - 1 (3 bits), component count, then per component:
    id, field mask, then per field in the mask:
      numeric (Int, UInt, quantized Float / Vec3): flag
        1: age (5 bits), length L (bits for 0..max), lanes x L bits (zigzag differences)
        0: the full encoding
      other: the full encoding
```

`proto::writeSnapshotFields` / `readSnapshotFields`; Spawn, AddComponent and ReliableUpdate keep the full encoding
(`writeFields`).

## 4. Settings

(Sections 8 and 9 have their own.) `ServerSettings::crowd` (Project Settings → Network → Crowds, `Network.json` `"crowd"`): `deltaCompression` (on),
`fullRateDistance` (40 m), `farSendInterval` (3; 1 turns the distance-based rate off), `priorities` (`{"Component": priority}`).
Server statistics: `deltaFields`, `updatesDeferred`; the client counts `snapshotsUnconfirmed`.

## 5. Stages

1. Differences against acknowledged values, the client's history, the fallback (done).
2. Priorities per component type (`ComponentDesc::netPriority`, settings, the editor) (done).
3. Distance-based send interval with the client's interpolation over longer gaps (done).

## 6. What changed during implementation

- Small quantized fields rarely win: 5 bits of age plus a length make a difference of a 10-bit angle longer than the angle. The
  server picks the shorter encoding per field, so they simply stay in full.
- The convergence test (`replication converges under loss`) had to lower its budget from 600 to 300 bytes to still run out of
  budget: with differences and the send rate, 600 bytes were enough for its scene.
- The client's history is not erased on Despawn: with independent channels, a snapshot sent after a re-spawn can be applied
  before the reliable Despawn / Spawn arrives, and the server may then name its tick.

## 7. What games say themselves

- **Priority in C#.** `[Component(NetPriority = 4)]` sets `ComponentDesc::netPriority` when the type is registered (native API 34); the
  project's settings still win. It is not part of the schema and does not count as a layout change for hot reload: a new value holds
  from the next start of a server. The old clamp to 0.01..100 is gone ([limits](limits.md)): any number above 0.
- **The linter's hint ME110.** A `[Sync]` field that may change all the time (`SyncMode.Unreliable`, the default) and is a `float`, `Vector3`
  or `WorldPosition` without `[Quantize]` / `[Angle]` is sent with every bit and never as a difference. It is information, not a
  warning: the code is right, only bigger than it needs to be, and only the game knows the range. Nothing is said about `Reliable` and
  `OwnerOnly` fields (they change rarely) and `[Predicted]` components (both sides must compute with the same bits).

## 8. The budget follows the connection

A fixed budget (1200 bytes a tick, 24 KB/s at 20 Hz) is too small for a crowd on a good connection and too much for a bad one,
where the excess first waits in a router (every snapshot arrives late) and is then lost.

**Decision.** `me::AdaptiveBudget`, one per player: `snapshotBudgetBytes` is only where it starts. It looks at nothing but which
snapshots the client acknowledged and after how many ticks, so it works the same over UDP, WebSocket and in tests, needs no
message of its own and gives the same result for the same traffic.

| Every half second (and the time the last snapshots need to be confirmed) | Then |
|---|---|
| the *fastest* confirmation took 75 ms (at least 2 ticks) longer than the shortest one of the last 15 to 30 s: a queue | × 0.75 |
| more than 10 % of the packets lost, and at least half the budget used | × (1 - loss / 2) |
| under 5 % lost, and a quarter of the snapshots had no room for everything | × 1.25; × 1.04 near the budget of the last congestion (forgotten after 30 s) |
| nothing confirmed at all (a client loading, a break) | unchanged: silence says nothing about bandwidth |

A queue that was there from the start would look like a long way. So while a player's budget is used up, half of it is sent for one
of these windows every 10 s (the first time at once): a queue drains and the shortest delay shows. (Without it, the test's
12 KB/s connection kept its queue full: 340 ms.)

The fastest confirmation, because one slow frame of the client delays some but not all. The loss is counted in packets: a
snapshot of 5000 bytes travels in five, and one lost loses it all. Reliable state of the same tick (spawns) takes the same way, so
it is subtracted, up to half the budget.

Limits are in KB/s, independent of the tick rate: `adaptiveBudget.minKilobytesPerSecond` (8) and `maxKilobytesPerSecond` (128; 0: no
limit). A start value outside them widens them. Friends in host co-op have it too; players without a budget (in memory) do not.

Considered: *the transport's round trip and loss* (`TransportStats`: ENet measures them on its reliable packets, WebSocket has no loss, the
loopback none of its own); *a report from the client* (exact arrival times, but a message, a clock and trust in the client:
a modified client could ask for everything). A client that lies about acknowledgements gets stale state, nothing else.

## 9. Far members of a crowd

Even with a send interval, 1000 NPCs cost 1000 entities: a number, an interval, a component, a mask and a position each, about
8 bytes, 7 to 10 times a second; and every one of them is spawned and kept up to date with everything it has.

**Decision.** An entity with the marker component **`CrowdMember`** farther than `simplifyDistance` (60 m, or its own) from a
player is *simplified* for that player:

- **Only its look.** The client has the components that make up what it looks like (`ComponentDesc::crowdLook`: Transform, Attachment, Model,
  MaterialValues, lights, effects, the animation components; a project adds its own). Health, names, AI state are not there. They come
  with the reliable `AddComponent` when it gets closer (10 % hysteresis) and go with `RemoveComponent`. It stays the same entity with the
  same id all along: nothing pops, game code sees components appear.
- **Its place in a sheet.** `Msg::CrowdSnapshot` is a Snapshot followed by sheets, one per cell of 256 x 256 steps of
  `simplifiedPrecision` (0.1 m: 25.6 m): the cell, the lowest height, then per member the gap to the previous entity number, 8 + 8 bits in the
  cell, the height above the lowest, 6 bits of heading. About 4 bytes a place. At most 64 members a sheet, so a small budget
  can send some of a dense cell.
- **Every 10th tick** (`simplifiedInterval`), all of a cell in the same tick (dense numbers, short gaps), every cell in its own (no
  bursts). Only who moved more than 3/4 of a step.
- **Confirmed like everything else.** Places are remembered with the snapshot they went in; a member is done when the last place
  sent is confirmed and still holds. A lost sheet is repaired by the next one, a crowd that stands still costs nothing.
- **The client** shows them `interval - 1` ticks further back, as section 2.6 does, and bridges one lost sheet. Falling back happens at half
  the speed of time at most, so nobody walks backwards; after a member became simplified its places come at a growing
  interval (2, 3, ... ticks), so there is always a next one to go to.
- **Share of the budget.** Sheets are sure of a quarter and take what the other entities leave; longest waiting first, then closest.
  When they do not fit for a while, that player's interval grows (up to 4 times) and shrinks again: everybody a little slower instead of
  some at random times.

Always in full: the player's own entities, members of high-fidelity groups, entities with a `HistoryShape` (lag compensation needs
them where the shooter saw them), and everything for a player without a budget.

Approaches considered:

| | Why not |
|---|---|
| One impostor entity per group, members made up on the client | somebody who walks out of the group has to appear from nowhere; two players see different people; game code gets a second kind of entity |
| Member lists sent reliably, places by index | 1 byte a place less, but walkers change cells all the time, and lists and places travel on different channels |
| Automatically for everything far away | game code that reads a far entity's components would break in games that exist |
| Keep all components, stop updating them | wrong values look like right ones; missing ones do not |

## 10. Spawns over several ticks

A player who joins, or walks into a city, needed all entities in view in one tick: one reliable message with everything. 3000
entities are some 100 KB before any models or names. Reliable data cannot be dropped, so on a slow connection it fills the
queue, and every position after it is late for as long as that takes; on a fast one the client creates thousands of entities in one frame.

**Decision.** An entity in view that the player does not have *waits*; every tick the server spawns as many of the waiting ones
as `me::SpawnPacer` allows. No new message: a spawn is a spawn, some come later.

- **Order.** The smallest `distance / (priority * (1 + seconds waited))` first. The snapshot's order (priority × wait, then distance)
  would be wrong here: whoever steps out next to the player must not queue behind a crowd at the horizon that waits already.
- **Linked entities are one unit.** Every replicated field that names another entity (`kFieldEntity`: `Attachment::parent`, `Collider::body`,
  a wheel's vehicle, a limb's owner) joins the two, so nobody sees a turret without its tank. A unit goes whole, however big.
- **Never waiting:** the player's own entities, global ones (always relevant, no `Transform`), members of high-fidelity groups, and whatever is
  linked to one of them (the weapon in the player's hand belongs to the server). Game code relies on them from the first tick.
- **The pace.** Bytes per tick, from `startKilobytesPerSecond` (80; the first tick of a flood may use 4 KB at any tick rate, so a
  few entities never wait) up to `maxKilobytesPerSecond` (512; 0: no limit). × 1.5 a tick while snapshots of the flood are confirmed in the shortest time seen (or one tick more). A snapshot not
  confirmed 75 ms (at least 2 ticks) after the shortest time seen means a queue, or a client busy creating what it got: half the pace, and one
  unit a tick until confirmations are back; × 1.1 from then on. While entities wait, a snapshot goes out every tick, an empty one if
  need be (5 bytes): its confirmation is the measurement.
- **At least one unit a tick,** also when nothing is ever confirmed: everything arrives in the end.
- Not for players without a budget: their network is memory.

Approaches considered:

| | Why not |
|---|---|
| A fixed number of entities per tick | right for one connection only; entities differ in size by a factor of 50 |
| A share of the snapshot budget (section 8) | it is judged every half second, too slow for something that is over in one, and capped far below what a good connection takes for a moment |
| Ask the transport what is still on its way | ENet knows, WebSocket and the in-memory network do not; and a client that cannot keep up looks fine to the transport |
| Send spawns unreliably, as part of the snapshot | the client would need every component's baseline confirmed; the reliable channel does it already |

Game code can see one difference: a message to one player about an entity spawned in the same tick may arrive before the entity,
when it is one of many (documented in the package's manual). `SendNearby` goes only to players who have it, as before.

## 11. Entities at rest

Every tick the server compared every component of every entity a player knows with what that player confirmed, once per
player. In The Road (about 1,800 entities, nearly all of them standing still) that took 2.0 ms of a 60 Hz tick for the host
alone and 3.4 ms with one guest, on the thread that also draws the host's picture.

Now the map compares itself once per tick with a copy of its replicated components (`MapInstance::noteChanges`) and notes when
each entity last changed. An entity of which a player has everything confirmed is at rest for that player (`EntityView::quiet`)
and is skipped until the note is newer.

- The copy is compared type by type, so a type in which nothing moved costs one `memcmp` of its dense array.
- A value that would be sent as the same bits does not count, and the copy keeps the older one: a body trembling on its springs
  stays at rest, a slow drift is still noticed once its steps add up.
- Components added and removed, a new owner and fields handed back from both sides (`setDrivenFields`) count as changes.
- Not at rest: what is not confirmed yet, entities the player owns (their predicted components go another way) and simplified
  members of crowds (their place goes in the sheets).

Measured in the cloud on The Road's test ground (Release, 75 FPS, host with a local server): replication per tick 2.0 -> 0.8 ms
alone and 2.9 to 3.4 -> 1.4 ms with a guest. The rest is finding who sees what.

Nothing changes on the wire or for games. The price is a second copy of the replicated components in memory.

## 12. Open

- Entities in sheets stand upright: pitch and roll come with the spawn and when they are close.
- Drawing them is the renderer's part: batching, mesh LODs and pose LOD work as for any other entity.
