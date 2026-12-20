# The audio engine: voices, the sound cache, control, the mixer

Design note and work log of stages 1a-1c of the plan from the architecture audit (November 2026). Package pages:
`me.audio` (the engine, the mixer, the C# API) and `me.audio.steamaudio` (the spatializer).

The `.audioevent` format, the `Spatializer` interface and the game API were kept; every new field of the files has
a default, so old projects read without changes.

**Since then** the audio workstation work ([audio-workstation.md](audio-workstation.md)) changed how an instance is
mixed: one `EventNode` per real instance renders its clips, track chains and spatializer instead of a `ma_sound` per
voice, a sound group per instance and a `VoiceNode` per 3D instance; effects are plugins in chains on tracks, events
and buses (`Mixer.json` version 4); `.audioevent` is version 3. The sections below say where that applies.

## 1. What was wrong (checked in the code)

| # | Problem | Solution |
|---|---|---|
| A1 | Decoding a file on the game thread at every one-shot after a pause, without a cache. | `SoundCache`: decoding in the background (since stage 4: `Background` jobs of the shared `JobSystem`), a memory budget, preloading (§3). |
| A2 | `maxVoices` counted instances; beyond it a new sound did not start. No priorities, no culling by audibility. | Real and virtual voices, ranked by audibility and priority (§2). |
| A3 | Timeline, parameters and automation stepped once per game frame. | A control thread with its own 5 ms tick (§4). |
| A4 | `AudioEngine::update()` called by every client world and by the editor. | `update()` only does what depends on the game's frame (positions for the spatializer) and does not mind being called more than once (§4). |
| A5 | A flat mixer whose only effect was the snapshot filter. | A bus tree, effects, sends, sidechain, a limiter on Master, meters, mute / solo (§5). |
| A6 | Steam Audio: a reverb effect per voice, stereo input for mono files, no HRTF limit, geometry only from boxes. | A shared reverb, a mono graph, `maxSpatialVoices`, geometry from collision meshes and terrain (§7). |
| A7 | No pause, seek, device choice or handling of a lost device. | §6. |
| A8 | Server-side `Audio.PlayOneShot` with its own list of players. | `ServerNet.SendAround` / `MapInstance::sendRpcAround` in netcode (§8). |
| A9 | A one-shot set by `Audio.Play(entity, event)` played again for everyone who saw the entity later. | `AudioEmitter::playedAt` stamped by the server (§8). |
| A10 | `removeWorld` did not clear playlists, cooldowns or listeners. | It clears everything the engine kept for the world; there is a test. |
| A11 | `last_write_time` every 0.5 s in a built game too; the build copied `Audio/` 1:1. | Files are checked only with `setHotReload(true)` (the editor); compression in builds (§9). |
| - | **Found on the way:** a single stray sample (a click) when a sound starts after a pause in the same instance. | The instance group's resampler kept the last sample of the previous sound and let it out when the next one was attached. Groups do not resample any more (`MA_SOUND_FLAG_NO_PITCH`), the instance's pitch is applied to the voices. A test checks the silence to 1e-9. (With `EventNode` there are no instance groups.) |

## 2. Instances and voices

An **instance** is the logic of a playing event: the timeline, parameters, automation, conditions. A **voice** is a
clip the timeline started; it remembers the engine frame its first sample falls on. A voice is *real* when it is
mixed: a slot in its instance's `EventNode` (decoded sounds) or a `ma_sound` playing into that node (streamed
sounds).

Making a voice real at any later moment (`realizeVoice`) seeks the sound by the time that passed. That one mechanism
handles virtual voices, pause, sounds whose file arrives late, `seek()` and starting from a position.

- **Ranking** every tick: audibility = volume x distance attenuation (`AudioEventDesc::gainAt`), key = audibility x
  10^((priority - 50) / 25). An event's priority is 0..100, 50 = neutral, 25 points = 20 dB.
- **Budget** `maxVoices` (audio.project.json) counts mixed voices, not instances. The most audible instances that fit
  in the budget are real, the rest virtual. What plays has a 25% bonus against a newcomer (hysteresis).
- **Threshold** `virtualBelowDb` (default -60 dB): an instance heard more quietly is virtual whatever the budget.
- **A one-shot nobody would hear does not start** (`play()` returns 0): out of range, or quieter than everything that
  fills the budget. A loop out of range starts virtual and decodes nothing.
