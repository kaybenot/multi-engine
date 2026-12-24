# Audio: Steam Audio

Valve's [Steam Audio](https://valvesoftware.github.io/steam-audio/) (Apache-2.0) as the spatializer of package `me.audio`: the part that places sounds in 3D space around the listener. Every event with *3D sound* on goes through Steam Audio's effects:

| Effect | What it does | Event setting |
|---|---|---|
| direct | distance attenuation (the event's curve), air absorption (far sounds lose their highs), **occlusion and transmission** through walls | *Min / Max distance*, *Rolloff*, *Air absorption*, *Occlusion* |
| binaural | HRTF: sounds above, below and behind you on headphones | *HRTF (headphones)* |
| panning | stereo speaker panning | *HRTF* off |
| reflection (parametric or convolution) | **the reverb of the room** the listener is in | *Reverb* |
| reflection, per sound | **the echoes of the place the sound is in** | *Own reflections* |
| path | sound **around corners and through doors**, from baked probes | *Occlusion* |

The event's spatial blend (0..1) goes smoothly from the sound as recorded to fully 3D.

Without this package (or when Steam Audio does not start) `me.audio` uses its built-in panner: left/right and distance, no HRTF, occlusion or reverb.

## Acoustic geometry

Walls, floors, ceilings and obstacles sound meets are entities with the **AcousticGeometry** component (Entity → Audio → *Acoustic Geometry*). Its shape is a box, a model's mesh (*Mesh*: the collision mesh, else the render mesh; Entity → Audio → *Acoustic Geometry from Models* adds it to models with a material guessed from their names) or the entity's terrain. A box is placed at the entity (position and rotation from its Transform, its middle moved by *center*: half the height up for a wall or a door whose model stands on its origin, like Modeler shapes) of *size* times the scale, of a **material**: Generic, Brick, Concrete, Ceramic, Gravel, Carpet, Glass, Plaster, Wood, Metal, Rock (Steam Audio's presets: how much it absorbs, scatters and lets through in three bands). The selected entity shows its box in the scene view. The component replicates, so a door the server opens opens for the sound too.

- **Occlusion and transmission**: every frame, for every 3D sound playing, the direct simulation checks for walls between the sound and the listener. An occluded sound gets quieter, and as much gets through as the material lets (concrete almost nothing and mostly lows, metal and wood more). *Volumetric* occlusion treats the source as a sphere of a given radius, so a sound coming around a corner fades smoothly.
- **Reverb**: a thread of its own traces rays from the listener a few times a second. **Parametric** (the default): the reverb times (RT60) in three bands, so a concrete hall sounds unlike a carpeted room, cheaply. **Convolution** (*Reverb type*): the simulated impulse response itself in ambisonics (order 1 to 3), with its early echoes and the directions they come from, decoded for where the listener looks (binaurally on headphones): more CPU and memory. One reverb serves every sound, and a sound in a room lives on while its reverb rings. Out in the open there is none.
- **Reflections per sound**: an event with *Own reflections* above 0 leaves the shared reverb and gets a convolution with its own response: rays traced from where it is to the listener, with the directions the echoes come from. A sound that starts is traced at once, and even a gunshot that is over before that gets its echoes. They follow the event's distance curve, go into the same bus as the reverb (*Reverb*, else Master) and ring on after the sound. They need the acoustic geometry loaded; without it the sound plays in the room's reverb (baked or none).
- Meshes are read on background jobs (the sound keeps the old shape until the new one is there); a moved mesh is built again.

Without any acoustic geometry (open air) there is neither occlusion nor reverb. The geometry heard is that of the world shown in the Game view. The Audio Mixer window shows the state (e.g. "6 boxes, reverb 0.79 / 0.79 / 0.82 s").

## Baked probes and pathing

An **AcousticProbes** entity (Entity → Audio → *Acoustic Probes*) is a box (*size*, *center*, turned and scaled by its Transform) over the rooms and corridors where the listener can be. *Bake* in its inspector places probes over every floor inside it (*spacing* apart, *height* above the floor: where the ears are), simulates from the scene's acoustic geometry and writes the result into `Audio/Acoustics/<scene>.acoustics` (the component keeps it in *data*; baking again overwrites it). It runs on a worker thread with a progress bar and can be cancelled. Turn on what to bake:

- **Reverb**: the reverb at every probe (as long and of the ambisonic order the project's reverb asks for). Where the listener is inside the volume, the reverb comes from the nearest probes: no rays are traced while the game runs, and the geometry does not even have to be there.
- **Pathing**: the shortest paths between the probes (up to *path range* meters). Every 3D sound then also reaches the listener along its path, through a door or around a corner, spatialized from the direction the path arrives from. The paths add what walls take away: a sound in plain sight is heard directly, a sound behind a wall through the door.

*Probes* says where they are placed: *On every floor* (the grid above), *Along the navigation mesh* or *Only placed by hand* (both below).

**Along the navigation mesh.** *On every floor* also puts probes on tables, on roofs and into closed spaces, and a grid can miss a narrow door. With *Along the navigation mesh* they are only where characters can walk ([Navigation](package:me.navigation)): *spacing* apart on open ground, and more in doors, corridors and around corners, so that every place on the mesh reaches a probe in a straight line and the probes lead everywhere one can walk to. That is what paths need: a sound comes out of every room a character can come out of. Bake the navigation mesh first (Window → Tools → Navigation), and both again after the level changed; the inspector says when the mesh is missing or out of date. With several agent types the ground of all of them counts, and where only small ones fit, the probes are lower than *height*. Places nobody walks to but a camera or a sound can be (a balcony, a shaft with a ladder) get a probe by hand.

**Probes placed by hand.** Entity → Audio → *Acoustic Probe* is one probe, at the entity's position. It is baked with the volume it is inside of, next to the others, or, with *Only placed by hand*, instead of them. Use them where a grid over the floors does not do: a window, a balcony, a lift, the middle of a high hall. A small room needs no more than one, which also makes the file smaller. *Radius* (5 m) is how far the probe reaches: it is used where the listener is nearer than that, and where several reach, they are blended by distance. A place no probe reaches gets the traced reverb, if its geometry is loaded. For paths the sound has to be within reach of a probe too, and probes have to see each other: one in every room and one in every door. The Scene view shows the sphere of the selected probe, and with a volume selected all of them and the baked ones (dots).

**Reflections of sounds that never move.** A waterfall, a generator, a radio, a PA horn: turn on *Bake reflections* on its Audio Emitter, and the next *Bake* of the volumes around it works out its echoes at every probe within the event's reach. In the game a sound that plays there (an event with *Own reflections*) gets them from the probes around the listener: no rays, and the acoustic geometry does not have to be loaded. They sound like the traced ones. A sound that is moved more than 10 cm away, or a listener no probe is near, goes back to traced reflections. Every sound adds one bake of the reverb's length and about 5 KB for every probe it reaches (1 s of echoes, ambisonic order 1). Bake again after moving the emitter or raising *Ambisonic order* of the reflections: echoes baked with a lower order are not used.

**Large volumes and streaming maps.** A volume larger than *tile size* (64 m) is baked in tiles: one file, a grid of pieces that reach *tile overlap* (16 m) into each other. The game reads the tiles nearer to the listener than *load distance* (64 m) in the background and lets go of those left behind; the reverb and the paths where the listener is are not interrupted. Paths are found inside one tile, so the overlap is how far beyond a tile's border a sound is still heard around corners. Any value works: a longer load distance for fast vehicles, 0 to keep everything in memory, tile size 0 for one piece. Baking paths takes time and memory with the square of the number of probes, so tiles are also much faster to bake.

On a map with streaming cells one volume can cover the whole map: it belongs to the map's global part, whatever cell its center is in. *Bake* takes the acoustic geometry of every cell, also of those that are not open in the editor (as they were last saved). Volumes baked before tiles existed still work, and load by distance too.

Probes are static: bake again after changing the level. The inspector shows what is baked ("212 probes, reverb + pathing, 3400 KB"), the scene view the selected volume. Baked files go into game builds with the audio (in the map's own package when only that map uses them).

## Settings

Project Settings → Audio (saved in `Audio/audio.project.json`, key `spatializer`; changes apply after *Restart audio*):

- **HRTF (SOFA file)**: `default` is Steam Audio's own HRTF. Or a `.sofa` file under `Audio/` (e.g. `Acoustics/HRTF/Mine.sofa`), e.g. an HRTF measured for a person.
- **Smooth HRTF interpolation**: smoother movement of noisy sounds around the head, for more CPU.
- **Acoustics**: *Simulate acoustics*, the occlusion kind (*Volumetric* with a source radius, or the cheaper *Raycast*), *Reverb from the geometry*, *Reverb level*, rays and bounces, the longest reverb, the *Reverb type* (`reverbType`: `parametric` or `convolution`, with its `ambisonicOrder` 1..3), *Pathing from baked probes* (`pathing`) and its level (`pathingGain`).
- **Reflections per sound** (`reflections`): *Sounds at once* (`reflectionsMaxSounds`, 8), level (`reflectionsGain`), rays from each sound (`reflectionsRays`, 2048), bounces (`reflectionsBounces`, 8), the longest echo (`reflectionsDuration`, 1 s), ambisonic order (`reflectionsOrder`, 1), how often they are traced again (`reflectionsInterval`, 0.1 s) and on how many threads (`reflectionsThreads`, 2). With these defaults a sound costs about 0.1 ms of every 10.7 ms audio block and 7% of a core for tracing ([measurements](https://github.com/kaybenot/multi-engine/blob/main/docs/design/audio-stage4.md)); one whose reflections are baked is not traced ([measurements](https://github.com/kaybenot/multi-engine/blob/main/docs/design/audio-stage5.md)). A project without such events pays nothing.
- **Block size** (Audio page): Steam Audio processes sound in blocks. 512 samples at 48 kHz is about 11 ms of latency.

## Library

The build downloads the Steam Audio 4.8.1 SDK (prebuilt libraries, checked by SHA-256) and copies `phonon.dll` / `libphonon.so` next to the executables. Game builds copy it to the client. The dedicated server has none.
