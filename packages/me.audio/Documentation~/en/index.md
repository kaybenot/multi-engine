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

Window → **Audio Designer** (or double-click an event). On the left the events of `Audio/Events` with a search field and *New event*; drag them from here onto an emitter's field. On the right the open event:

- **Transport**: *Play* / *Stop* (Space) plays what is on screen, *Release loop* lets the event leave its loop region and end (like `AudioInstance.Release`). With *3D* you set the direction and distance of the source around you. *Snap* moves instruments in steps of 0.05 s (Shift = freely).
- **Parameters**: sliders of the event's parameters drive the preview live. The gear: name, range, default and *seek speed* (e.g. engine RPM rises smoothly even when game code sets it in jumps). Next to them sliders of the global parameters.
- **Timeline**: tracks of instruments. Drag an instrument to move it, its right edge to set a length; double-click or drop a sound file to add one; right-click: *Duplicate*, *Length of the sound*, *Delete* (the Delete key too). The orange bar on the ruler is the **loop region**: drag its ends or its middle. The red playhead shows where the preview is.
- **Instrument**: sounds with a playlist (*Random* with weights and no repeat in a row, *Shuffle*, *Sequential*), start, length (0 = the sound's own), loop, volume and pitch with randomization, fade in and out, **probability** and a **condition** (plays only if a parameter is in a range when the playhead reaches it).
- **Track**: name, volume, mute and **automation**: curves of volume (dB) or pitch (semitones) against a parameter. Click adds a point, drag moves it, right-click deletes it. A vertical line shows the parameter's value now.
- **Event**: the event's macros: volume and pitch with randomization, *Stream* (music, long ambiences), the bus, 3D (min / max distance, rolloff, *Spatial blend*, **HRTF**, air absorption, occlusion), voices (max instances, what happens when full, cooldown), fade in and the fade-out when stopped.

Every change is saved at once. A simple event (one track, one instrument at 0 s) can also be edited in the inspector, without opening the window.

### How it plays

Instruments start sample-accurately when the playhead reaches them. With a loop region the playhead jumps from its end back to its start until the event is released or stopped. An instrument reaching past the region's end is cut there (a short fade) and plays again in the next pass. Once released, the current pass plays to its end and the playhead moves on, so a "tail" can follow the region (e.g. an engine winding down). An event without a loop region or looping instruments ends by itself when everything has played.

A car engine, for example: an *Idle* track with a looping sound and volume automation that falls with the `Rpm` parameter, a *High* track whose volume rises, both with pitch automation; game code sets `Rpm`, and the seek speed smooths the changes.

## Parameters

- **Local** ones belong to the event. Game code sets them on a playing instance: `instance.SetParameter("Rpm", 3500)`, or when starting it: `Audio.Start(ev, car, 1f, 1f, ("Rpm", 800f))`. For emitters the server sets them with the [AudioParameters](api:AudioParameters) component (`Audio.SetParameter(entity, "Rpm", 3500)`), which replicates. Up to 8 per entity.
- **Global** ones live in `audio.project.json` (Project Settings → Audio → *Global parameters*), and every event can use them for automation and conditions, e.g. `TimeOfDay`, `Danger`. `Audio.SetGlobalParameter("Danger", 1)` on the client sets them.

## Mixer and snapshots

Window → **Audio Mixer**: the audio engine's state, the volumes of the buses of `Mixer.json`, and **snapshots**. A snapshot blends changes of buses (volume in dB and a lowpass filter) into the mixer with fade-in and fade-out times, e.g. *Underwater* (everything quieter and muffled) or *Pause* (only music and UI remain). The ▶ button of a snapshot turns it on in the editor so you hear what it does. Several snapshots at once add up. Game code: `Audio.StartSnapshot("Underwater")`, `Audio.StopSnapshot("Underwater")`.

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

Walls, floors and obstacles are entities with the [AcousticGeometry](api:AcousticGeometry) component (Entity → Audio → *Acoustic Geometry*): a box with a material (concrete, wood, glass, carpet...). With Steam Audio sounds behind a wall get quieter and lose their highs (occlusion, transmission through the material), and rooms get a reverb worked out from the geometry around the listener. An event can turn this off (*Occlusion*, *Reverb* in its 3D section). Details: [Steam Audio](../../../me.audio.steamaudio/Documentation~/en/index.md).

## Play mode and several clients

In play mode only the client shown in the Game view (the *Client N* switch) is heard. Editor previews are always heard. Leaving play mode silences the clients' sounds.

## Limits of this version

- Files are decoded when first played (a short pause for large files). Mark music and long ambiences as *Stream*.
- Automation drives the volume and pitch of tracks. Effects on tracks (filters, reverb) and nested instruments (an event inside an event) are a later stage, like banks in builds.
- Acoustic geometry is boxes. Model meshes, baked probes and pathing are a later stage.