- **Reach**: the event field `cullDistance` (0 = automatic: `maxDistance` for Linear, 1.5 x `maxDistance` for
  Inverse, never for None). Inverse keeps its level up to `maxDistance`, then fades to zero over the stretch to
  `cullDistance`. `distanceGain()` is unchanged.
- **Hard limit**: the budget is also checked when a voice becomes real (`makeRoom`), so the number of voices never
  exceeds it, between ticks too.
- **HRTF budget** `maxSpatialVoices` (default 32): that many of the most audible 3D instances go through the
  spatializer, the others through the built-in panner.

`AudioStats::voices` are mixed voices, `maxVoices` their budget.

## 3. The sound cache (`SoundCache`)

- Every file that is not streamed is decoded once (float 32, the file's channels, the engine's rate) and kept. A voice
  reads it directly (in its `EventNode`), without a copy.
- Background jobs decode (at first a loader thread of its own, since stage 4 `Background` jobs of the `JobSystem`
  pool, several sounds at once); `get()` returns null until the sound is there, and the voice waits (`waiting`) and
  starts at an offset. Synchronous mode is for tests and offline mixing (`Loading::Sync`; `Auto` = asynchronous with a
  device, synchronous without).
- Budget `cacheMb` (default 256): beyond it the sounds played longest ago that nothing plays or pinned are dropped. A
  sound's length stays known after its samples are dropped (virtual voices need it).
- **An event's policy:** `"load": "preload"` (decoded when the engine starts), `"onDemand"` (at the first play, in the
  background), `"stream"` as before. `"late": "skip"` drops a one-shot that came too late (over 50 ms), `"offset"`
  (default) plays it from where it would be.
- API: `AudioEngine::preload / unload / loaded`, C#: `Audio.Preload / Unload / IsLoaded`.
- Streams are opened by miniaudio's job thread (`MA_SOUND_FLAG_ASYNC`), not by the calling thread.
- The control thread does not touch the asset database: an event's file paths are resolved in `play()` on the calling
  thread.

## 4. Control independent of the game's frames

- One recursive lock guards the engine's state. The **control thread** ticks every 5 ms: the timeline 100 ms ahead,
  parameters, automation, snapshots, voice selection, results of the loader. The thread only *tries* the lock, so a
  long call from the game delays a tick but never blocks the thread or its stopping.
- The audio thread (the device callback) never takes the lock. It talks to each `EventNode` through a lock-free ring
  of commands stamped with engine frames (audio-workstation.md, section 3).
- The engine's clock is the mixed frames, not the wall clock: fades, cooldowns and parameters do not depend on how the
  game's frames fall. The graph is read in pieces of at most 512 frames (`readEngine`), so every node knows the exact
  frame of its processing call.
- `update()` (once a frame, from any thread) hands the spatializer positions, geometry and the listener. Without a
  control thread (`noDevice`) it also ticks.
- **Departure from the plan:** the plan spoke of a lock-free command queue and a state snapshot. The engine keeps a
  lock because it keeps the API's results synchronous (`play()` returns 0 on a cooldown, `playing()` is true at once),
  and its critical sections are short: since nothing decodes or opens files under it, `play()` is a few calls. The
  stage's criterion (the rhythm with a 500 ms frame) is met.

## 5. The mixer

`Mixer.json` version 4 (chains of effect elements, see audio-workstation.md); versions 2 and 3 read without changes
and sound the same.

- **Bus tree:** `"parent"` (empty = Master). `MixerDesc::sanitize()` keeps parents a tree and makes sure sends and
  sidechains close no loop.
- **Effects** (`"chain"`, in order, after the fader): plugins of `me/audio/Plugin.h`; the effects of version 3
  (`lowpass`, `highpass`, `peak`, `lowShelf`, `highShelf`, `compressor` with an optional `sidechain`, `limiter`,
  `reverb`, `delay`) are the built-in plugins `me.<type>` with the same parameters and the same DSP.
- **Sends** (`"sends"`): a copy of the bus's output to another bus at a level in dB. Tracks of events have sends too.
- **Limiter on Master**, on by default (`"limiter": true`, `"limiterCeilingDb": -0.3`). No look-ahead, so no added
  latency; a signal under the threshold passes untouched.
- **Meters**, peak and RMS of every bus, computed in the mixing thread, plus a clip flag and the gain reduction of
  compressors: `AudioEngine::busInfos()`.
