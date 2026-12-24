# Animation, stage 4: poses of the past, poses nobody sees, clips compressed in memory

Design note for the three follow-ups of [animation, stage 3](animation-stage3.md) (section 7). Package `me.animation`
0.12.3. Status: **implemented 2026-12-24**. Measurements are in section 5.

---

## 1. Starting state

- The server posed bones at a past time by winding what plays *now* back. A clip or state that had started since was
  taken at its start: a target that began a roll, a reload or a hit reaction between the shot and its arrival was tested
  in a pose the shooter never saw. Blend trees used the parameters of now.
- Models far from the cameras were posed less often, but one right behind the camera cost as much as one in front.
- Clips were compressed on disk only; loading rebuilt one key per frame.

## 2. Bones before a clip changed

**Decision.** The server records *what played*, not poses, every tick, and poses bones from the record when game code
asks. `PlayHistory` (per entity, a ring) holds per layer: the state or clip and the one it fades to, their times, the
fade, the layer's weight and the blend tree's parameters.

| Approach | Why not (or why) |
|---|---|
| Record capsules or poses per tick | 60 bones × 28 bytes × 15 ticks for every character, and a pose per character and tick on the server, for shots that mostly never come. |
| A log of starts (state entered, clip started) and replay | Smallest, but times follow from speeds, parameters and time scale that change in between; every one of them would have to be logged and replayed the same way. |
| **A sample of the numbers per tick** (chosen) | 64 bytes a layer; exact at every tick by construction; nothing to replay. |

- **Who is recorded:** entities whose positions are recorded (`StateHistory::recording`: a `HistoryShape` or a
  high-fidelity group), for as long. Without that the entity's place at the past time is unknown as well, so nothing is
  lost; those entities keep the winding back of stage 3.
- **Between two ticks** the samples are mixed. Where a motion started between them, the nearer one counts.
- **The time of the state** is the tick the last update made. Stage 3 counted from the tick being made when game code
  asked before the animation system ran, one tick off the entity's recorded place.
- **An `AnimationPlayer`'s clips** get small numbers per entity (`Entry::clips`); a number is given to another clip once
  the history no longer reaches it.
- **Clips with their own start time** (actions, `kAnimationExplicitStart`) are kept by their own start and end ticks, not
  sampled. An action starts at the player's time, a few ticks before the server hears of it, and clients show it from
  there; samples of those ticks do not have it.

**Closer to what clients show.** The same pass over the code brought the server's pose nearer to the client's:

- A state of an override layer that plays nothing ("Empty") or a clip that leaves bones out keeps what is under the
  layer. The server had put those bones into the rest pose, so an idle upper-body layer raised a character's arms into
  the T-pose for hit tests, and a ragdoll's motors held them there.
- An override layer without a mask takes its clip's region.
- An action's clip fades in and out, and two in a row cross-fade, as on clients.

Not covered: inertialized transitions. The server still cross-fades where clients show the new motion with the difference
decaying; both take the transition's time and can differ within it. Additive layers, IK and foot placement
stay cosmetic.

## 3. Fewer poses outside every view

**Decision.** A model outside every view is posed `offscreenInterval` times less often than its distance alone says
(Project Settings → Animation, 4 by default, 1 = off), and at once in the frame it comes into view.

- **Views.** Every `Camera` entity counts, where it is this frame, drawn or not: a cut to another camera shows no stale
  pose. How wide a camera's picture is only the renderer knows, so it tells the pose source
  (`SkinPoseSource::viewed`, once per picture) and the next frames use that; before the first picture the widest screens
  are assumed. The editor's Scene view is no entity and is passed the same way, which also gives it the distance steps:
  a character looked at in the Scene view, far from the game's camera, is no longer posed every 8th frame.
- **The test** is the ball around the model's last bounds against the sides of the view (`PoseFrustum`), widened by a
  margin (4 m): shadows of models just outside the picture fall into it, and a camera may still move after the poses are
  made. A model waiting for its turn is tested only while it is outside, so models in view pay nothing.
- Everything that is not a pose runs as before: machines, clip times, events, property tracks.

Rejected: not posing them at all (their shadows would freeze, and bones that game code and attachments read would stop),
and asking the renderer's own culling (it runs after the poses, on the GPU for large scenes).

## 4. Compressed keys in memory

**Decision.** `ClipLoad::Sampling`: what plays gets the clip with its keys as the file stores them; `sampleClip` reads
them in place. Tools keep `ClipLoad::All` (one key per frame), so nothing in the editor changed. The file format is the
same (version 6).

- `PackedKeys`: the 16-bit words of all channels of a clip in one array, and for every 32 frames of a channel a bit per
  frame (does it have a key) and the number of keys before it. The key before any frame is a bit count away, with no
  search and no state between samples, so poses are still made on any thread.
- The blend goes straight from key to key. The expanded frames in between were nlerps of the same two keys, so the pose
  differs by less than 0.003°.
- Neighbouring rotation keys nearly always dropped the same component: they are blended as they are stored and put in
  place once. Unpacking both to quaternions first cost twice as much.

| Approach | Why not (or why) |
|---|---|
| The ACL library | Smaller files and SIMD decoding, but a new dependency and a second format next to ours, and every tool would have to go through it. |
| Expanding clips in windows (a cache of the last seconds) | State per playing entity, and a crowd at different times of a clip expands all of it anyway. |
| **Our file's keys, with a frame index** (chosen) | No new format, no import again, the error is the file's. |

Channels stored as raw floats (a root that travels far) and files older than version 6 stay one key per frame.

## 5. Measurements (Linux container, GCC 13 -O3, 4 cores)

| What | Result |
|---|---|
| Poses asked for 10 ticks later vs the poses then, across changes of clip, state, action and blend tree parameters (animation_tests) | 0.04° at most (the precision of the comparison) |
| The same without a history (stage 3) | up to 130° |
| Recording, 2 layers | 15 to 20 ns a tick and character; 8 KB for 1 s at 60 Hz |
| Camera 12 m away, turned from the character (animation_tests) | 29 of 110 frames posed; posed in the frame it turned back |
| 10 s clip, 60 bones all moving: keys in memory | 287 KB → 112 KB |
| Reading that clip | 1.1 ms → 0.1 ms |
| Sampling a pose, 64 such clips in turn | 2.1 µs → 2.3 to 2.8 µs (three runs) |
| Sampling a pose, one clip over and over (all in the cache) | 0.45 µs → 1.6 µs |

`animation_bench` prints the last four.

## 6. Open

- Trying all three on a real character in a real game.
- A budget of poses per frame; a lower step for models that only cast shadows.
- Drawing the capsules of a past moment in the editor (what a shot was tested against).
- Tolerances of the compression in Project Settings.
