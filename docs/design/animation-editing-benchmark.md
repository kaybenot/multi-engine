# Animation editing: measurements

Measurements for [animation-editing.md](animation-editing.md). Program: `build\Release\bin\animation_bench.exe`
(source: `packages/me.animation/tests/AnimationBench.cpp`), with no window and no GPU. Each case: a client world
with N entities, 10 warm-up frames, then the average of 300 frames of `AnimationSystem::update` (60 Hz). Release,
one thread, AMD Ryzen 7 5800X, Windows 11. The results are the median of three runs.

Goals (from the task, to be verified):

* client: 10,000 entities × 4 property tracks under ~1 ms per frame (1 thread),
* the cost of skinned characters does not grow by more than a few percent over the starting version,
* fields driven by a clip use no bandwidth while the clip plays.

Test skeleton: 60 bones (a spine + 9 limbs of 6), clips of 1 s, 30 Hz, every bone with an animated rotation.

## Stage 0: the starting version (0.4, before the changes)

| case | entities | ms / frame (client) | µs / entity |
|---|---:|---:|---:|
| bones (one clip) | 100 | 0.214 | 2.14 |
| bones (cross-fade) | 100 | 0.345 | 3.45 |
| bones (blend tree, 2 clips) | 100 | 0.371 | 3.71 |
| bones (one clip) | 1000 | 2.184 | 2.18 |
| bones (cross-fade) | 1000 | 3.494 | 3.49 |
| bones (blend tree, 2 clips) | 1000 | 3.886 | 3.89 |

"Cross-fade": the clip changes every 0.1 s and the fade lasts 0.2 s, so two clips are mixed all the time.
Properties and networking: from stage 1 (those features do not exist yet).

## Stage 1: `.clip` clips, property tracks, networking

The same program and machine; median of three runs. "Properties": entities without a skeleton, with an `AnimationPlayer`
playing a looping `.clip` (2 s, 4 `Float` tracks of a test component, 9 Hermite keys each), the clip time
offset for each entity. Server: `AnimationServerSystem::update` (20 Hz tick), without a `MapInstance` (time from `dt`).

| case | entities | ms / frame or tick | µs / entity | change from stage 0 |
|---|---:|---:|---:|---:|
| bones (one clip) | 100 | 0.200 | 2.00 | −7% |
| bones (cross-fade) | 100 | 0.336 | 3.36 | −3% |
| bones (blend tree, 2 clips) | 100 | 0.335 | 3.35 | −10% |
| bones (one clip) | 1000 | 2.015 | 2.02 | −8% |
| bones (cross-fade) | 1000 | 3.425 | 3.43 | −2% |
| bones (blend tree, 2 clips) | 1000 | 3.393 | 3.39 | −13% |
| properties, 4 tracks (client) | 1000 | 0.086 | 0.086 | new |
| properties, 4 tracks (server tick) | 1000 | 0.078 | 0.078 | new |
| properties, 4 tracks (client) | 10,000 | 0.861 | 0.086 | new |
| properties, 4 tracks (server tick) | 10,000 | 0.760 | 0.076 | new |
| `AnimationPlayer` without a clip | 10,000 | 0.226 | 0.023 | new |

* The goal "10,000 entities × 4 tracks < ~1 ms per client frame" is met (0.86 ms).
* Bones did not get more expensive, they got cheaper: the system no longer looks up the skeleton and components in hashes every frame
  (an index into the dense pool checked in O(1), files checked once a second in `AnimationAssets::poll`).
* The way to the goal (causes found after the first measurement of 1.44 ms with 10,000 entities):
  1. a track slot was ~200 B (the address as three `std::string`s in the hot loop) → the hot part in one cache line,
     the address and the "before the clip" value in a separate array: 1.44 → 1.34 ms;
  2. `std::fmod` in `clipFrame` (dozens of ns in MSVC) → `floor`; a single motion with weight 1 writes the fields in one
     pass (`writeDirect`), without accumulation and a separate write: 1.34 → 0.86 ms.
