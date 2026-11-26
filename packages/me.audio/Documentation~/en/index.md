# Audio

Game sound, designed in the editor and kept as a sound project inside the game project. Everything about sound lives in the project's own **`Audio/`** folder, next to `Assets/` and `Scripts/`. Game code does not play files, it plays **audio events** (`.audioevent`). An event is a small timeline: tracks of instruments, parameters game code sets, automation, conditions and a loop region, and around it volume, pitch, randomization, 3D distance and voice limits.

| Where | What happens |
|---|---|
| editor | the `Audio/` folder, the **Audio Designer** window (events as timelines), the event inspector with previews (in 3D too), the **Audio Mixer** window (buses and snapshots), Project Settings → Audio, emitter range circles in the scene view |
| server | plays nothing. It sets the [AudioEmitter](api:AudioEmitter) and [AudioParameters](api:AudioParameters) components, which replicate like any component, and sends one-shots to the players in range ([Audio.PlayOneShot](api:Audio.PlayOneShot)) |
| client | plays the emitters' events, those of [Audio.PlayOneShot](api:Audio.PlayOneShot) / [Audio.Start](api:Audio.Start) and those the server sends, hears through the [AudioListener](api:AudioListener) (or the camera) |
| audio thread | miniaudio decodes and mixes sample-accurately, and 3D sounds go through the spatializer: Steam Audio (package `me.audio.steamaudio`) or the built-in panner |

## The Audio/ folder

The editor creates it the first time a project with this package opens:

```
Audio/
  audio.project.json   sample rate, block size, voice limit, global parameters, spatializer settings (Project Settings → Audio)
  Mixer.json           buses (Master + Music, SFX, Ambience, UI) and snapshots (Audio Mixer window)
  Sources/             sound files: wav, ogg, flac, mp3 (any subfolders)
  Events/              audio events *.audioevent (subfolders = groups in C#)
```

Sounds outside `Audio/` (e.g. in `Assets/`) are in the wrong place: Tools → Check Project Layout says so, and sound files dragged into the editor go to `Audio/Sources` by themselves. Files have a `.meta` with an asset id like everything else, so renaming or moving keeps references working. A game build copies `Audio/` to the client only.

## Audio Designer

Window → **Audio Designer** (or double-click an event). On the left the events of `Audio/Events` with a search field and *New event*. The ▶ button of an event plays it with one click, a warning triangle marks a problem (a missing sound file, a bus that is not in the mixer), and right-click → *Find uses* lists the scenes and prefabs that use it. Drag events from here onto an emitter's field. On the right the open event:

