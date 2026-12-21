# Audio: Steam Audio

Valve's [Steam Audio](https://valvesoftware.github.io/steam-audio/) (Apache-2.0) as the spatializer of package `me.audio`: the part that places sounds in 3D space around the listener. Every event with *3D sound* on goes through Steam Audio's effects:

| Effect | What it does | Event setting |
|---|---|---|
| direct | distance attenuation (the event's curve), air absorption (far sounds lose their highs), **occlusion and transmission** through walls | *Min / Max distance*, *Rolloff*, *Air absorption*, *Occlusion* |
| binaural | HRTF: sounds above, below and behind you on headphones | *HRTF (headphones)* |
| panning | stereo speaker panning | *HRTF* off |
| reflection (parametric or convolution) | **the reverb of the room** the listener is in | *Reverb* |
| path | sound **around corners and through doors**, from baked probes | *Occlusion* |

The event's spatial blend (0..1) goes smoothly from the sound as recorded to fully 3D.

Without this package (or when Steam Audio does not start) `me.audio` uses its built-in panner: left/right and distance, no HRTF, occlusion or reverb.

## Acoustic geometry

Walls, floors, ceilings and obstacles sound meets are entities with the **AcousticGeometry** component (Entity → Audio → *Acoustic Geometry*). Its shape is a box, a model's mesh (*Mesh*: the collision mesh, else the render mesh; Entity → Audio → *Acoustic Geometry from Models* adds it to models with a material guessed from their names) or the entity's terrain. A box is placed at the entity (position and rotation from its Transform, its middle moved by *center*: half the height up for a wall or a door whose model stands on its origin, like Modeler shapes) of *size* times the scale, of a **material**: Generic, Brick, Concrete, Ceramic, Gravel, Carpet, Glass, Plaster, Wood, Metal, Rock (Steam Audio's presets: how much it absorbs, scatters and lets through in three bands). The selected entity shows its box in the scene view. The component replicates, so a door the server opens opens for the sound too.

- **Occlusion and transmission**: every frame, for every 3D sound playing, the direct simulation checks for walls between the sound and the listener. An occluded sound gets quieter, and as much gets through as the material lets (concrete almost nothing and mostly lows, metal and wood more). *Volumetric* occlusion treats the source as a sphere of a given radius, so a sound coming around a corner fades smoothly.
- **Reverb**: a thread of its own traces rays from the listener a few times a second. **Parametric** (the default): the reverb times (RT60) in three bands, so a concrete hall sounds unlike a carpeted room, cheaply. **Convolution** (*Reverb type*): the simulated impulse response itself in ambisonics (order 1 to 3), with its early echoes and the directions they come from, decoded for where the listener looks (binaurally on headphones): more CPU and memory. One reverb serves every sound, and a sound in a room lives on while its reverb rings. Out in the open there is none.
- Meshes are read on background jobs (the sound keeps the old shape until the new one is there); a moved mesh is built again.

Without any acoustic geometry (open air) there is neither occlusion nor reverb. The geometry heard is that of the world shown in the Game view. The Audio Mixer window shows the state (e.g. "6 boxes, reverb 0.79 / 0.79 / 0.82 s").

## Baked probes and pathing

An **AcousticProbes** entity (Entity → Audio → *Acoustic Probes*) is a box (*size*, *center*, turned and scaled by its Transform) over the rooms and corridors where the listener can be. *Bake* in its inspector places probes over every floor inside it (*spacing* apart, *height* above the floor: where the ears are), simulates from the scene's acoustic geometry and writes the result into `Audio/Acoustics/<scene>.acoustics` (the component keeps it in *data*; baking again overwrites it). It runs on a worker thread with a progress bar and can be cancelled. Turn on what to bake:

- **Reverb**: the reverb at every probe (as long and of the ambisonic order the project's reverb asks for). Where the listener is inside the volume, the reverb comes from the nearest probes: no rays are traced while the game runs, and the geometry does not even have to be there.
- **Pathing**: the shortest paths between the probes (up to *path range* meters). Every 3D sound then also reaches the listener along its path, through a door or around a corner, spatialized from the direction the path arrives from. The paths add what walls take away: a sound in plain sight is heard directly, a sound behind a wall through the door.

Probes are static: bake again after changing the level. The inspector shows what is baked ("212 probes, reverb + pathing, 3400 KB"), the scene view the selected volume. Baked files go into game builds with the audio (in the map's own package when only that map uses them).

## Settings

Project Settings → Audio (saved in `Audio/audio.project.json`, key `spatializer`; changes apply after *Restart audio*):

- **HRTF (SOFA file)**: `default` is Steam Audio's own HRTF. Or a `.sofa` file under `Audio/` (e.g. `Acoustics/HRTF/Mine.sofa`), e.g. an HRTF measured for a person.
- **Smooth HRTF interpolation**: smoother movement of noisy sounds around the head, for more CPU.
- **Acoustics**: *Simulate acoustics*, the occlusion kind (*Volumetric* with a source radius, or the cheaper *Raycast*), *Reverb from the geometry*, *Reverb level*, rays and bounces, the longest reverb, the *Reverb type* (`reverbType`: `parametric` or `convolution`, with its `ambisonicOrder` 1..3), *Pathing from baked probes* (`pathing`) and its level (`pathingGain`).
- **Block size** (Audio page): Steam Audio processes sound in blocks. 512 samples at 48 kHz is about 11 ms of latency.

## Library

The build downloads the Steam Audio 4.8.1 SDK (prebuilt libraries, checked by SHA-256) and copies `phonon.dll` / `libphonon.so` next to the executables. Game builds copy it to the client. The dedicated server has none.

## Next steps

Reflections per sound (each sound's own echoes, not only the listener's room), probes placed by hand or along navigation meshes, baked data streamed with a map's cells.
