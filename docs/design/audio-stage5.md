# Audio, stage 5: probes placed by hand, baked reflections of sounds that never move

Design note of roadmap item 11 after [audio-stage4.md](audio-stage4.md) (reflections per sound, baked acoustics in tiles).

## 1. Decisions

| Part | Decision | Why |
|---|---|---|
| Probe placed by hand | An entity with `AcousticProbe` (a radius) at its position | Gizmos, undo, copies and prefabs come for free: a room prefab brings its probe |
| Who bakes it | The `AcousticProbes` volumes it is inside of; *Only probes placed by hand* leaves the floors out | One file, one Bake, tiles and loading by distance as before |
| Which sounds are baked | `AudioEmitter` with *Bake reflections* | Only the designer knows that an entity never moves |
| Which sounds use the bake | Every sound with reflections of its own that plays within 10 cm of a baked place | No new field reaches the game's voices; a sound started from C# at that place uses it, and one that moves away is traced |
| What is in a file | A list at its end: every probe (place, radius) and every baked sound (place, radius, order) | The game must know where probes reach and which layers there are; Steam Audio gives neither back from a loaded batch |

## 2. Approaches considered

- **A list of points in the `AcousticProbes` component** instead of entities: needs a gizmo and undo of its own, and components
  have a fixed size.
- **A volume of its own for every probe placed by hand**: a file for each, and no paths between them.
- **A flag in `SpatialParams` for sounds that never move**: the game would have to know which emitters were baked; the place
  says it.
- **Steam Audio's static listener layer** (a listener that never moves): no use for games with a moving camera.

## 3. Design

### The bake

`AcousticBakeInput` got `floorProbes`, `probes` (by hand) and `sounds`. `Spatializer::bake()` puts the generated probes and those
placed by hand inside the volume into one batch, then bakes one layer for the reverb, one for every sound that some probe is
near enough to, and the paths. A sound's radius is what its event is heard at (the cull distance) plus the reach of the
largest probe, so the last probes a listener still hears it at have data as well. It is the same in every tile: Steam Audio
tells layers apart by the sound's place and radius, and blends across tiles only within one layer.

In the editor, *Bake* also takes the probes and emitters of streaming cells that are not open, like the acoustic geometry.

### The file

A version 1 file (a tile) ends with the list, its size and `MEAD` (`me/audio/AcousticTiles.h`). Older engines ignore bytes after
the batch, older files have no list and work as before. The number of baked sounds is in the upper bits of the header's flags.

### In the game

*Where probes reach.* A listener is covered by a volume when it is inside and near one of its probes. Before, the box alone
decided, and a listener between a few probes placed by hand would have had silence instead of the traced reverb. The
ambisonic order in use is the lowest of all probes that reach the listener, also of those whose box ends before it.

*Reflections.* The simulator of the sounds' reflections gets the batches that have sounds in them. For every slot the
reflection thread asks for the layer of the sound's place that some probe around the listener has; with one the slot is baked
(no rays), else traced when there is geometry. A slot goes from one to the other like from one response to the next, with
Steam Audio's crossfade. Layers with a lower ambisonic order than the project plays are not used: a response holds no more
channels than its probes.

### Found on the way

- The probes were not handed to the spatializer again after *Restart audio*: baked reverb and paths were gone until other
  tiles loaded. The geometry was; now both are.
- The progress of a bake with paths went back to 70% several times (Steam Audio bakes them in passes).

## 4. Measurements

`steamaudio_bench 32 64 <sounds> [baked]`: 32 loops in a closed concrete room, defaults, Release, GCC, a 4-core cloud machine.

| Sounds with own reflections | Traced: all threads, in real time | Baked |
|---|---|---|
| 8 | 78% of a core | 48% |
| 16 | 113% | 73% |

What is left is the convolution, which both need. The bake (49 probes, 32 sounds, 8192 rays, 1 s of echoes) took 28 s with 3
threads: 18 ms for each probe and sound, and 4.8 KB in the file.

## 5. Tests

`steamaudio_tests` (`SteamAudioStaticTests.inl`): probes by hand in two rooms and their door (reverb, a place none reaches, a
sound heard through the door), both kinds in one bake; the echoes of a sound baked and traced (as loud as each other), without
any geometry, played next to the place and elsewhere, the probes leaving while it plays, and bakes of a lower and a higher
order than the project plays. `audio_tests`: the list at the end of a file, and what a bake takes from a scene.

## 6. Open

- Probes along the navigation mesh: done, see [audio-stage6.md](audio-stage6.md).
