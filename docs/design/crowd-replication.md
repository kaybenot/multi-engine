# Crowd replication: differences, priorities, distance-based send rate

Status: **implemented** (ROADMAP item 9). Measurements: [crowd-replication-benchmark.md](crowd-replication-benchmark.md).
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

`ServerSettings::crowd` (Project Settings → Network → Crowds, `Network.json` `"crowd"`): `deltaCompression` (on),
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

## 7. Open

- A C# attribute for the priority (`[Component(NetPriority = 2)]`) needs a new entry in the scripting ABI; today C# components
  get theirs from the project settings.
- Unquantized floats stay in full: a C# field takes part once it has `[Quantize(min, max, bits)]`. A warning in the linter for
  unquantized `[Sync]` floats that change every tick would point game code there.
- An adaptive budget per player (measured bandwidth) and aggregated far crowds (one impostor entity for a group) for thousands of
  entities in view.
