# Animation, stage 3: hit capsules, foot placement, pose update LOD, clip compression

Design note for the fourth part of the "Animation, stage 3" roadmap item (layers, run-time IK, the humanoid profile,
retargeting and Animation Studio came first). Package `me.animation` 0.11.0. Status: **implemented 2026-12-21**
(one pull request, four parts). Measurements are in section 6.

---

## 1. Starting state

- The server never posed bones. It runs the animator state machines and the clips' timing from metadata (lengths,
  events, property tracks: `ClipLoad::Properties`), never bone keys. Hits used the coarse `HistoryShape` capsule of an
  entity (lag compensation, `MapInstance::raycastPast`), so "which bone" was not answerable on the server.
- `.skel` files were copied to the client side of a game build only.
- Feet stood on the flat floor the clip was made on; `AnimationIk` two-bone goals could be used by hand, with game code
  casting the rays and tracking the heights itself.
- Every skinned model was posed every frame, however far away.
- Clips were stored as raw floats at 30 / 60 Hz: 16 bytes a rotation key, 12 a translation, a key per frame for every
  animated channel ("clip compression" was an open issue of [animation-editing.md](animation-editing.md)).

## 2. Hit capsules on bones, computed by the server on demand

**Decision.** Capsules come from the skeleton, without setup: each bone's box (`Bone::boundsMin` / `boundsMax`, the
vertices it moves in its own space, written by the importer for the posed bounds) becomes a capsule along the box's
longest side, as thick as the average of the other two half sides, ending a radius short of the box's ends. Bones
thinner than a project setting (1.5 cm) get none. The server poses bones **only when game code asks**.

Approaches considered:

| Approach | Why not (or why) |
|---|---|
| Pose every character on the server every tick | Costs what a client pays per character, on every map instance, for nothing most ticks. |
| Record capsule history per tick (like `HistoryShape`) | Memory per entity × bones × ticks; only needed for the few entities a shot reaches. |
| Capsules authored in the rig | Better shapes, but every model needs work before it hits at all. Kept as a follow-up (an override in the `.rig`). |
| **Pose on demand, wind the clips back to a time** (chosen) | Zero cost until asked; the clip times are a function of the replicated start ticks, so the past is cheap to recompute. |

**Design.**

- `HitCapsules.h` (pure): `hitCapsules(skeleton)`, `placeCapsules(capsules, model, entity transform)`,
  `rayCapsule`, `raycastCapsules` (a radius makes a thick ray), `overlapCapsules`.
