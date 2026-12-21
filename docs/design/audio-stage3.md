# Audio, stage 3: acoustics from meshes, baked probes, pathing, convolution reverb, nested events, sound banks

Design note of roadmap item 11. The engine before it: [audio-engine.md](audio-engine.md) (voices, cache, mixer,
Steam Audio with boxes) and [audio-workstation.md](audio-workstation.md) (effects, timelines, music).

## 1. Decisions

| Part | Decision | Why |
|---|---|---|
| Geometry from meshes | `AcousticShape::Mesh` takes a model's collision mesh, else its **render mesh** (`.mesh`, built-in shapes); read on `JobSystem` background jobs | Skinned models and models without a Mesh collider had no acoustic shape; reading files on the game thread hitched |
| Materials | `acousticMaterialFromName()` guesses a preset from names; Entity → Audio → *Acoustic Geometry from Models* adds mesh shapes in one step | Tagging every wall by hand does not scale; names usually say "concrete", "wood", "glass" |
| Baked probes | An `AcousticProbes` component (a box, spacing, height, flags, path range, the baked file as an asset); the editor bakes with `Spatializer::bake()` into `Audio/Acoustics/*.acoustics` | Probes belong to the level like a nav mesh; the spatializer owns the format, `me.audio` only reads the header |
| Baked reverb | Steam Audio's reflections baker, `REVERB` variation, parametric **and** convolution data; at run time the listener's source switches to `baked` inside a volume | No ray tracing at run time, and no geometry needed for the reverb |
| Pathing | Steam Audio's path baker; every voice is a source with `PATHING`; `iplSimulatorRunPathing` on the reflection thread; an `IPLPathEffect` per voice spatializes the result | The audio thread only reads outputs (as Steam Audio's FMOD plugin does) |
| Path vs direct | The path's output is scaled by `1 - occlusion` of the direct simulation | Pathing also finds the line-of-sight path: unscaled, a sound in plain sight was 4–5x louder (measured: 1443 vs 310) |
| Convolution reverb | `"reverbType": "convolution"`: the shared listener reflection effect becomes a convolution effect with `(order+1)²` channels, decoded once per block by an `IPLAmbisonicsDecodeEffect` (binaural or panned) for the listener's orientation | Keeps the "one reverb for all voices" design of the parametric reverb (cost independent of the number of voices) |
| Nested events | `AudioClip::event`: the clip starts another event as an instance of its own (child), which follows the parent (position, same-named parameters, gain, pitch, stop / release / fade) | A real instance reuses everything an event is (voices, effects, music clock) instead of merging timelines |
| Sound banks | Computed at build time per map (`mapAssetReferences` → events → nested → sounds); `Audio/Banks.json`; sounds and baked files only one map uses go into `Audio.<Map>.mepak` via a generic `Content/Packs.json`; clients load the bank of their map | Preloading per map without a new container format: `.mepak` packages already mount over the same folder |

## 2. Approaches considered

- **Per-voice reflections** (each sound's own convolution reverb, Steam Audio's reflection mixer): the most realistic,
  but its cost grows with the number of voices; the listener-centric reverb is what most games use. Left for later.
- **Probes in the scene file**: binary data in JSON scenes, merged badly by git. A separate asset (`.acoustics`) is
  replaced whole on each bake and packed with the audio.
- **Nested events merged into the parent's timeline** at load: cheap at run time, but parameters, voices, effects and
  music of the nested event would need a second implementation. Child instances cost one instance each.
- **Bank container files** (one file per bank, its own format): the `.mepak` content packages (stage 4 of the engine,
  [content-packages.md](content-packages.md)) already give mounting, compression and stored sounds; a bank is only a
  list of ids plus a package of the files only that map uses.
- **Map detection**: `WorldHost` gained `hostMap()` (default empty; `ClientHost` and `MapInstance` return their map)
  so `AudioSystem` (which must not depend on `me.netcode`) can follow the map.

## 3. Design

### Probe file (`.acoustics`)

