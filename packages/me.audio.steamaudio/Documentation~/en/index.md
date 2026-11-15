# Audio: Steam Audio

Valve's [Steam Audio](https://valvesoftware.github.io/steam-audio/) (Apache-2.0) as the spatializer of package `me.audio`: the part that places sounds in 3D space around the listener. Every event with *3D sound* on goes through Steam Audio's effects:

| Effect | What it does | Event setting |
|---|---|---|
| direct | distance attenuation (the event's curve), air absorption (far sounds lose their highs), **occlusion and transmission** through walls | *Min / Max distance*, *Rolloff*, *Air absorption*, *Occlusion* |
| binaural | HRTF: sounds above, below and behind you on headphones | *HRTF (headphones)* |
| panning | stereo speaker panning | *HRTF* off |
| reflection (parametric) | **the reverb of the room** the listener is in | *Reverb* |

The event's spatial blend (0..1) goes smoothly from the sound as recorded to fully 3D.

Without this package (or when Steam Audio does not start) `me.audio` uses its built-in panner: left/right and distance, no HRTF, occlusion or reverb.

## Acoustic geometry

Walls, floors, ceilings and obstacles sound meets are entities with the **AcousticGeometry** component (Entity → Audio → *Acoustic Geometry*): a box at the entity (position and rotation from its Transform, its middle moved by *center*: half the height up for a wall or a door whose model stands on its origin, like Modeler shapes) of *size* times the scale, of a **material**: Generic, Brick, Concrete, Ceramic, Gravel, Carpet, Glass, Plaster, Wood, Metal, Rock (Steam Audio's presets: how much it absorbs, scatters and lets through in three bands). The selected entity shows its box in the scene view. The component replicates, so a door the server opens opens for the sound too.

- **Occlusion and transmission**: every frame, for every 3D sound playing, the direct simulation checks for walls between the sound and the listener. An occluded sound gets quieter, and as much gets through as the material lets (concrete almost nothing and mostly lows, metal and wood more). *Volumetric* occlusion treats the source as a sphere of a given radius, so a sound coming around a corner fades smoothly.
- **Reverb**: a thread of its own traces rays from the listener a few times a second and works out the reverb times (RT60) in three bands. Every 3D sound gets a parametric reverb of those times, so a concrete hall sounds unlike a carpeted room, and out in the open there is none. A sound in a room lives on while its reverb rings.

Without any acoustic geometry (open air) there is neither occlusion nor reverb. The geometry heard is that of the world shown in the Game view. The Audio Mixer window shows the state (e.g. "6 boxes, reverb 0.79 / 0.79 / 0.82 s").

## Settings

Project Settings → Audio (saved in `Audio/audio.project.json`, key `spatializer`; changes apply after *Restart audio*):

- **HRTF (SOFA file)**: `default` is Steam Audio's own HRTF. Or a `.sofa` file under `Audio/` (e.g. `Acoustics/HRTF/Mine.sofa`), e.g. an HRTF measured for a person.
- **Smooth HRTF interpolation**: smoother movement of noisy sounds around the head, for more CPU.
- **Acoustics**: *Simulate acoustics*, the occlusion kind (*Volumetric* with a source radius, or the cheaper *Raycast*), *Reverb from the geometry*, *Reverb level*, rays and bounces, the longest reverb.
- **Block size** (Audio page): Steam Audio processes sound in blocks. 512 samples at 48 kHz is about 11 ms of latency.

## Library

The build downloads the Steam Audio 4.8.1 SDK (prebuilt libraries, checked by SHA-256) and copies `phonon.dll` / `libphonon.so` next to the executables. Game builds copy it to the client. The dedicated server has none.

## Next steps

Geometry from model meshes (not only boxes), baked probes (reverb and sound paths computed in the editor), pathing (sound going around obstacles through doors), convolution reverb with an ambisonic mixer.