- `AnimationServerSystem::bonePose(entity, time, model, placement)`: the skinned model posed with what plays. The base
  layer and override layers (with their masks; additive layers left out, they are small), an action's clip over the
  machine (`AnimationPlayer` with `kAnimationExplicitStart`, its preset mask or the clip's region), or an
  `AnimationPlayer`'s clip with the fade from the previous one. Bone keys are loaded on first use
  (`ClipLoad::All`, per clip, cached in the entity's entry); clips the server's own motions do not cover (an
  `AnimationPlayer` or a state playing the model's own clips, which the server did not resolve) are resolved here.
- `time` (network time; 0 = now): every playing motion is wound back by `now - time` (a single clip of an
  `AnimationPlayer` exactly from its start tick, states by their normalized time and length, fades by their elapsed
  time). A clip or state that started after `time` is taken at its start: the server keeps no state history. The
  entity's placement comes from `StateHistory` at that time when it is recorded, otherwise its `Transform`.
- `hitCapsules` / `raycastBones` on top; the client's `AnimationSystem::hitCapsules` uses the pose it shows.
- The server's `AnimationPlayer` path now always advances its motions' times (it returned early when a clip had no
  fields or events); a few additions per entity.
- C#: `Animation.RaycastBones(entity, origin, direction, maxDistance, out BoneHit, time, radius)`, `OverlapBones`,
  `GetHitCapsules(entity, Span<HitCapsule>, time)`, `BoneName`. `Animation.TryGetBone` answers on the server too. The
  intended use is two-stage: `History.Raycast` (coarse, lag-compensated) and then `RaycastBones` at `PastHit.Time`.
- Game builds copy `.skel` files to the server side as well.

## 3. Automatic foot placement

**Decision.** A component, `FootPlacement`, solved by each client after the animator, an action's clip and aim, and
before `AnimationIk` (so explicit goals win). Cosmetic like IK; it replicates (Reliable fields) so the server can
switch it off.

**Design.**

- `gatherFeet()` (main thread, with the other IK inputs): a ray down under each foot, at the foot's x / z of the last
  pose, from `stepUp` above the character's ground (the model's y = 0) to `stepDown` below it, ignoring the entity
  itself, against `layers`. The hit is taken into the model's space. Physics is the client's `PhysicsWorld`
  (`ClientHost::hostPhysics()`), which places colliders where the client shows them.
- `stepFootPlacement()`: each foot's offset and ground normal move towards what was found, frame-rate independent
  (`speed`); no hit: back to the clip. The pelvis offset follows the lower foot (never up), clamped to `stepDown`.
- `applyFootPlacement()` (pose pass, any thread): the hips move down in the model's space, each leg is solved with
  two-bone IK so the ankle reaches where the clip had it plus its offset (the pole: the knee's current bend, or the
  knee's own front for a straight leg), and the foot keeps its model-space turn tilted by the ground's normal (limited
  to `maxSlope`). The result blends in by the component's weight (reached at `speed`).
- Legs: the humanoid profile's feet, or bone names (hashes) from the component; the pelvis is the humanoid's hips or
  the upper leg's parent.

## 4. Pose update LOD

**Decision.** Distance to the nearest camera (every `Camera` entity of the client world: split screen and render
textures count) picks an interval of 1, 2, 4 or 8 frames (Project Settings → Animation, three distances; 0 switches a
step off). Only the pose pass is skipped: machines, clip times, events and property tracks run every frame.

- Entities spread over the frames of their interval (by entity id), so a crowd does not pose in one frame.
- A transition that starts (inertialized or an entry variant) and a model that was never posed pose at once; the
  inertializer sees the skipped frames as one longer step (`poseDt` and the IK fade time pile up).
- Skipped frames keep the last palette and bounds (the renderer keeps drawing them).

Not done: skipping models outside every view frustum (the client system has no frustum today), and a budget of poses
per frame.

## 5. Clip compression

**Decision.** `.anim` version 6 stores each animated bone channel compressed; reading rebuilds one key per frame, so
`AnimationTrack`, `sampleClip` and every tool are unchanged. Error-bounded, per channel, measured on the bone's own
transform.

Approaches considered:

| Approach | Why not (or why) |
|---|---|
| ACL-style in-memory compressed sampling | Saves memory too, but every tool and the sampler would read a new representation; a large change for one stage. Kept open. |
| Curve fitting (splines) | Better ratios on smooth motion; a slower encoder and decoder, more risk of overshoot. |
| **Quantization + linear key reduction** (chosen) | Simple, exact bounds, the decoder interpolates exactly as the sampler does. |

**Design.** Rotations: "smallest three", 15 bits a component and 2 bits for the dropped one (6 bytes). Translations
and scales: 16 bits an axis within the channel's range (raw floats when a step of the range is coarser than the
tolerance, e.g. a root that travels a long way). Key reduction keeps the first and last frame and, greedily, the
farthest frame whose straight interpolation (nlerp / lerp of the quantized keys) stays within the tolerance of every
original frame in between (segments of at most 512 frames). Tolerances (`ClipCompression`): 0.0005 rad (0.03°),
0.2 mm, 0.0005 of scale. The angle is computed from the vector part of the difference quaternion (acos of a dot near
1 is too coarse in floats). The imported takes kept for Animation Studio (`.source.anim`) are written without
compression.

## 6. Measurements (Linux container, GCC 13 -O3, 4 cores)

| What | Result |
|---|---|
| Compression, 60 bones, 10 s, every bone moving (sums of sines) | 292,572 → 116,118 bytes (39.7%); 16,550 of 18,361 frames kept |
| Compression, test clip (a smooth swing + a jittery track) | 13,244 → 4,698 bytes (35.5%); worst error 0.00046 rad, 0.2 mm |
| Reading that 60-bone clip | 0.49 ms compressed, 0.06 ms raw; writing 1.6 ms |
| Ray against 20 placed capsules | 0.36 µs |
| Server pose wound back 5 ticks vs the pose remembered then (animation_tests) | 0.00° difference (the leg moved 12.9°) |
| Pose LOD, camera 400 m away (8-frame interval) | 21 of 169 frames posed, longest gap 8 |
| Foot placement, a 20 cm step under one foot (animation_tests, fake ground) | the foot 0.200 m higher than on flat ground |

Key reduction gains little on motion that never holds still at a tight tolerance (linear interpolation between
frames 33 ms apart already errs by more than 0.03° on a 1.5 rad/s² swing); the quantized keys carry most of the
gain. Hand-keyed clips with holds and still channels shrink much more.

## 7. Open

- Done 2026-12-24: hit capsules authored in the rig (override shapes, merged bones), and drawing them in the editor's
  Scene view ([rig-hit-capsules.md](rig-hit-capsules.md)).
- Winding back across a clip or state change (needs a short history of what played; today the clip playing now is
  taken at its start).
- Pose LOD by view frustum and a per-frame budget; lower LOD for shadows-only models.
- ACL-style compressed sampling in memory; tolerances in Project Settings (fixed today).
- Foot placement: foot roll with toes, a predicted ground under the next step, and the hips' tilt on slopes.
