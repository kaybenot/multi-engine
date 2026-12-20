# Audio engine: voices, cache, control, mixer

Design note and work log for stages 1a–1c of the plan from the architecture audit (November 2026). Package pages: `me.audio` (engine, mixer, C# API) and `me.audio.steamaudio` (spatializer).

The event format (`.audioevent`), the `Spatializer` interface and the game API were kept; every new file field has a default value, so old projects load unchanged.

## 1. What was wrong (checked in the code)

| # | Problem | Solution |
|---|---|---|
| A1 | A file was decoded on the game thread on every one-shot after a pause, with no cache. | `SoundCache`: decoding in the background (since stage 4: `Background` jobs of the shared `JobSystem`), a memory budget, preload (§3). |
| A2 | `maxVoices` counted instances; once it was exceeded a new sound did not start. No priorities and no culling by audibility. | Real and virtual voices, ranking by audibility and priority (§2). |
| A3 | The timeline, parameters and automation were stepped once per game frame. | A control thread with its own 5 ms tick (§4). |
| A4 | `AudioEngine::update()` was called by every client world and by the editor. | `update()` only does what depends on the game frame (positions for the spatializer) and tolerates being called many times (§4). |
| A5 | A flat mixer, the only effect was the snapshot filter. | A bus tree, effects, sends, sidechain, a limiter on Master, meters, mute / solo (§5). |
| A6 | Steam Audio: a reverb effect per voice, stereo input for mono files, no HRTF limit, geometry only from boxes. | Shared reverb, a mono graph, `maxSpatialVoices`, geometry from collision meshes and terrain (§7). |
| A7 | No pause, seek, device choice or handling of a lost device. | §6. |
| A8 | Server-side `Audio.PlayOneShot` with its own list of players. | `ServerNet.SendAround` / `MapInstance::sendRpcAround` in netcode (§8). |
| A9 | A one-shot set by `Audio.Play(entity, event)` played again for anyone who saw the entity later. | `AudioEmitter::playedAt` stamped by the server (§8). |
| A10 | `removeWorld` did not clear playlists, cooldowns or listeners. | It clears everything the engine kept for the world; there is a test. |
| A11 | `last_write_time` every 0.5 s even in a built game; the build copied `Audio/` 1:1. | File checks only with `setHotReload(true)` (the editor); compression in the build (§9). |
| — | **Found along the way:** a single "stray" sample (a click) when a sound started after a pause in the same instance. | The instance group's resampler kept the last sample of the previous sound and released it once the next one was attached. Groups no longer resample at all (`MA_SOUND_FLAG_NO_PITCH`); the instance's pitch is applied to the voices. A test checks for silence to within 1e-9. |

## 2. Instances and voices

An **instance** is the logic of a playing event: timeline, parameters, automation, conditions. A **voice** is an instrument the timeline started; it remembers the engine frame in which its first sample falls. A voice is *real* when it has an `ma_sound` (and its instance a group in the graph); then it is mixed.

Making a voice real at any later moment (`realizeVoice`) skips the sound forward by the time that has passed. That lets one mechanism handle virtual voices, pause, sounds whose file arrives late, `seek()` and starting from a position.

- **Ranking** every tick: audibility = volume × distance attenuation (`AudioEventDesc::gainAt`), key = audibility × 10^((priority − 50) / 25). Event priority 0..100, 50 = neutral, 25 points = 20 dB.
- **Budget** `maxVoices` (audio.project.json) counts mixed voices, not instances. The most audible instances that fit in the budget are real, the rest virtual. What is already playing gets a 25% bonus over something new (hysteresis).
- **Threshold** `virtualBelowDb` (default −60 dB): an instance heard more quietly is virtual regardless of the budget.
- **A one-shot nobody would hear does not start** (`play()` returns 0): out of range, or quieter than everything filling the budget. A loop out of range starts as virtual and decodes nothing.
- **Range**: a new event field `cullDistance` (0 = automatic: `maxDistance` for Linear, 1.5 × `maxDistance` for Inverse, never for None). The Inverse rolloff still holds its level up to `maxDistance`, then fades to zero over the distance to `cullDistance`. `distanceGain()` is unchanged.
- **Hard limit**: the budget is also checked when an `ma_sound` is created (`makeRoom`), so the number of voices never exceeds it, also between ticks.
- **HRTF budget** `maxSpatialVoices` (default 32): this many of the most audible 3D instances go through the spatializer, the rest through the built-in panner.

`AudioStats::voices` are mixed voices, `maxVoices` is their budget (the former `sounds` / "instances" had names opposite to their meaning).

## 3. Sound cache (`SoundCache`)

- Every non-streamed file is decoded once (float 32, the file's channels, the engine's sample rate) and kept. A voice plays it through `ma_audio_buffer_ref`, without a copy.
- Background jobs decode (initially a dedicated loading thread, since stage 4 `Background` jobs of the `JobSystem` pool, several sounds at once); `get()` returns null until the sound is there, and the voice waits (`waiting`) and starts with an offset. Synchronous mode is for tests and offline mixing (`Loading::Sync`; `Auto` = asynchronous with a device, synchronous without one).
- Budget `cacheMb` (default 256): above it, the least recently played sounds that nothing is playing and nothing has pinned are evicted. A sound's length stays known after its samples are evicted (virtual voices need it).
- **Event policy:** `"load": "preload"` (decoded when the engine starts), `"onDemand"` (on first playback, in the background), `"stream"` as before. `"late": "skip"` drops a one-shot that arrived too late (over 50 ms), `"offset"` (default) plays it from where it would be.
- API: `AudioEngine::preload / unload / loaded`, C#: `Audio.Preload / Unload / IsLoaded`.
- Streams are opened by miniaudio's job thread (`MA_SOUND_FLAG_ASYNC`), not by the calling thread.
- The control thread does not touch the asset database: an event's file paths are resolved in `play()` on the calling thread.

## 4. Control independent of the game frame

- One recursive lock protects the engine state. Every 5 ms the **control thread** runs a tick: the timeline with 100 ms of lookahead, parameters, automation, snapshots, voice selection, results from the loading thread. The thread only *tries* to take the lock, so a long call from the game delays the tick but does not block the thread or stopping it.
- The audio thread (the device callback) never takes the lock.
- The engine's clock is mixed frames, not wall time: fades, cooldowns and parameters do not depend on how game frames fall.
- `update()` (once per frame, from any thread) passes positions, geometry and the listener to the spatializer. Without a control thread (`noDevice`) it also runs the tick.
- **Deviation from the plan:** the plan called for a lock-free command queue and a state snapshot. A lock was used instead, because it keeps synchronous API results (`play()` returns 0 during a cooldown, `playing()` is true at once), and the critical sections are short: since nothing decodes or opens files under the lock, `play()` is a few miniaudio calls. The stage's criterion (rhythm at a 500 ms frame) is met.

## 5. Mixer

`Mixer.json` version 3; version 2 loads unchanged.

- **Bus tree:** `"parent"` (empty = Master). `MixerDesc::sanitize()` makes sure the parents form a tree and that sends and sidechains do not form loops.
- **Effects** (`"effects"`, in order, after the fader): `lowpass`, `highpass`, `peak`, `lowShelf`, `highShelf`, `compressor` (with an optional `sidechain`: the bus whose level drives it), `limiter`, `reverb`, `delay`.
- **Sends** (`"sends"`): a copy of the bus output to another bus with a level in dB.
- **Limiter on Master** enabled by default (`"limiter": true`, `"limiterCeilingDb": -0.3`). No lookahead, so it adds no latency; a signal below the threshold passes untouched.
- **Meters**: peak and RMS on every bus, computed on the mix thread, plus a clipping flag and the compressors' gain reduction: `AudioEngine::busInfos()`.
- **Mute / solo / pause** of buses: `setBusMute`, `setBusSolo`, `setBusPaused`.
- **Graph:** the bus group (fader) → a `BusStrip` node (effects, snapshot filter, meter) → the parent's group; a bus with sends or one keying another bus's compressor goes through a splitter. Changing values works in place; changing the shape (buses, effect types, sends) rebuilds the graph, and playing instances come back in the next tick where they would be.
- `setMixerOverride()` lets the editor listen to a mixer that is not saved yet.

## 6. Pause, seek, devices

- `pause(id)`, `setBusPaused(bus)`, `setOwnerPaused(owner)`, `setPaused()` (everything). A paused instance stands still and resumes exactly where it was. `AudioSystem` pauses the world's sounds when the server is paused.
- `seek(id, seconds)` and `PlayParams::startTime`: plays what would sound at that point of the timeline, from the right place in the sound.
- `devices()`, `setDevice(name)`, `audio.project.json: "device"`. Changing the device does not stop what is playing.
- **No device or a lost device:** the engine keeps running silently (the control thread mixes "into nothing" in real time, so `playing()` and timelines behave normally) and checks every 3 s whether a device has appeared.

## 7. Spatialization (Steam Audio)

- **Shared reverb:** one `iplReflectionEffect` per process instead of one per voice. Voices send their signal to a shared buffer, and the engine mixes the result once per block through `Spatializer::processReverb()`, into the `Reverb` bus if the mixer has one, otherwise into Master. The reverb tail continues after the sound and its voice end.
- **Mono graph:** a 3D instance whose sounds are all mono gets a group and a spatializer voice with one channel.
- **Geometry from meshes:** `AcousticGeometry` has a `shape` field: `Box` (as before), `Mesh` (the model's collision mesh, `Library/Imported/<id>.col`) and `Terrain` (the terrain heightfield, `.hcol`, thinned to 96 samples per side). `Spatializer::setGeometry(boxes, meshes)`; Steam Audio rebuilds only the meshes whose `revision` changed.

### Measurement: mix block time

Release, MSVC, `steamaudio_bench`, a closed concrete room of 12 × 5 × 12 m, mono loops around the listener, a 512-sample block (10.67 ms of sound), 600 blocks.

| 3D sounds | Before (commit `a0757dc`) | After, default (32 HRTF + the rest panner) | After, all through HRTF |
|---|---|---|---|
| 64 | 4.08 ms (38% of real time) | 0.82 ms (7.7%) | 1.01 ms (9.4%) |
| 256 | 17.30 ms (162%: the audio thread cannot keep up) | 2.47 ms (23%) | not measured |

"Before" is the tree from before the changes, built with the same benchmark file.

## 8. Network

- `MapInstance::sendRpcAround(position, radius, ...)` and C# `ServerNet.SendAround`: a message to the players whose viewer is within the radius (on the plane, like interest management; radius ≤ 0 = the map's interest radius). `Audio.PlayOneShot` on the server uses it instead of its own player list. The C# ↔ C++ call table is at version 23.
- `AudioEmitter::playedAt`: the server time at which the emitter was last played. The server-side `AudioEmitterClock` stamps it (when the emitter appears and when `sequence` changes). A client that receives the entity later: plays a loop, plays a one-shot from where it would be (if it is still going), and does not play one that has finished. `playedAt == 0` (a client-local entity) plays from the start.

## 9. Game build

- Editor packages take part in the build through `EditorPackage::buildContent` (package ABI 10). `GameBuild` no longer knows anything about the `Audio/` folder: `me.audio` copies it.
- `.wav` (PCM) and `.flac` sounds are written as IMA ADPCM at the project's sample rate: about 1/4 the size of 16-bit PCM, and the game does not resample on load. Measured signal-to-noise ratio for a 440 Hz tone: 46 dB.
- Left unchanged: already compressed files (ogg, mp3), sounds of streamed events, of looping events (an encoded sound can be up to 7 samples longer, so the loop would not be seamless) and of events with `"lossless": true`. Switch: `audio.project.json: "compressInBuilds": false`.
- **Deviation from the plan:** the plan called for Vorbis / Opus and per-map banks. A Vorbis or Opus encoder is a new dependency (libvorbis / libopus); ADPCM is decoded by miniaudio, which is already there, so compression adds no library. Bank containers are not done: they make sense together with the `AssetManager` pack format (stage 4 of the plan).

## 10. Tests

`audio_tests` (256 checks) and `steamaudio_tests` (45), without a sound card.

| Plan criterion | Test | Result |
|---|---|---|
| 500 one-shots per second without decoding in the game frame | `testVoices` | 0 files decoded by the calling thread, 2 in the background |
| The voice budget is never exceeded | `testVoices` | at most 16 of 16 |
| The loudest always play | `testVoices` | no virtual instance is louder than a real one by more than the hysteresis bonus |
| A loop keeps its rhythm at a 500 ms frame | `testTiming` | intervals of 12000 ± 2 frames for 1.5 s without `update()` |
| Meters available from the API | `testMixer` | peak 0.488 for a tone with amplitude 16000 / 32768 |

`testTiming` mixes in real time on its own thread; if that thread stalls for more than 80 ms (a busy machine), the test skips itself and says so.

## 11. GUI (stage 2)

Shared widgets in the editor library (`editor/include/me/editor/`), for any package to use:

| Header | What it provides |
|---|---|
| `Colors.h` | `ui::color(Role)` and `ui::seriesColor(n)`: colors by meaning (playhead, loop, selection, meter, waveform), computed from the theme. The new audio code has not a single `IM_COL32`. |
| `Timeline.h` | `TimelineView`: time ↔ pixels, zoom at the cursor (Ctrl + wheel), panning (middle button), ruler, grid, playhead, snapping to the grid and to edges, scrollbar; `BoxSelect`. |
| `CurveEditor.h` | `ui::curveEditor` (a curve from points), `ui::levelMeter` (RMS, peak, clip light, reduction), `ui::fader` (a fader in dB with a mixing-console scale). |

Windows of the `me.audio` package:

- **Audio Mixer** (`AudioMixerWindow`): channel strips, effects, sends, the bus tree, mute / solo, live meters, a snapshot mode on the same faders with monitoring. The document goes through `AssetDocument` (Ctrl+S, undo); edits are audible before saving (`setMixerOverride`).
- **Audio Designer** (`AudioDesigner`): waveforms on clips (`WaveformCache`: peaks computed on a worker thread and kept in `Library/AudioPeaks/`), a playhead set in the ruler and scrubbing during playback (`seek`), multi-selection and box selection of clips, copy / paste / duplicate, moving between tracks, fade handles, track solo in preview, automation in a lane under the track, a top-down 3D preview, preview playback and error markers in the browser, "Find usages".
- **The event inspector** edits the Designer's document (`AudioDesigner::drawInspector`): one path for saving the file.
- **Audio Profiler** (`AudioProfilerWindow`): charts of mix block time, voices and memory, bus levels over time, a table of playing events, an overlay in the scene view.

Deviations from the plan: the profiler is a window of the `me.audio` package, not a tab of `me.profiler` (that one does not depend on audio, and the profiler has no extension API for packages yet). The animation, actions and profiler timelines do not use `TimelineView` yet (stage 6 of the plan).

Checked in a running editor (background mode, MCP tools `editor_screenshot` / `editor_ui_action`): all three windows draw and respond; the `--self-test undo` autotest confirms undo in the mixer.

## 12. What is missing

- A lock-free command queue (§4) and banks (§9).
- Meters on event tracks: meters are on buses.
- An `AudioWorld` handle instead of `Owner = const void*`: the pointer stayed, but `removeWorld` clears the world's whole state.
- Asynchronous reading of collision meshes for acoustic geometry: the `.col` / `.hcol` file is read on the game thread when the entity first appears (to be moved to `AssetManager`).
- Instanced meshes in Steam Audio: a moved mesh is rebuilt from scratch.
