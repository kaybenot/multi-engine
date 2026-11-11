# Audio

Game sound organized like an FMOD Studio project, built into the engine. Everything about sound lives in the project's own **`Audio/`** folder, next to `Assets/` and `Scripts/`. Game code does not play files, it plays **audio events** (`.audioevent`): which sounds and how (randomization, volume, pitch, looping, 3D distance, voice limits).

| Where | What happens |
|---|---|
| editor | the `Audio/` folder, the event inspector with previews (in 3D too), the **Audio Mixer** window, Project Settings → Audio, emitter range circles in the scene view |
| server | plays nothing. It sets the [AudioEmitter](api:AudioEmitter) component ([Audio.Play](api:Audio.Play) / [Audio.Stop](api:Audio.Stop)), which replicates like any component |
| client | plays the emitters' events and those of [Audio.PlayOneShot](api:Audio.PlayOneShot) / [Audio.Start](api:Audio.Start), hears through the [AudioListener](api:AudioListener) (or the camera) |
| audio thread | miniaudio decodes and mixes, and 3D sounds go through the spatializer: Steam Audio (package `me.audio.steamaudio`) or the built-in panner |

## The Audio/ folder

The editor creates it the first time a project with this package opens:

```
Audio/
  audio.project.json   sample rate, block size, voice limit, spatializer settings (Project Settings → Audio)
  Mixer.json           buses: Master + Music, SFX, Ambience, UI (Audio Mixer window)
  Sources/             sound files: wav, ogg, flac, mp3 (any subfolders)
  Events/              audio events *.audioevent
```

Sounds outside `Audio/` (e.g. in `Assets/`) are misplaced: Tools → Check Project Layout says so, and sound files dropped into the editor land in `Audio/Sources` by themselves. Files have `.meta` asset ids like everything else, so renames and moves keep references. Game builds copy `Audio/` to the client only.

## Audio events

Project → Create → **Audio Event** (or right-click a sound → *Create Audio Event*). The event inspector:

- **Sounds** with a playlist: *Random* (weighted, never the same twice in a row), *Shuffle* (each once per round), *Sequential*. Drag files onto the list.
- **Volume and pitch** in dB and semitones, with randomization on every play (footsteps, shots and impacts stop sounding mechanical). Also *Loop*, *Stream* (music, long ambiences) and a **bus** of `Mixer.json`.
- **3D**: min / max distance, the rolloff (*Inverse*: realistic; *Linear*: to silence; *None*), *Spatial blend* (0 = 2D), **HRTF** (binaural, for headphones) or plain panning, air absorption. *3D sound* off = 2D (UI, music).
- **Voices**: max instances (and what happens when full), a cooldown, fade in and fade out.
- **Preview**: Play plays what you are editing. With *3D*, set the direction and distance of the source around you. Changes are heard at once, also in play mode.

The files are JSON (they read well in git diffs), and the `audio_event` MCP tool lets AI assistants create and change them.

## Example

```csharp
// Scripts/Shared/Sounds.cs: events as component fields, dragged in the inspector
[Component]
public partial struct Sounds : IComponent
{
    [AssetType(AssetKind.AudioEvent)] public AssetRef Footstep;
    [AssetType(AssetKind.AudioEvent)] public AssetRef DoorOpen;
    [AssetType(AssetKind.AudioEvent)] public AssetRef Click;
}

// Scripts/Client/FootstepSystem.cs: the client plays sounds itself (nothing goes over the network)
Audio.PlayOneShot(sounds.Footstep, World.Get<Transform>(player).Position);
Audio.PlayOneShot(sounds.Click);                         // no position: 2D
var engine = Audio.Start(car.EngineLoop, carEntity);      // follows the entity
engine.SetPitch(1f + speed / 40f);
engine.Stop();                                            // with the event's fade-out

// Scripts/Server/DoorSystem.cs: the server sets the emitter, every client in range plays it
Audio.Play(door, sounds.DoorOpen);
Audio.Stop(door);

// an options menu (client)
Audio.SetBusVolume("Music", 0.5f);
```

Emitters in scenes: Entity → Audio → **Audio Emitter**. *Play on start* plays the event when a client gets the entity (ambiences, campfires, machines). *Finish on destroy* lets its sounds play to their end when the entity goes away (default: they fade out). The listener is the entity with an **AudioListener** (highest priority). Without one, the drawing camera hears.

## Play mode with several clients

Only the client shown in the Game view (*Client N*) is heard. Editor previews always are. Leaving play mode silences the clients' sounds.

## Limits of this version

- `Audio.PlayOneShot` does nothing on the server. A sound the server triggers is `Audio.Play(entity)`. A player who comes into range later hears a *Play on start* emitter from the beginning, which is right for loops but not for one-shots. Server one-shots through an RPC are the next step.
- Files are decoded when first played (a short hitch for big files). Mark music and long ambiences as *Stream*.
- Next steps: event timelines and parameters (as in FMOD), snapshots, generated `AudioEvents` constants in C#, occlusion, reflections and reverb by Steam Audio, banks in builds.
