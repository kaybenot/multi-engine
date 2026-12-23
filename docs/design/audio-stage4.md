# Audio, stage 4: reflections per sound, baked acoustics in tiles

Design note of the rest of roadmap item 11. Before it: [audio-stage3.md](audio-stage3.md) (probes, pathing, the
convolution reverb of the listener's room).

## 1. Decisions

| Part | Decision | Why |
|---|---|---|
| Which sounds | An event asks (`reflections`, a level, 0 by default); the project says how many have them at once (`reflectionsMaxSounds`, 8), the loudest win | The cost grows with the number of sounds; most need only the room's reverb |
| Effect | A second Steam Audio simulator (convolution, ambisonic) for these sounds only, made when the first one asks | Independent of the project's reverb type; a project without such events pays nothing |
| Instead of the reverb | A sound with its own reflections leaves the shared reverb (a 30 ms crossfade) | Its response already has the late reverb: both would double it |
| Short sounds | A slot keeps what the sound sent until its response is traced, then runs it through the effect at once and drops the past | Tracing takes longer than the start of a gunshot, the sound that needs echoes most |
| Streaming unit | Tiles of a volume, loaded by distance to the listener, not files tied to map cells | Works on every map, streaming or not, and the sizes of cells and tiles are independent |
| File | One `.acoustics` with a table of tiles, each a complete file of the spatializer | The component still names one asset; the spatializer's interface did not change; old files are one tile |

## 2. Approaches considered

- **Steam Audio's reflection mixer** (one inverse FFT for all sounds): saves little next to the convolution itself, and the
  output of one sound could not be faded or dropped (catching up, taking a slot away). The slots are summed in ambisonics
  and decoded once instead.
- **Reflections per sound in the parametric reverb** (its own decay times): no echoes and no directions, which is the point.
- **A volume per map cell**: placing and baking dozens of volumes by hand, and no paths across cell borders.
- **`AcousticProbes` in cells**: a volume belongs to the cell its center is in, so it left the client while the listener
  still stood in its other half. It is always relevant now, like terrain and water: in the map's global part.
- **Loading batches into the simulator on the main thread** (as before): every change reloaded all of them.

## 3. Design

### Reflections per sound (`SoundReflections.h` in me.audio.steamaudio)

A pool of slots, each a simulation source and a reflection effect. A voice whose event asks tries to get one every frame: a
free one, one that only rings, or that of a sound 1.5 times quieter. The score is level x volume x distance attenuation.

- *Main thread*: gives slots, moves their sources. A new sound wakes the reflection thread.
- *Reflection thread*: traces every used slot each `reflectionsInterval`, and at once for a new sound. The thread lets the
  main thread go first when that has changes to the scene and found the simulation busy.
- *Audio thread*: voices write into their slot's ring at the cursor of the shared reverb. Once a block the slots run
  through their effects, are summed, decoded for the listener's orientation and added to the shared reverb's output. So an
  echo outlives its sound and its voice, and goes into the "Reverb" bus.

A slot has a generation: the response of one sound is never heard on another. When a slot is taken from a sound that
still rings, the old echoes fade out in one block, made from the last block heard: a response is handed to the effect
only once, so running the effect for the fade could take the new sound's response and lose it in the reset that follows.
The response contains the distance (1 / the length of each echo's way), so the input is scaled by the event's curve
relative to that.

### Tiles (`me/audio/AcousticTiles.h`)

`splitAcousticVolume()` cuts the volume along its two horizontal axes into equal pieces of at most `tileSize`, each grown by
`tileOverlap` towards its neighbours. `bakeAcousticTiles()` bakes them one after another (tiles without a floor are left
out). The file: the version 1 header with version 2 and the whole volume, `u32` tiles, a table (volume, probes, offset,
size), then the tiles.

`AudioSystem` reads the table and the tiles within `loadDistance` on background jobs, nearest first, and keeps a tile until
the listener is a quarter farther away. The spatializer turns new tiles into probe batches on jobs as well and only adds and
removes what changed. `.acoustics` files are stored uncompressed in content packages, so a tile is read without unpacking
the file.

Where tiles overlap, the listener's paths come from the tile it is deepest in; of several volumes the finest wins.

In the editor, the volume of a streaming map that is open in part is baked with the acoustic geometry of its other cells
read from their files (`EditorContext::sceneRegion()`).

## 4. Measurements

`steamaudio_bench 32 64 <sounds>`: 32 loops in a closed concrete room, defaults, Release, GCC, a 4-core cloud machine.

| Sounds with own reflections | Mixing a block (of 10.67 ms) | All threads, in real time |
|---|---|---|
| 0 | 0.85 ms | 26% of a core |
| 1 | 0.86 ms | 42% |
| 4 | 1.20 ms | 62% |
| 8 | 1.65 ms | 86% |
| 16 | 2.48 ms | 125% |

## 5. Tests

`steamaudio_tests`: a hall that answers a 0.1 s sound while the listener stands in the open, the level, a pool of one slot
that changes hands, geometry that disappears, the switch; two tiles that come and go around the listener, with a sound heard
through a door across their border. `audio_tests`: splitting, the file, and `AudioSystem` loading tiles as the listener moves.

## 6. Open

- Probes placed by hand or along the navigation mesh.
- Baked reflections for sounds that never move (Steam Audio's static source layer): no tracing for them.
- The new settings and the tile grid in the Scene view were not tried by hand.