* Base cost of an entity with an `AnimationPlayer` that plays nothing: 23 ns (iterating the dense pool and checking for changes).

Curves at run time: samples or Hermite segments (one `Float` channel, a 2 s clip, 9 keys):

| representation | ns / value | bytes / channel |
|---|---:|---:|
| Hermite segments (segment search + polynomial, `Curve::evaluate`) | 8.8 | 360 |
| 30 Hz samples (two reads + `lerp`, `sampleProperty`) | 6.4 | 244 |

Samples are faster and, for typical property clips (a few seconds, a few to a dozen keys), smaller. Segments
would win on memory for very long clips with sparse keys (e.g. 60 s, 4 keys: 48 B vs 7 kB). Samples
stay (as for bones); long property clips are in "Open issues" together with clip compression.

### Networking (the `animation_tests` test, a door with a clip-driven `Transform`)

2 clients + a third joining halfway through the motion, latency 40 ms ± 10 ms, 20 Hz, a 2 s clip (a 90° turn).
Bytes sent by the server in ticks 3 to 38 after the clip starts (the door motion alone):

| track | unreliable bytes | reliable bytes | B/s |
|---|---:|---:|---:|
| `side: auto` (both sides compute, the field is driven) | 0 | 117 (spawn for the late player) | 0 for the motion |
| `side: server` (the server computes and sends) | 1445 | 0 | ≈ 800 |

The door's angle on the clients and on the late player matches the server within the interpolation time (the largest difference 0.000°,
because both sides compute the same formula on the same samples). Starting a clip is one reliable
`AnimationPlayer` message (8 B longer than in 0.4: `startTick`, `startTime`).

## Stage 3: the cost of the Animation Preview window

Release editor, RTX 3070, a 760×560 Preview window with a tentacle (Waving Tentacles, 8 bones) playing a clip; measured with
`animation_preview` (`renders`, `lastRenderMs`):

| window state | renders / s | CPU per render (recording) |
|---|---:|---:|
| visible | ≈ 250 (editor without a frame limit) | 0.03–0.05 ms |
| tab in the background / closed | 0 | 0 |

The window's renderer draws only in a frame in which the window called `draw()` (the pattern from the VFX preview), so a hidden window costs
nothing. The same goes for the small preview in the Inspector (it draws only while a file with clips is selected).

## Stage 7: Animator layers

`animation_bench` (Release, the same machine as stage 1), client, characters with 60 bones, an Animator with a controller:

| case | 100 characters, ms / frame | 1000 characters, ms / frame | µs / character |
|---|---:|---:|---:|
| `AnimationPlayer`, one clip (for comparison) | 0.205 | 2.004 | 2.0 |
| Animator, base layer only | 0.221 | 2.231 | 2.2 |
| + an override layer (mask: half of the bones) | 0.313 | 3.261 | 3.3 |
| + an additive layer (weight 0.5, an ordinary clip: the change relative to its frame 0) | 0.417 | 4.439 | 4.4 |
| + both layers | 0.508 | 5.304 | 5.3 |

The cost of bones without layers did not change (one clip 2.00 ms / 1000 characters, stage 1: 2.02 ms). An override layer
costs as much as a cross-fade (one clip sample + mixing the masked bones); an additive one: sampling, the change
relative to the reference pose (its inverse computed once per motion) and adding with a weight (nlerp, no slerp). The first version
(slerp in the addition, `poseDelta` with normalisation) cost 3.2 µs instead of 2.2 µs per character for the additive layer.
The server does not pose layers: it evaluates their state machines (the same cost as the base layer) and field tracks.

Network test (`animation_tests`, "layers in a game"): 2 clients, 40 ± 10 ms. An upper-body attack on
a trigger: the gameplay event `Hit` once on the server 6 ticks after the trigger (0.25 s of the clip at 20 Hz), the cosmetic event
`Whoosh` once on every client, the arm in the layer's pose (60.0°), the legs from the walk (mask), breathing added (10.0°); after
`SetLayerWeight(..., 0)` a second attack plays in the server's machine, but without events and without affecting the pose (the arm at 70.0° from the walk).