`"MEAC"`, `u32 version` (1), `u32 flags` (1 reverb, 2 pathing), `u32 ambisonic order`, `u32 probes`, 14 floats of
the volume (center, 3 half-extent axes, spacing, height), then the spatializer's data: for Steam Audio a `u64` size
and a serialized `IPLProbeBatch`. `readAcousticProbeInfo()` reads the header without the spatializer (the inspector).

Probe placement: `IPL_PROBEGENERATIONTYPE_UNIFORMFLOOR` with the volume as a transform of the unit cube. The API reads
`IPLMatrix4x4` row-major (column `c` = the full extent of axis `c`, column 3 = the center); found by test: with the
transposed layout the center was ignored and probes landed around the origin.

### Run time

`AudioSystem` reads the probe files of the world's `AcousticProbes` (once; `acousticProbesChanged()` after a bake)
and calls `AudioEngine::setProbes(world, files)`; the engine gives the spatializer the probes of the world heard.
`SteamAudioSpatializer` loads the batches into the simulator when it is idle (like geometry and sources). On the
reflection thread: the set whose volume holds the listener is chosen; the listener source simulates baked reverb
from it (or traces the geometry outside volumes); with pathing, every voice's source gets the set's batch and
`iplSimulatorRunPathing` runs. Voices read the path outputs on the audio thread and add them after the direct path.

### Nested events

`AudioEngine` queues `NestedStart`s while scheduling (the parent stays alive while starts are pending or children
run), starts them after the tick (`startNested()`), and every tick copies the parent's position, same-named
parameters, gain (parent × track × clip) and pitch to its children; a stop, fade or release of the parent reaches
them. Nesting is limited to 8 levels; cycles are refused. A nested-only event costs no voice in selection.

### Sound banks

`computeSoundBanks()` (`me/audio/SoundBanks.h`) is pure and tested; `AudioEditor::buildContent` reads the built
Audio/ folder (events as built, so baked events count with their rendered sounds; compressed sounds keep their id),
writes `Banks.json` and appends packages to `Content/Packs.json`. `packGameContent` makes those packages first and
leaves their files out of the folder's own package. Several packages can share a mount folder (lookups go through
every mount). `AudioEngine::loadBank()` preloads a bank's events, counted per bank and per event.

## 4. Stages and status

1. Nested events (engine, Audio Designer, tests) — done.
2. Geometry from meshes, background reading, *Acoustic Geometry from Models* — done.
3. Baking (`Spatializer::bake`), probes at run time, pathing — done, tested in `steamaudio_tests` (two concrete rooms
   with a door: 45 probes in 0.1 s; a sound behind the wall: 0.000 without pathing, 2.864 with it).
4. Convolution reverb with ambisonic decoding — done (`steamaudio_tests`, traced and baked).
5. `AcousticProbes` component, editor bake (worker thread, progress, cancel) — done; the editor UI was syntax-checked
   only in the cloud container, not run.
6. Sound banks and per-map packages — done (`audio_tests`, `editor_tools_tests`).

## 5. Changes during implementation

- The convolution reverb's simulated response is not normalized (its early part, from a source at the listener, is
  strong): it came out 4–8 times louder than the parametric reverb of the same room. It is scaled by 0.2
  (`kConvolutionLevel`); a test checks that a sound with its reverb is not louder than 3 times the sound alone.
- Pathing without loaded geometry would double sounds in sight (no occlusion to scale by), so the path effect only
  plays when the direct simulation ran and found the sound at least partly occluded.
- Banks do not split packages for a project with one map (its package would be all of `Audio.mepak`).
- `WorldHost::hostMap()` is a new virtual at the end of the interface (default implementation): packages built
  against an older SDK that implement `WorldHost` themselves need a rebuild.

## 6. Open

- Reflections per sound (the reflection mixer), dynamic objects in baked scenes.
- Probes placed by hand or along the navigation mesh; streamed baked data per cell of a streaming map.
- Prefabs spawned from code (`SpawnedPrefabs.txt`) do not add to a map's bank yet.
- Trying the editor's Bake, the inspector and *Acoustic Geometry from Models* by hand on Windows.
