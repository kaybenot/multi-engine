# Limits

A developer decides what their game needs. The engine picks a default that fits most games and does not stop a game from
going past it: a co-op game with cheap logic may want a hundred friends on one host, another a 240 Hz tick or a 200 km world.

## The rule

- A number that says "enough for most games" is a **setting** with a default, never a constant or a clamp.
- Settings are checked only where a value makes no sense (zero ticks a second, a negative distance) or where the format or
  the hardware ends. The code says which one it is.
- Where it is natural, 0 means "no limit".
- Protection against abuse (floods, huge messages, code guessing) has defaults too, and a game may loosen or switch it off.
- Buffers grow with what the game uses instead of dropping what does not fit.

## What became a setting (2026-12)

| Area | Before | Now |
|---|---|---|
| Host co-op | 64 connections, local tick up to 240 Hz | Max friends (32 by default, 0: no limit), local tick rate 60 Hz by default, any rate |
| Server | tick up to 240 Hz, snapshot budget 200..60000 bytes, far entities at least every 8th tick | any rate up to 10 kHz (network time counts microseconds), budget 0 = no limit, any interval |
| World | ±16 km, 2 mm | World size and Position precision (positions themselves are exact at any distance: [far worlds](far-worlds.md)) |
| Messages | RPCs and extension data up to 64 KB, a player's messages 512 KB | Biggest message from a player (512 KB by default) |
| Component priorities | clamped to 0.01..100 in a package | any number above 0 |
| Events | 65536 a dispatch, the rest waited | everything emitted before the dispatch is delivered; the limit only cuts off subscribers that keep emitting to each other |
| Input | 4 gamepads, 10 touches | 16 and 32 |
| Rendezvous service | 256 relays, 16 per game, fixed rates | options of the program, 0 = no limit |
| Rendering | render scale up to 1, fog slices up to 128, 64 fog volumes, 4096 skinned meshes, 65536 lights, 256 shadowed lights, 32 contact shadow steps | supersampling, slices up to 2048 (a 3D texture), the rest without a ceiling |
| Effects | 16 systems per effect, 4096 particle lights, sorting up to 65536 particles, 64 trail points | any number of systems, Particle lights per quality level, 2 million, 4096 |
| Physics | up to 1000 Hz, 4 million bodies, 64 steps a tick, 500 m/s and 47 rad/s, 10 solver iterations, a 16 MB step buffer | any rate, 8 million (Jolt's body ids), any number of steps, speed limits per body (0: none), iterations per project and per body (up to 255, Jolt's counter), the buffer grows |
| Navigation | 16 agent types, 256 searches at once, agents up to 50 m, tiles up to 256 m | 32 (a bit mask), no ceiling, tiles of up to 8000 cells (Recast) |
| Audio | 4096 voices, 1024 spatialized, nesting 8 deep | no ceiling; only an event that nests itself is refused |
| Terrain | 4097 samples a side, 64 terrains in view | 8193, any number of terrains ([terrain streaming](terrain-streaming.md)) |

## What stays fixed, and why

| Limit | Why | When a game needs more |
|---|---|---|
| 4095 connections per UDP port | ENet has 12 bits for a peer | several server processes, or WebSocket connections (no such limit) |
| 64 replicated fields per component | one bit each in a 64-bit mask, sent with every change | split the component |
| 32 physics layers, 32 navigation areas and agent types, 64 action tags | bits of a mask compared in inner loops | |
| 16 gamepads, 32 touches | a fixed struct shared by C++, C# and the input recording | |
| 16 textures and 2 KB of values per material | descriptor layout; WebGPU guarantees no more | texture arrays, `MaterialValues` |
| 4 sun shadow cascades, 256 lights per cluster on the GPU, 31 particle lights per cluster | shader data layouts; lights assigned on the CPU have no per-cluster limit | Light assignment: CPU |
| 4 million particles per system, 8 outputs per system, 4 systems spawned by one | 65535 dispatch groups is what every GPU can do; layout of the counters and bindings | several systems per effect |
| 65535 nodes in one path search | Detour's node index | long paths go in parts already |
| 4 animator layers, 4 bones in an action's aim | fields of fixed-size components, kept small because they are replicated or saved per entity | several terrain volumes |
| 60 Hz movement commands and prediction | client and server must step characters in the same way whatever the tick rate | the server's tick rate is free |