- **Mute / solo / pause** of buses: `setBusMute`, `setBusSolo`, `setBusPaused`.
- **Graph:** the bus's group (fader) -> a `BusStrip` node (its chain, the snapshot low-pass, the meter) -> the
  parent's group; a bus with sends or one that keys another bus's compressor goes through a splitter. A change of
  values works in place; a change of shape (buses, plugins of a chain, sends) rebuilds the graph, and playing
  instances come back at the next tick where they would be.
- **Snapshots** set volume, a low-pass and, in version 4, any parameter of a bus's effects.
- `setMixerOverride()` lets the editor hear a mixer that is not saved yet.

## 6. Pause, seek, devices

- `pause(id)`, `setBusPaused(bus)`, `setOwnerPaused(owner)`, `setPaused()` (everything). A paused instance stands
  still and comes back exactly there. `AudioSystem` pauses a world's sounds while the server is paused.
- `seek(id, seconds)` and `PlayParams::startTime`: what would sound at that place of the timeline sounds, from the
  right place of the sound.
- `devices()`, `setDevice(name)`, `audio.project.json: "device"`. Changing the device does not stop what plays.
- **No device, or a lost one:** the engine goes on silently (the control thread mixes "into nothing" in real time, so
  `playing()` and timelines behave normally) and checks every 3 s whether a device appeared.

## 7. Spatialization (Steam Audio)

- **The spatializer is an element** of a 3D event's chain (audio-workstation.md, stage 2): "me.steamaudio" is
  registered by the package, the built-in panner is "me.panner".
- **Shared reverb:** one `iplReflectionEffect` per process instead of one per voice. Voices feed their signal to a
  shared buffer, and the engine mixes the result once per block through `Spatializer::processReverb()`, into the bus
  `Reverb` if the mixer has one, else into Master. The reverb's tail goes on after the sound and its voice ended.