- **Transport**: *Play* / *Stop* (Space) plays what is on screen **from the playhead**. Click or drag in the ruler to move the playhead; while it plays, the sound follows. *Release loop* lets the event leave its loop region and end (like `AudioInstance.Release`). The *3D* button opens a view from above: drag the source around the listener; the circles show full volume and the event's reach.
- **Parameters**: sliders of the event's parameters drive the preview live. The gear: name, range, default and *seek speed* (e.g. engine RPM rises smoothly even when game code sets it in jumps). Next to them sliders of the global parameters.
- **Timeline**: tracks of clips (the instruments). A clip shows the **waveform** of its sound. Drag it to move it (to another track too), its right edge for its length, the handles at its top corners for its **fade in and out**. Drag over empty space to select with a box, Ctrl / Shift + click to add to the selection. Ctrl+C / Ctrl+V / Ctrl+D: copy, paste at the playhead, duplicate; Delete removes. Clips snap to the grid, to each other's edges and to the playhead (Shift: freely). Double-click or drop a sound file to add a clip. The orange bar on the ruler is the **loop region**: drag its ends or its middle.
- **View**: Ctrl + wheel zooms at the cursor, the middle mouse button pans, *Fit* (F) shows the whole event.
- **Track header**: *M* mutes (saved with the event), *S* is solo (for listening only), a volume field, and *A* opens the track's **automation** in a lane under it: curves of volume (dB) or pitch (semitones) against a parameter. Click adds a point, drag moves it, right-click deletes it. A vertical line shows the parameter's value now.
- **Clip**: sounds with a playlist (*Random* with weights and no repeat in a row, *Shuffle*, *Sequential*), start, length (0 = the sound's own), loop, volume and pitch with randomization, **probability** and a **condition** (plays only if a parameter is in a range when the playhead reaches it).
- **Event**: the event's macros: volume and pitch with randomization, *Stream* (music, long ambiences), *Preload*, the bus, 3D (min / max distance, **reach**, rolloff, *Spatial blend*, **HRTF**, air absorption, occlusion), voices (**priority**, max instances, what happens when full, cooldown), fade in and the fade-out when stopped.

Changes stay in the window until saved (**Ctrl+S**); undo and redo work, the window's title shows a star while there are unsaved changes, and the editor asks before they are lost. The Inspector's view of an event shows a preview, a summary and the macros and edits **the same document** as the Designer: an event is written from one place.

### How it plays

Instruments start sample-accurately when the playhead reaches them. With a loop region the playhead jumps from its end back to its start until the event is released or stopped. An instrument reaching past the region's end is cut there (a short fade) and plays again in the next pass. Once released, the current pass plays to its end and the playhead moves on, so a "tail" can follow the region (e.g. an engine winding down). An event without a loop region or looping instruments ends by itself when everything has played.

A car engine, for example: an *Idle* track with a looping sound and volume automation that falls with the `Rpm` parameter, a *High* track whose volume rises, both with pitch automation; game code sets `Rpm`, and the seek speed smooths the changes.

## Parameters

- **Local** ones belong to the event. Game code sets them on a playing instance: `instance.SetParameter("Rpm", 3500)`, or when starting it: `Audio.Start(ev, car, 1f, 1f, ("Rpm", 800f))`. For emitters the server sets them with the [AudioParameters](api:AudioParameters) component (`Audio.SetParameter(entity, "Rpm", 3500)`), which replicates. Up to 8 per entity.
- **Global** ones live in `audio.project.json` (Project Settings → Audio → *Global parameters*), and every event can use them for automation and conditions, e.g. `TimeOfDay`, `Danger`. `Audio.SetGlobalParameter("Danger", 1)` on the client sets them.

## Mixer and snapshots

Window → **Audio Mixer**: `Mixer.json` as a console. Every bus has a channel strip: its name, the bus it plays into, **effects** (filters, EQ bands, compressor, limiter, reverb, delay), **sends** to other buses, *M* (mute) and *S* (solo, for listening only), a **meter** (an RMS bar, a peak line, a clip lamp, the compressor's gain reduction) and a **fader** in dB. Master comes last and has a **limiter** on by default, so many loud sounds at once do not clip.

- **Bus tree**: a bus can play into another bus (e.g. *Footsteps* into *SFX*); the parent's fader acts on everything under it.
- **Ducking**: a compressor on *Music* with *Driven by* = *Dialogue* turns the music down while someone speaks.
- **A shared reverb**: a bus with a *Reverb* effect (Mix = 1) and sends to it from other buses. A bus named `Reverb` also gets the room reverb of Steam Audio.
- **Snapshots**: pick a snapshot in the toolbar and the same faders show what it adds to each bus (0 dB = it leaves the bus alone); below the name you set its low-pass. *Audition* blends it in at the chosen intensity so you hear what you edit. Examples: *Underwater* (everything quieter and muffled), *Pause* (only music and UI remain). Game code: `Audio.StartSnapshot("Underwater")`, `Audio.StopSnapshot("Underwater")`.

What is on screen is heard at once, before it is saved too; **Ctrl+S** writes `Mixer.json`, and undo works. Game code: `Audio.SetBusVolume`, `Audio.SetBusMute`, `Audio.SetBusPaused`.

## Voices, memory and pause

- **Voices.** A project has a budget of mixed voices (Project Settings → Audio → *Max voices*). When more sounds want to play, the engine mixes the ones heard loudest (volume × distance attenuation), weighted by the event's **priority** (0–100; dialogue and music high, footsteps low). The others become **virtual**: their time goes on, nothing is mixed, and when there is room or you come closer they return at the right place. A one-shot nobody would hear (beyond its *reach*, or quieter than everything that plays) does not start at all.
- **Memory.** Files are decoded in the background and kept in a cache with a budget (*Decoded sounds (MB)*). An event with *Preload* is decoded when the engine starts; the others at their first play, without stopping the game (the sound starts a moment later, from where it would be, or not at all with *Skip when late*). From code: `Audio.Preload(AudioEvents.Boss.Roar)`, `Audio.Unload`, `Audio.IsLoaded`.
- **Pause and seek.** `instance.Pause()` / `Resume()`, `instance.Seek(seconds)`, `Audio.SetBusPaused("SFX", true)`. While the server is paused the world's sounds stand still and go on from the same place.
- **Devices.** `Audio.Devices`, `Audio.SetDevice(name)`, `Audio.Device`. Without a device (or after it is unplugged) the engine keeps running silently and plays again by itself when a device appears.

## Audio Profiler

Window → **Audio Profiler**: the audio thread's time per block (the red line is the block's length), mixed and virtual voices, the memory of decoded sounds, bus levels over time and a table of the playing events (state, how many dB it is heard at, distance, priority, voices, bus, timeline position). *Show in the scene* draws every playing 3D sound with its reach in the Scene and Game views.

## Game code

A generator writes the **`AudioEvents`** class with a constant for every event of `Audio/Events` (subfolders are nested classes), so references need not live in components:

```csharp
// Scripts/Client/FootstepSystem.cs: the client plays sounds by itself (nothing goes over the network)
Audio.PlayOneShot(AudioEvents.Player.Footstep, World.Get<Transform>(player).Position);
Audio.PlayOneShot(AudioEvents.UI.Click);                       // no position: 2D
var engine = Audio.Start(AudioEvents.Car.Engine, carEntity);    // follows the entity
engine.SetParameter("Rpm", rpm);                                // every frame: automation and conditions
engine.Release();                                               // leaves the loop region and winds down
engine.Stop();                                                  // or at once, with the event's fade-out

// Scripts/Server/WeaponSystem.cs: the server sends a one-shot to the players within 60 m
Audio.PlayOneShot(AudioEvents.Weapons.Explosion, position);

// Scripts/Server/DoorSystem.cs: an emitter on the entity, every client in range plays it
Audio.Play(door, AudioEvents.Doors.Open);
Audio.SetParameter(generator, "Load", 0.8f);                    // AudioParameters, replicated
Audio.Stop(door);

// client: options menu, game state
Audio.SetBusVolume("Music", 0.5f);
Audio.SetGlobalParameter("Danger", 1f);
Audio.StartSnapshot("Pause");
```

Events as component fields still work (`[AssetType(AssetKind.AudioEvent)] public AssetRef Footstep;`) and can be dragged in the inspector.

Emitters in the scene: Entity → Audio → **Audio Emitter**. *Play on start* plays the event when a client gets the entity: ambiences, campfires, machines. *Finish on destroy* lets its sounds play to their end when the entity goes away (a looping event is released); by default they fade out. The listener is the entity with an **AudioListener** (highest priority); without one you hear from the camera that renders.

The files are JSON, so they read well in git diffs, and the MCP tools `audio_event` (tracks, instruments, parameters and automation too) and `audio_status` let an AI assistant create, change and inspect them.

## Acoustics

Walls, floors and obstacles are entities with the [AcousticGeometry](api:AcousticGeometry) component (Entity → Audio → *Acoustic Geometry*) with a material (concrete, wood, glass, carpet...). Its shape is a box, the **collision mesh of a model** (`Shape = Mesh`: buildings, rocks) or the entity's **terrain** (`Shape = Terrain`). With Steam Audio sounds behind a wall get quieter and lose their highs (occlusion, transmission through the material), and rooms get a reverb worked out from the geometry around the listener. An event can turn this off (*Occlusion*, *Reverb* in its 3D section). Details: [Steam Audio](../../../me.audio.steamaudio/Documentation~/en/index.md).

## Play mode and several clients

In play mode only the client shown in the Game view (the *Client N* switch) is heard. Editor previews are always heard. Leaving play mode silences the clients' sounds.

## Limits of this version

- Automation drives the volume and pitch of tracks. Effects are on the mixer's buses, not on an event's tracks; nested instruments (an event inside an event) are a later stage.
- Meters are on buses, not on an event's tracks.
- A game build writes `.wav` and `.flac` sounds as ADPCM (about a quarter of the size; Project Settings → Audio → *Compress sounds in game builds*). Streamed and looping events and those marked *Lossless in builds* keep their files. There are no banks (one file per map) yet.
- Baked acoustic probes and pathing are a later stage.