- **Mono graph:** a 3D instance whose sounds are all mono is mixed and spatialized with one channel.
- **Geometry from meshes:** `AcousticGeometry` has a `shape`: `Box` (as before), `Mesh` (a model's collision mesh,
  `Library/Imported/<id>.col`) and `Terrain` (the terrain's height field, `.hcol`, thinned to 96 samples a side).
  `Spatializer::setGeometry(boxes, meshes)`; Steam Audio rebuilds only meshes whose `revision` changed.

### Measured: the time of a mixing block

Release, MSVC, `steamaudio_bench`, a closed concrete room 12 x 5 x 12 m, mono loops around the listener, blocks of 512
samples (10.67 ms of sound), 600 blocks.

| 3D sounds | Before (commit `a0757dc`) | After, default (32 HRTF + the rest panned) | After, everything through HRTF |
|---|---|---|---|
| 64 | 4.08 ms (38% of real time) | 0.82 ms (7.7%) | 1.01 ms (9.4%) |
| 256 | 17.30 ms (162%: the audio thread falls behind) | 2.47 ms (23%) | not measured |

"Before" is the tree before the changes, built with the same benchmark file. With `EventNode` (audio workstation,
stage 2) the default case is 0.54 ms (5.0%).

## 8. The network

- `MapInstance::sendRpcAround(position, radius, ...)` and C# `ServerNet.SendAround`: a message to the players whose
  viewer is within the radius (on the plane, as interest management; radius <= 0 = the map's interest radius).
  `Audio.PlayOneShot` on the server uses it instead of its own list of players. The C# <-> C++ call table has
  version 23.
- `AudioEmitter::playedAt`: the server time the emitter was last played. The server's `AudioEmitterClock` stamps it
  (when the emitter appears and when `sequence` changes). A client that gets the entity later: a loop plays, a
  one-shot plays from where it would be (if it still lasts), a finished one does not play. `playedAt == 0` (a
  client's local entity) plays from the start.

## 9. Game builds

- Editor packages take part in a build through `EditorPackage::buildContent` (package ABI 10). `GameBuild` knows
  nothing about the `Audio/` folder any more: `me.audio` copies it.
- `.wav` (PCM) and `.flac` sounds are written as IMA ADPCM at the project's rate: about 1/4 of 16-bit PCM, and the game
  does not resample while loading. Measured signal to noise for a 440 Hz tone: 46 dB.
- Unchanged: files that are compressed already (ogg, mp3), sounds of streamed events, of looping events (an encoded
  sound may be up to 7 samples longer, so a loop would not be seamless) and of events with `"lossless": true`. Switch:
  `audio.project.json: "compressInBuilds": false`.
- **Departure from the plan:** the plan spoke of Vorbis / Opus and per-map banks. A Vorbis or Opus encoder is a new
  dependency (libvorbis / libopus); miniaudio, which is already there, decodes ADPCM, so the compression adds no
  library. Bank containers are not done: they make sense together with the `AssetManager` package format (stage 4 of
  the plan). The audio workstation plans a Vorbis encoder in the editor for music (audio-workstation.md, D7).

## 10. Tests

`audio_tests` and `steamaudio_tests`, without a sound card.

| Criterion of the plan | Test | Result |
|---|---|---|
| 500 one-shots a second without decoding in the game's frame | `testVoices` | 0 files decoded by the calling thread, 2 in the background |
| The voice budget never exceeded | `testVoices` | at most 16 of 16 |
| The loudest always play | `testVoices` | no virtual instance louder than a real one by more than the hysteresis bonus |
| A loop keeps its rhythm with a 500 ms frame | `testTiming` | intervals of 12000 +- 2 frames over 1.5 s without `update()` |
| Meters available from the API | `testMixer` | peak 0.488 for a tone of amplitude 16000 / 32768 |

`testTiming` mixes in real time on a thread of its own; if that thread stalls for more than 80 ms (a busy machine),
the test skips and says so. The audio workstation added the legacy render test, clip and chain tests
(audio-workstation.md).

## 11. GUI (stage 2)

Shared widgets in the editor library (`editor/include/me/editor/`), for every package:

| Header | What it gives |
|---|---|
| `Colors.h` | `ui::color(Role)` and `ui::seriesColor(n)`: colors by meaning (playhead, loop, selection, meter, waveform), computed from the theme. |
| `Timeline.h` | `TimelineView`: time <-> pixels, zoom at the cursor (Ctrl + wheel), panning (middle button), a ruler, a grid, the playhead, snapping to the grid and to edges, a scrollbar; `BoxSelect`. |
| `CurveEditor.h` | `ui::curveEditor` (a curve of points), `ui::levelMeter` (RMS, peak, clip lamp, reduction), `ui::fader` (a fader in dB with a console's scale). |
| `Controls.h` | `ui::knob`, `ui::valueSlider`: values with units and scales (audio workstation, stage 1). |

The windows of `me.audio` (the Audio Designer's layout is described in audio-workstation.md, section 10):

- **Audio Mixer** (`AudioMixerWindow`): channel strips, effect chains, sends, the bus tree, mute / solo, live meters,
  a snapshot mode on the same faders with audition. A document through `AssetDocument` (Ctrl+S, undo); an edit is
  heard before it is saved (`setMixerOverride`).
- **Audio Designer** (`AudioDesigner`): waveforms on clips (`WaveformCache`: peaks computed on a worker thread and
  kept in `Library/AudioPeaks/`), the playhead set in the ruler and moved while it plays (`seek`), selecting several
  clips and with a box, copy / paste / duplicate, moving between tracks, fade handles, solo of tracks in the preview,
  automation in a lane under a track, a 3D preview from above, audition and problem marks in the browser, "Find uses".
- **The event Inspector** edits the Designer's document (`AudioDesigner::drawInspector`): one place an event is
  written from.
- **Audio Profiler** (`AudioProfilerWindow`): graphs of the mixing block's time, voices and memory, bus levels over
  time, a table of playing events, an overlay in the scene view.

Departures from the plan: the profiler is a window of `me.audio`, not a tab of `me.profiler` (which does not depend
on audio and has no extension API for packages yet). The timelines of animation, actions and the profiler do not use
`TimelineView` yet (stage 6 of the plan).

Checked in the running editor (background mode, MCP tools `editor_screenshot` / `editor_ui_action`): all three
windows draw and respond; the `--self-test undo` self-test confirms undo in the mixer.

## 12. What is not there

- A lock-free command queue of the engine's API (§4) and banks (§9).
- An `AudioWorld` handle instead of `Owner = const void*`: the pointer stayed, but `removeWorld` clears all of a
  world's state.
- Asynchronous reading of collision meshes for acoustic geometry: the `.col` / `.hcol` file is read on the game thread
  when the entity first appears (to move to the `AssetManager`).
- Instanced meshes in Steam Audio: a moved mesh is built again.
- (Meters on an event's tracks came with the audio workstation, in the Designer's preview.)
