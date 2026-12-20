# Audio workstation: effects, modulation, clip editing, music, adaptive music

Design note and work log of turning `me.audio` from an event editor into a complete tool for designing game sound
and composing game music inside the editor: effect chains with a public plugin API, modulation of every property,
clip editing, tempo and notes, instruments, adaptive music, freezing and export, and a new Audio Designer.

Measurements: [audio-workstation-benchmark.md](audio-workstation-benchmark.md). The engine as it was before this
work: [audio-engine.md](audio-engine.md).

Status: **stage 0** (survey, design, benchmark, reference render) done. The sections below are the plan as
decided in stage 0; "Changes during implementation" at the end records where later stages depart from it.

## 1. Where we start (checked in the code, commit `1e77e7f`)

The description in the task matches the code. Details that matter for the design:

- **Every real voice is a `ma_sound`** (one miniaudio engine node with its own resampler, fader and volume),
  playing into a **sound group per real instance** (`MA_SOUND_FLAG_NO_PITCH`: groups never resample, the instance's
  pitch is multiplied into each voice). A 3D instance adds a `VoiceNode` (the `SpatialVoice`, mono or stereo in,
  stereo out) between its group and its bus. A bus is a group (fader) + a `StripNode` (`BusStrip`) + an optional
  splitter for sends and sidechains.
- **Volume, pitch, fades.** Track volume, automation and pitch are applied once per control tick with
  `ma_sound_set_volume` / `ma_sound_set_pitch`. miniaudio applies them from the next processed frame with no
  smoothing (`volumeSmoothTimeInPCMFrames` = 0), so a moving parameter gives small steps every 5-10 ms. Fades use
  miniaudio's linear fader and only one fade runs at a time (a fade-out waits for the fade-in to end). Pitch
  resampling is linear interpolation without a low-pass filter (`lpfOrder = 0` in miniaudio 0.11.26).
- **Scheduling.** The control thread looks 100 ms ahead every 5 ms and starts voices at an exact engine frame
  (`ma_sound_set_start_time_in_pcm_frames`). Making a voice real later seeks into the sound by the time that
  passed (`realizeVoice`): virtual voices, pause, late files and `seek` share that one mechanism, and the new design
  keeps it.
- **Bus effects** are a closed `enum EffectType` with one struct of all fields (`EffectDesc`); `BusStrip` fixes the
  kinds of effects when it is made (`kMaxEffects = 16`). Filter coefficients jump once per block (no ramp).
- **Randomness** comes from one `std::mt19937` seeded from `std::random_device`. Stage 0 added
  `StartOptions::seed` so tests and offline renders are repeatable (no change to what plays when it is 0).
- **The engine is a singleton** (`AudioEngine::instance()`). Offline rendering for export cannot use it while the
  editor plays through it (decision D12).
- `docs/design/audio-engine.md` is still in Polish; it is translated when stage 1 updates it.

## 2. Decisions and changes to the plan

| # | Question | Decision |
|---|---|---|
| D1 | Graph: a chain as a node, or processing inside one node per instance? | **One node per real instance (`EventNode`)** that renders the whole event: its voices, track chains and meters, the event chain with the fader and spatializer element. No group per instance, no `ma_sound` per voice. Details in section 3. |
| D2 | Parameters and notes to the audio thread | **Single-producer / single-consumer rings** per node (control thread writes, audio thread reads at the start of a block), commands carry absolute engine frames. Values change per block with a linear ramp. Nothing on the audio thread allocates, locks or waits. |
| D3 | Notes against the 5 ms tick and 100 ms look-ahead | **Same as clips**: the control thread schedules note-on / note-off with absolute frames inside the look-ahead window; the instrument receives them with a sample offset inside its block. Transitions that cut notes send a note-off at the jump frame. |
| D4 | Packages | **Confirmed**: `me.audio` (engine, plugin API, chains, built-in effects and modulators, clip editing, tempo, sections, transitions, the instrument API and note data, Designer / Mixer / Profiler), **`me.audio.music`** (sampler, synthesizer, piano roll, step sequencer, MIDI / SFZ / SF2 import), `me.audio.steamaudio` (registers its spatializer element and shared reverb through the registry). |
| D5 | Naming: clip vs instrument | The timeline item is renamed **`AudioClip`** (`using AudioInstrument = AudioClip;` stays for old code; the track's list is `clips`). "Instrument" means only a plugin that turns notes into sound. JSON v3 writes `"clips"`, v2's `"instruments"` is still read. |
| D6 | Latency compensation | Effects report latency. **Inside an event** the tracks are aligned (the node delays tracks with less latency; delay lines are allocated when the instance becomes real). Between buses there is no compensation; the Mixer shows each bus's latency. Only look-ahead limiting and the pitch shifter have latency. |
| D7 | Music compression in builds | ADPCM stays for effects. For music and baked tracks: **Vorbis** encoded by libvorbis + libogg (BSD-3-Clause) in the **editor library only** (encoding happens at build time); the game decodes with stb_vorbis, which miniaudio already contains. Measured in stage 7. |
| D8 | Time stretching and pitch shifting | **Signalsmith Stretch** (MIT, header-only C++) for offline clip stretching (cached in `Library/AudioStretch/`, baked into builds) and the real-time pitch shifter effect. License and quality checked in stage 5 before it goes in. |
| D9 | FFT | The FFT of Signalsmith's DSP headers (MIT) once D8 is in; until then (stage 3: spectrum analyzer, convolution reverb) **an own radix-2 real FFT** (small, no dependency). |
| D10 | SoundFont / SFZ / MIDI | SF2 through **TinySoundFont** (MIT, one header) used as a parser at import; SFZ and Standard MIDI Files with **own parsers** (small text / binary formats). Live MIDI input needs a system API (WinMM / ALSA): last step of stage 6 or an open issue. |
| D11 | Allocation counter | Debug builds on Windows count allocations made by the mixing thread with a CRT allocation hook (`_CrtSetAllocHook`), which sees every module that shares the debug CRT; `me.audio` marks the mixing call with a thread-local flag (`audio::detail::mixing()`). Other platforms skip the check. |
| D12 | Offline render (export, freezing, `audio_render`, build baking) | `AudioEngine` gets **offline instances** (`AudioEngine::createOffline(...)`: no device, own cache, own mixer copy, deterministic seed), used by the editor next to the singleton that plays. The spatializer element renders through the panner offline unless the spatializer reports that it can run a second context. |
| D13 | Effects written in C# | Gated by measurement in stage 8 (worst block under GC pressure); designed so a late managed block passes the signal dry and counts a miss in the Profiler. |
| D14 | Lock-free command queue in the engine | Out of scope (as the task says). The control side keeps its lock; only the new audio-thread paths are lock-free. |

## 3. The event graph (D1)

### Why one node per instance

Measured in stage 0 (`audio_bench`, benchmark doc): the built-in panner's extra node per 3D instance costs about as
much as the voice itself, and each bus with a chain costs a group + a node. A chain per track as graph nodes would
add a group and a node per track per instance, and every change of a chain's shape would mean rebuilding the graph
while it plays. Rendering the event inside one node instead:

- costs nothing for what an event does not use (no chain: no buffer, no loop over effects);
- makes every per-sample feature possible: clip offsets, reverse, fade curves, crossfades, sample-accurate
  transitions, automation ramps, notes with offsets inside a block;
- lets the node swap a chain with a short crossfade without touching the graph;
- replaces today's `ma_sound` + group (+ `VoiceNode`) per instance by one node, so the event without effects is
  expected to cost the same or less.

### Inside an `EventNode`

```
 clip voices ─┐                                          ┌─> output 0: the event's bus
 (offset,     ├─> track: gain/pan ramp ─> [track chain] ─┤
  reverse,    │       meter, sends ──────────────────────┼─> output k: send target bus k
  fades,      │                                          │
  pitch)      │   sum of tracks ─> [event chain: ... Fader ... Spatializer ...] ─> output 0
 instrument ──┘
 (notes)
```

- **Voices** read decoded sound data (`SoundCache`) directly: offset, loop, reverse (reads backwards), linear
  interpolation for pitch (the same as miniaudio's, see section 1), per-sample gain curves for fades and
  crossfades. Streamed sounds read a `ma_resource_manager_data_source` opened on the control thread (miniaudio's
  job thread decodes its pages; reading it is safe on the audio thread, which is what `ma_sound` does today).
- **Commands** (start voice at frame F with data, offset, rate, gain and fades; stop at frame F with a fade; set
  ramp targets; note on / off; swap chain) come through a fixed-size ring. A voice slot is returned to the control
  thread through a second ring when it ends, and only then does the control side drop its reference to the sound
  data. Chains replaced while playing go back the same way to be freed on the control thread.
- **Time**: the node reads the node graph's time at the start of each processing call (the first frame of the
  chunk), so commands land on exact frames whatever chunk size miniaudio uses.
- **Outputs**: output 0 goes to the event's bus; tracks with sends get one more output per target bus (output
  buses are fixed when the node is made; a change of sends makes the instance real again, as a change of bus does
  today).
- **Channels**: up to the spatializer element a chain runs mono when every source of the event is mono (as the
  mono graph does today), else stereo; after it, stereo. An effect declares the layouts it supports; an effect that
  needs stereo makes the chain stereo from where it sits.
- **Virtual instances** have no node: nothing is processed. When an instance becomes real again, its chains start
  from a clean state (`reset()`), and the node fades in over 10 ms as today.
- **Tails**: an instance lives on while any element of its chains reports a tail (reverb, delay), up to the
  longest reported tail plus a limit (`maxTail`, default 10 s). This generalizes `SpatialVoice::ringing()`.
- **Pool**: `EventNode`s with their scratch buffers are kept in a pool by channel layout and output count, so a
  one-shot that starts takes a ready node; nothing is allocated by the audio thread at any time.

### Buses

`BusStrip` is rewritten on the same `EffectChain` (any number and kind of elements, no fixed list); the nine
current effects are built-in plugins with the same JSON names. The snapshot low-pass becomes an implicit element at
the end. Snapshots can target **any parameter of a bus effect** (`"params": {"<element id>.<param id>": value}`)
next to volume and low-pass.

## 4. The plugin API (`me/audio/Plugin.h`, in the SDK)

One registry for three kinds, checked against `kAudioPluginAbi` (an integer the header defines and the registry
compares, as the package ABI is compared):

```cpp
namespace me::audio {
enum class PluginKind : uint8_t { Effect, Instrument, Modulator };
enum class ParamScale : uint8_t { Linear, Log, Decibel };
enum class ParamType : uint8_t { Float, Toggle, Choice };

struct ParamInfo {
    const char* id;          // stable: "frequency"
    const char* name;        // English UI text: "Frequency" (translated like every UI text)
    const char* unit;        // "Hz", "dB", "ms", "%", ""
    float min, max, defaultValue;
    ParamScale scale = ParamScale::Linear;
    ParamType type = ParamType::Float;
    const char* const* choices = nullptr;  // ParamType::Choice
    int choiceCount = 0;
    bool modulatable = true;
    float smoothingSeconds = 0.02f;
    const char* group = nullptr;           // panel grouping
};

struct PluginInfo {
    const char* id;           // "me.compressor", "com.studio.myfx"
    const char* name;
    const char* category;     // "Dynamics", "Space", ...
    uint32_t version;
    PluginKind kind;
    uint32_t flags;           // HasTail, HasLatency, Sidechain, Spatial, Mono, Stereo
    const ParamInfo* params;
    int paramCount;
};

struct Transport { double tempo; double beat; double bar; int beatsPerBar; bool playing; };
struct NoteEvent { uint32_t offset; uint8_t key, velocity; bool on; uint16_t channel; };

struct ProcessContext {
    const float* const* in; float* const* out;     // planar, `channels` each
    uint32_t frames, channels;
    const float* const* params;                    // per parameter: `frames` ramped values, or a pointer to one
    const uint8_t* paramIsBlock;                   //   value held for the block (cheap when nothing moves)
    const float* const* sidechain;                 // null if none
    const Transport* transport;
    const NoteEvent* notes; uint32_t noteCount;    // instruments
    const SpatialParams* spatial;                  // spatial effects
    SharedReverb* reverb;                          // spatial effects
};

class AudioEffect {                                // also the base of instruments (no input)
public:
    virtual ~AudioEffect() = default;
    virtual void prepare(uint32_t sampleRate, uint32_t maxFrames, uint32_t channels) = 0;  // control thread
    virtual void reset() = 0;                                                          // control thread
    virtual void process(const ProcessContext& c) = 0;                                 // audio thread
    virtual uint32_t tailFrames() const { return 0; }
    virtual uint32_t latencyFrames() const { return 0; }
    virtual bool saveState(nlohmann::json& out) const { return false; }   // non-modulatable state (IR file, sample map)
    virtual bool loadState(const nlohmann::json& in) { return true; }     // control thread
};

struct PluginFactory {
    const PluginInfo* info;
    std::unique_ptr<AudioEffect> (*create)();
};
bool registerPlugin(const PluginFactory& factory, uint32_t abi = kAudioPluginAbi);
void unregisterPlugin(const char* id);
}
```

- A package registers its plugins in its constructor and unregisters them in its destructor; the editor part of a
  package may register a **custom panel** (ImGui) for a plugin id, else the generic panel built from `ParamInfo`
  is used. From the same info the editor builds automation lanes, JSON and the MCP description.
- **Missing plugins** (package disabled or absent): the chain element stays in the document with its id, params and
  state untouched, passes audio through, and is drawn as "missing" with the plugin id. Saving writes it back as it
  was read.
- **Faulty plugins**: after each `process()` the chain checks the output for NaN / Inf (one pass, vectorizable);
  a faulty element is muted with a short fade, marked, and logged once (through a ring the control thread drains:
  the audio thread never logs).
- **Spatializers** are effects with the `Spatial` flag; the built-in panner and Steam Audio register through this
  registry. `maxSpatialVoices` and the fallback to the panner stay: when the budget is used, a spatial element of
  a lower-ranked instance runs the panner. The old `Spatializer` interface remains the internal layer of
  `me.audio.steamaudio` for its shared reverb and acoustics.
- **Parameters on the audio thread** arrive as ramps for one block; a parameter that did not change is passed as
  one value (most of the time), so a plugin that only reads `params[i][0]` stays correct.

## 5. Modulation (stage 4)

Every modulatable property has a base value and any number of sources, summed in the property's natural unit
(dB, semitones, octaves for frequencies, normalized for the rest) and clamped to its range:

| Source | Evaluated | Notes |
|---|---|---|
| Curve against a parameter (local, global, built-in) | control thread, per tick | generalizes `AutomationCurve`; segments linear, smooth or step |
| Automation in time | audio thread, per block, from the instance's timeline position | loops with the loop region / sections |
| LFO (Hz or synced to tempo) | audio thread | shape, rate, phase, depth (itself modulatable) |
| AHDSR envelope | audio thread | from the event's start or release |
| Random (drawn at start) | control thread, once | generalizes `volumeRandomDb` / `pitchRandomSemitones` |
| Level follower of a track or bus | audio thread | sidechain as a source for any property |

Addresses are resolved once when the instance starts (`owner id + param id` to an index), never by name while
playing. Ids are short and stable in the file (`"t1"`, `"c4"`, `"fx2"`); removing a target marks the modulation
as orphaned (shown in the UI, kept in the file until removed).

**Event parameters** get kinds: continuous (today), discrete (integers) and labeled (`"State": ["Explore",
"Combat", "Boss"]`, constants in the generated C# class). **Built-in parameters** for positioned instances, set
by the engine every tick: `Distance`, `Direction`, `Elevation`, `Speed`, `Occlusion` (when the spatializer reports
it).

## 6. Clips (stage 1)

`AudioClip` gains `offset` (seconds into the sound), `reverse`, `gainDb` (clip gain, separate from `volumeDb` for
compatibility), `fadeInCurve` / `fadeOutCurve` (`linear`, `equalPower`, `exponential`, `sCurve`), a clip loop
(length beyond the sound repeats it), `normalize` (as gain, to peak or LUFS) and `stretch` (stage 5). Overlapping
clips on one track crossfade over the overlap with the clips' curves. Markers in the sound (loop and slice points)
live in the sound's `.meta`. "Render to new file" writes `Audio/Sources/<name>.wav`.

## 7. Tempo, sections, transitions (stage 5)

- `tempo` (BPM), `meter` (`[4, 4]`), tempo / meter changes at markers; a timeline in seconds stays as today when
  there is no tempo.
- `markers` (named points) and `sections` (named ranges, each with its own loop); `loopRegion` of v2 is read as
  one section named "Loop".
- `transitions`: from (section or any) → to (marker or section), condition (parameter range or label, or only on
  request from code), quantization (now, beat, bar, section end, next marker), how (cut with a short fade,
  crossfade of a given length, let ring). The control thread computes the target frame; if it is closer than one
  block plus a tick, the next quantization point is used.
- Layers (track conditions checked at bar lines), stingers (an event started on another instance's next beat or
  bar), the music clock for game code (`AudioBeat`, `AudioBar`, `AudioMarker`, `AudioSectionChanged` with the exact
  audio time and the device latency).

## 8. Instruments and notes (stage 6, `me.audio.music`)

Instrument tracks: an instrument plugin + note clips + a chain. A **pattern** (notes: key, start and length in
beats, velocity) is shared data: clips refer to it, "Make unique" splits it. Sampler (zones, round robin, drum kit
mode with choke groups, SFZ subset, SF2), subtractive synthesizer (PolyBLEP oscillators, filter, envelopes, LFOs,
modulation matrix, unison, glide, mono / poly), voice limits with stealing, presets as `Audio/Instruments/
*.audioinstrument`; effect chain presets as `Audio/Presets/*.audiofx`. Piano roll and step sequencer in the
Designer's bottom panel; MIDI import / export.

## 9. Formats

All files stay JSON; missing keys keep defaults; old versions are read.

**`.audioevent` v3** (excerpt):

```json
{
  "version": 3,
  "tempo": 120, "meter": [4, 4],
  "tracks": [
    {"id": "t1", "name": "Steps", "kind": "audio", "volumeDb": 0, "pan": 0,
     "clips": [{"id": "c1", "start": 0, "length": 0.4, "offset": 0.05, "reverse": false, "gainDb": 0,
                "fadeIn": 0.01, "fadeInCurve": "linear", "fadeOut": 0.1, "fadeOutCurve": "equalPower",
                "sounds": ["…"], "playlist": "random"}],
     "chain": [{"id": "fx1", "plugin": "me.eq", "bypass": false, "params": {"band1.gain": -3}}],
     "sends": [{"bus": "Reverb", "levelDb": -12}]},
    {"id": "t2", "name": "Bass", "kind": "instrument",
     "instrument": {"plugin": "me.synth", "params": {}, "state": {}},
     "clips": [{"id": "c2", "start": 0, "length": 4, "pattern": "p1"}]}
  ],
  "patterns": [{"id": "p1", "length": 4, "notes": [[36, 0, 0.5, 100]]}],
  "chain": [{"id": "fx2", "plugin": "me.fader"}, {"id": "fx3", "plugin": "me.spatializer", "params": {"hrtf": 1}}],
  "modulations": [{"target": "fx1.band1.gain", "source": {"kind": "parameter", "name": "Distance"},
                   "points": [[0, 0], [30, -12]]}],
  "markers": [], "sections": [], "transitions": [],
  "parameters": [{"name": "State", "kind": "labeled", "labels": ["Explore", "Combat"]}]
}
```

A v2 file is read as: tracks of kind `audio` with ids `t1..`, `instruments` as `clips` with ids, `automation` as
modulations of the track's volume / pitch, `loopRegion` as one section, the 3D fields as the settings of an
implicit spatializer element at the end of the event chain. Writing v3 keeps those defaults implicit, so a v2
event that is opened and saved without changes still means the same.

**`Mixer.json` v4**: bus `effects` become chain elements `{"id", "plugin", "bypass", "params", "state"}`
(`"type": "lowpass"` of v3 maps to `"plugin": "me.lowpass"` with the same parameter names); snapshots gain
`"params"`. v2 and v3 are read.

**`.audioinstrument`**: `{"version": 1, "plugin": "me.sampler", "params": {}, "state": {"zones": [...]}}`.
**`.audiofx`**: `{"version": 1, "chain": [ ...elements... ]}`. **Sound `.meta`**: `"audio": {"markers": [...],
"slices": [...], "tempo": 0}`.

## 10. The Designer's layout (stage 1, kept in all stages)

Current windows before the change (background editor, stage 0): `docs/design/audio-workstation/before-*.png`.

```
┌─────────────────────────────────────────────────────────────────────────────────────────────┐
│ ▶ ■ ⟲  12.3.2 | 0:06.25   ♩120  4/4   snap: 1/16 ▾  metronome   [select|draw|knife|mute]  ⊕⊖ │  toolbar
├──────────────┬───────────────────────────────────────────────────────────┬──────────────────┤
│ Browser      │ parameters: Speed ▬▬▬●▬▬  State [Explore ▾]  Distance ▬●▬▬ │ Inspector        │
│ [Events|     ├──────────────┬────────────────────────────────────────────┤ (selection:      │
│  Sounds|     │ ▣ Steps  M S │ ▕▔▔clip▔▔▔▏   ▕▔▔clip▔▔▏                  │  clip, track,    │
│  Instruments|│   ◐ -3 dB ▮▮ │                                            │  event, param)   │
│  Effects|    │ ♪ Bass   M S │ ▕▔pattern▔▏▕▔pattern▔▏                     │                  │
│  Presets]    │   ◐  0 dB ▮▮ │                                            │                  │
│ search…      │ ★ Master     │ automation lanes …                         │                  │
│              ├──────────────┴────────────────────────────────────────────┤                  │
│              │ [Clip | Notes | Effects | Modulation]                      │                  │
│              │  EQ ▸ Compressor ▸ Delay ▸ (+)   each: bypass, preset, I/O │                  │
└──────────────┴───────────────────────────────────────────────────────────┴──────────────────┘
```

Panels dock inside the Designer and remember their sizes. Track headers: name, color (theme series), kind icon,
mute, solo, arm, fader, pan, meter, chain shortcut; resizable heights, groups. Shared controls (knob, slider with
unit, typed values, double click = default, Shift = fine, wheel; base and modulated value drawn; right click:
"Add automation", "Drive by parameter…", "Add modulator", "Remove modulation") go into the editor library
(`me/editor/Widgets.h`). Templates for a new event: one-shot, loop / ambience, music (tempo), adaptive music
(sections). A shortcuts window lists every shortcut.

## 11. Stages

| Stage | Content | State |
|---|---|---|
| 0 | Survey, this design, `audio_bench` baseline, legacy reference render, screenshots | done |
| 1 | New Designer layout, shared controls, templates, shortcuts; `EventNode` renderer; clip editing (offset, slip, cut, clip loop, reverse, gain, normalize, fade curves, crossfade, clip editor, render to file) | done |
| 2 | Plugin API, registry, `EffectChain` on track / event / bus, `BusStrip` on chains, the nine effects as plugins, sends from tracks, tails, latency, missing / faulty elements, allocation counter, spatializer and fader as elements, Effects panel, sample effect package | done |
| 3 | The full effect set with tests and presets, custom panels, spectrum and loudness meters, snapshots of any effect parameter | done |
| 4 | Modulation: ids and addresses, curves, time automation, modulators, parameter kinds, built-in parameters, UI | done |
| 5 | Tempo, sections, transitions, music clock, stingers, music player, clip stretching | done |
| 6 | `me.audio.music`: instruments, patterns, sampler, synthesizer, piano roll, step sequencer, MIDI | done |
| 7 | Export, stems, freezing, baking in builds, Vorbis, Profiler costs | done |
| 8 | C# effects (measured), editor C# API, MCP tools, documentation, samples, UX review | done |

## 12. Third-party code

| Library | License | Where | Why | Stage |
|---|---|---|---|---|
| miniaudio 0.11.26 (already used) | public domain / MIT-0 | runtime | device, decoding, graph | — |
| libvorbis + libogg | BSD-3-Clause | editor only | Vorbis encoder for music in builds | 7 |
| Signalsmith Stretch (+ its DSP headers) | MIT | runtime + editor | time stretching, pitch shifter, FFT | 5 |
| TinySoundFont | MIT | editor (import) | SF2 parsing | 6 |

Each is checked again (license file, version) when it goes in.

## 13. Open issues

- C# effects (see stage 8): a native watchdog that bypasses a late managed block.
- A panel registry for effects of project packages in the SDK (the generic panel is what they get now).
- Sounds that only baked tracks played still go into the build (game code may play them directly): a reference scan
  of scenes, prefabs and scripts could leave them out. Baked loops cut reverb tails at the loop's end.
- MIDI keyboard input and recording notes (a system MIDI library), a sampler panel that draws the zones as a keyboard
  map.
- A bridge segment between two sections (a transition that plays a short section on the way), gradual tempo
  changes, curves drawn with their shape (smooth, steps) in the editor.
- Out of scope (task): VST / CLAP hosting, microphone recording, destructive sample editing, FM / wavetable /
  granular synthesis, tempo curves, notation, 5.1 / 7.1 / ambisonic output, music sync between players over the
  network, per-map sound banks (with the `AssetManager` package format), a lock-free command queue in the engine.

## 14. Changes during implementation

### Stage 1: the event renderer

- **`EventNode` replaced the per-voice `ma_sound` and the per-instance group** for decoded sounds, as planned.
  Streamed sounds stay `ma_sound`s (miniaudio reads their pages) but play into the node's input bus of their
  track, so tracks, gain and the 3D voice are the node's for them too. The device callback, the silent pump and
  `readFrames` read the graph in pieces of at most 512 frames (`readEngine`), so every processing call of a node
  starts at the graph's time and commands land on exact frames whatever block size the project uses.
- **Faster**: 256 voices 2D 1.13 -> 0.78 ms per block (-31%), 3D 1.11 ms instead of 2.17 ms (-49%); see the
  benchmark. The +3% budget for events without effects is met with room to spare.
- **What sounds the same, what does not** (`audio_tests`, scenes of `LegacyRender.inl` against the render of
  0.4): a plain one-shot, a loop region with release, the 3D panner while the sound moves, streamed sounds and a
  start in the middle of the timeline are identical sample by sample (up to 3 steps of 16 bits), including
  miniaudio's one frame of resampler delay, which the renderer keeps (a clip's first output sample is the one
  before its offset). The rest differ where 0.4 had defects, and nowhere else (checked block by block, 0.5 dB):
  - *A fade set before a clip's first sample started late* by where the clip began inside its processing block
    (up to one block). For a fade-in that meant the first frames played unfaded and then dropped to silence: a
    click (scene "timeline", up to 19.7 dB in that block). Fades are exact now.
  - *Hard clipping of an instance's mix* at full scale once its event fade had run (miniaudio's fader clips
    whenever it is active). Now only the bus limiter limits (scene "start-time": 1.4 dB less gain reduction).
  - *Pitch ratios were rounded down to 1/1000* (miniaudio's linear resampler takes the ratio as n / 1000). Exact
    now: a pitched clip plays at most 0.35 cents higher than before, which moves samples but not what is heard.
  - *Gain changed in steps* once per tick; now it ramps over a block (no zipper noise on moving automation).
- **The reference** of 0.4 stays in `tests/data/legacy-render-0.4.bin`; `tests/data/legacy-render.bin` is now
  the render of this engine and is compared sample by sample, so any later change to how old events sound fails
  the test.
- **Crossfades only for format 3.** Tracks read from version 2 files keep `crossfade: false`: overlapping clips
  there were added up, and still are.
- **A cut lands on a frame**: the second half's offset is the first half's plus the frames between them, so the
  two halves are the clip sample for sample (test). A cut between frames would interpolate the second half by a
  fraction of a frame.
- **Offline renders** (`AudioEngine::createOffline`, `me/audio/OfflineRender.h`) came in stage 1 instead of 7:
  "Render to new file" needs them. Loudness (`me/audio/Loudness.h`, BS.1770-4 with true peak) came with them, for
  normalizing clips; the meters and export reports of later stages use the same code.
- **Clip gain is the clip's `volumeDb`** (normalization writes it); there is no second gain field.
- **A looping clip loops its whole sound**; its offset is where in the sound it begins (a phase), not the start of
  a shorter loop. A loop of part of a sound is a later step (markers in the sound's `.meta`, stage 5).
- **Streamed events** keep linear fades and cannot reverse clips (their pages are read forwards by miniaudio).
- **The Designer's layout** (`docs/design/audio-workstation/stage1-designer.png`): toolbar, browser with
  *Events* and *Sounds* (the tabs *Instruments*, *Effects* and *Presets* come with the stages that make them),
  arrangement, clip editor in the bottom panel (its tabs *Effects*, *Notes* and *Modulation* come with stages 2, 6
  and 4), inspector on the right. Panels are resizable children of the window, not docked windows of their own:
  ImGui's docking inside a document window would split its undo and focus handling.
- **Shared controls** in the editor library: `me/editor/Controls.h` (`ui::knob`, `ui::valueSlider`,
  `formatValue` / `parseValue` with units and scales).

### Stage 2: plugins and chains

- **Parameters reach a plugin as ramps, not buffers**: `ParamValue {start, end}` per parameter per block
  (`ProcessContext::param(i, frame)` interpolates). A buffer per parameter per block would cost memory for every
  parameter of every instance; most of the time start and end are the same. Smoothing: a change moves towards its
  value by the block's share of the parameter's `smoothingSeconds`.
- **The fader and the spatializer are elements** ("me.fader", spatial plugins). A chain gets an implicit fader first
  and, for a 3D event without an explicit spatializer, an implicit one last; placed explicitly they go where they
  are. The fader's gain curve comes from the node (the event's volume and fades). A chain of only the two runs on a
  direct path (`AudioEffect::processInterleaved`) to keep 3D events without effects as cheap as before.
- **Spatializers**: "me.panner" (built in), "me.steamaudio" (registered by `me.audio.steamaudio`, which now also
  reports `Spatializer::pluginId()`), and "me.spatializer", a hidden generic element around the active
  `Spatializer`'s voices for spatializer packages that register no plugin (the interface of 0.4 keeps working).
  Over the budget of spatial voices, and in offline renders, a spatializer element plays with the panner; every
  spatializer element has the same parameters (`spatialParams()`), so it keeps its settings. An explicit
  spatializer element's parameters win over the event's 3D fields.
- **Sends from tracks** leave after the track's chain and before the event's chain: they are not spatialized. The
  node gets one output bus per send target.
- **Tails**: an instance lives while its chains report a tail (reverb, delay: after the input went silent) or a
  spatial element is `ringing()` (Steam Audio's room reverb).
- **Latency compensation is not needed yet**: no built-in effect has latency. Elements report it; the alignment of
  an event's tracks comes with the first effect that has latency (stage 3: look-ahead limiter, pitch shifter).
- **A sidechain from a track** (a compressor on a track keyed by another track) comes in stage 3 with the
  compressor's knee; stage 2 keys bus chains by buses, as 0.4 did.
- **A new shape of a chain** crossfades over 10 ms on events (`EventNode::swapChain`, the old chain is freed on the
  control thread once the audio thread is done with it). On buses it still rebuilds the graph (as in 0.4): a bus's
  sidechain inputs are inputs of its node.
- **Live edits of a playing event**: `AudioEngine::updateEvent` (the Designer's preview hears every edit at once).
- **NaN or infinity** from an element: the element is taken out (its input goes on), logged once.
- **The audio thread** flushes denormals while it mixes (`readEngine`), and Debug test builds on Windows count its
  allocations with `_CrtSetAllocHook` (`audio_tests`: none in 100 blocks of events with chains, a 3D voice and
  buses with effects).
- **Plugins of a package that unloads**: `unregisterPlugin` first makes the engine drop every instance of the
  plugin (`AudioEngine::pluginRemoved`): the elements then pass the sound through, as missing ones.
- **The legacy reference** was rendered again for one scene ("snapshot"): the snapshot's low-pass is now an element
  whose frequency ramps instead of jumping once per block (0.21 dB at most, block by block, against 0.4). The bus
  effects of 0.4, now plugins, are identical sample by sample ("bus-effects").
- **Samples of packages that bring packages**: importing a sample with a `Packages/` folder moves those packages
  into the project's `Packages/` (the Custom Effect sample). `build.bat test` builds that sample against the SDK and
  plays sound through its effect (`audio_tests --sample-package`).
- **Versions**: me.audio 0.5.0 (the plugin API is new), me.audio.steamaudio 0.5.0; `kAudioPluginAbi` 1.

### Stage 3: the effect set

- **Twenty-seven effects**, nine of them the effects of 0.4 (`src/BuiltinEffects.cpp`), the others new
  (`src/EffectsLibrary.cpp`): gain, stereo, an eight-band EQ, a state-variable filter, gate / expander, multiband
  compressor, look-ahead limiter, room reverb (an FDN of 8 lines), convolution reverb, chorus, flanger, phaser,
  tremolo / auto-pan, distortion, bitcrusher, pitch shifter, spectrum analyzer and loudness meter. Shared DSP pieces
  are in `src/DspKit.h` (biquads, SVF, delay lines, LFOs, tempo-synced lengths, the spectrum tap), the FFT in
  `src/Fft.h` (D9: an own radix-2 FFT until Signalsmith's headers come in stage 5). `audio_tests` checks each one
  by what it must do (the EQ's +6 dB at its bell, the filter's slope, the limiters' ceiling, the reverbs' decay,
  the identity of a convolution with an impulse, the pitch shifter's ratio, the meters' numbers), and that at
  mix 0 or bypassed they change nothing.
- **The effects of 0.4 keep their sound**: new parameters have defaults that do what 0.4 did (the compressor's
  knee 0 dB, the delay's sync off, no ping-pong, low cut 20 Hz and high cut 20 kHz), and with those settings the
  compressor and the delay run the code path of 0.4 (also for speed, see the benchmark). The legacy render test is
  unchanged. The limiter of 0.4 stays as it was; the **look-ahead limiter is a plugin of its own**, because its
  5 ms of latency would change the timing of every old mixer that has a limiter.
- **Latency**: the look-ahead limiter (5 ms), the pitch shifter (half its 50 ms window) and the convolution reverb
  (one partition, 128 frames) report it. An event's tracks are aligned: each track whose chain has less latency
  than the latest one goes through a delay line of the difference (`EventNode`, set up with the chain). Chains on
  buses are not aligned with each other (a bus with a look-ahead limiter is 5 ms late against the others); the
  event's own chain only delays the whole event.
- **The pitch shifter** is a two-head delay-line shifter (crossfaded with a raised cosine), not a phase vocoder.
  It is cheap and good for effects (+-12 semitones on hits and voices); transients smear a little. Stage 5 brings
  Signalsmith Stretch for clips, and the pitch shifter may switch to it there.
- **A sidechain from a track**: on an event's track, *Driven by* names another track of the event; the key is that
  track's signal in the same block. On buses it stays another bus, as in stage 2.
- **Presets** are part of `PluginInfo` (`PluginPreset`: a name and the values it sets, the rest go to defaults),
  so a project's plugins bring theirs too. The editor offers them in the device menu.
- **An element's state is part of its chain's shape**: a new impulse response (the convolution reverb's state)
  makes a new chain, which loads it on the control thread and crossfades over 10 ms, also while the preview plays.
- **Panels of their own** (`audioui::registerEffectPanel`): the EQ (its curve over the live spectrum, handles per
  band, the controls of one band at a time), the compressor (transfer curve, gain reduction), the filter
  (response), the analyzer and the loudness meter. The curves come from `me/audio/EffectMath.h`, the same math the
  effects run with. Live values reach the editor through `AudioEngine::readout` (an instance's chain) and
  `busReadout`; the spectrum tap computes its FFT only while it is read (it stops a short while after the last
  read). Screenshots: `docs/design/audio-workstation/stage3-effects.png`, `stage3-mixer-snapshot.png`.
- **Snapshots of effect parameters** are edited in the Mixer: in snapshot mode a strip shows its bus's effects
  with only their values editable; what differs from the bus's own values is stored in the snapshot
  (`SnapshotBus::params`, `"fx1.cutoff"`). A choice or a toggle in a snapshot switches at half intensity (it
  cannot be blended).
- **Translations**: the editor translates the English texts of `PluginInfo` (names, categories, descriptions,
  parameters, groups, choices, presets) like any UI text; `audio_tests --plugin-strings` lists them for the
  locale files.

### Stage 4: modulation

- **Format**: `AudioEventDesc::modulations` (`me/audio/Modulation.h`), one entry per modulation with its id
  (`"m1"`), target address, source and the source's settings. A track's `automation` of version 2 stays what it
  was (curves of volume and pitch against a parameter, evaluated per tick by the voices) instead of being turned
  into modulations on reading: old events keep exactly their code path, and both add up. Writing does not add a
  `modulations` key to an event without any.
- **Addresses** are resolved when an instance's program is built (`ModProgram::build`, on realizing the instance and
  on every live edit), never per block: a target becomes an element and parameter index of the chain the instance
  runs. Parameter ids may contain dots (`band1.gain`), so an address is read from the left: `event.`, a track id,
  else an element id of the event's chain; the rest after the element id is the parameter id.
- **Where sources run**: curves in time, LFOs, envelopes and followers on the audio thread once per block (in
  `EventNode::runMods`, before the voices); curves against parameters on the control thread each tick, written into
  an atomic per target; random values once, when the program is built. A modulated effect parameter goes to its
  value over the block without the parameter's own smoothing (the modulation is smooth already). Track and event
  volume ramp over the block; pitch is applied to the voices' rate.
- **Units** as planned (section 5). The envelope works downwards: at its top the property has its own value, at 0
  it is `depth` lower. With that, a volume envelope of depth 60 dB fades in from silence and the knob still shows
  the level at the top, which is what is mixed.
- **A live edit keeps the motion**: the new program takes over the phase of LFOs, the envelope's level and the
  follower's level from sources with the same id, so dragging a rate does not restart anything.
- **The timeline for curves in time**: the node gets the instance's frame of timeline 0, its loop region and the
  pass it was released in (`EventNode::setClock`, sent again whenever they change: seek, pause, release) and works
  out the timeline position per block as the engine's scheduler does.
- **Followers of buses** read a level slot per bus name that lives as long as the process (`detail::busLevelSlot`),
  so a node never holds a pointer into a bus strip that the mixer may rebuild.
- **Built-in parameters** are computed per tick for real 3D instances (Distance, Direction, Elevation, Speed smoothed
  over 0.1 s). `Occlusion` comes from the spatializer element's readout 0, which `SpatialVoice::occlusion()` feeds
  (new, default 0; Steam Audio reports the share of the direct sound its simulation takes away).
- **Parameter kinds**: discrete and labeled parameters are whole numbers and do not seek between values;
  `AudioEngine::setParameterLabel` sets a labeled one by name. The C# side (constants of labels in the generated
  `AudioEvents` class, `SetParameter` by label) comes with the C# work of stage 8.
- **Curve shapes** are per curve (linear, smooth, steps), not per segment: one setting covers what was needed, and
  the curve editor stays the shared one. The editor draws straight segments whatever the shape (an open issue).
- **The Designer's layout**: the inspector is now a quarter of the window (19 to 30 lines of text wide) computed
  each frame; as a resizable child it kept the pixel width it had in a smaller window and squeezed the arrangement.
- Screenshot: `docs/design/audio-workstation/stage4-modulation.png`.

### Stage 5: tempo, sections, transitions

- **Format**: `tempo`, `meter`, `markers` (a marker may carry `tempo` / `meter` from where it is), `sections`,
  `transitions` on the event, `layer` on a track, `stretch` / `sourceTempo` on a clip (`me/audio/Music.h`). The
  version 2 `loopRegion` is not turned into a section on reading: an event without sections keeps exactly its loop
  region and its code path; an event with sections plays them and ignores the loop region.
- **Beats** are the meter's beat (the eighth in 6/8) and the tempo counts that note. A meter change starts a new
  bar where it is (an unfinished bar counts as whole). `TempoMap` (beats and bars at a time and back, next beat /
  bar) is shared by the engine, the editor's ruler and the clock.
- **The scheduler's loop is per instance** (`LoopRange`): the loop region, or the looping section the playhead is
  in or reaches first. A jump (a transition) sets a new timeline base at its frame, the loop of the target, and
  clears the passes, so sections reuse the loop-pass machinery that already scheduled sample-accurately. The legacy
  render test is unchanged.
- **A jump** is decided as soon as it is asked for (its frame on the quantization grid, at least a block and a tick
  ahead) and carried out when the frame comes within the scheduling horizon (100 ms): what the old timeline starts
  before that frame is scheduled first, then what plays is stopped at the frame (a cut fades over the last 10 ms
  before it, a crossfade fades over the transition's length after it, *ring* leaves voices alone), then the target
  starts at the frame from the right place (a voice inside the target starts in the middle, fading in with the
  crossfade). With the engine's control thread the jump lands to the sample also when the game does not tick for
  500 ms (test). A quantization point past the end of a looping section lands at the loop end.
- **The clock** walks the timeline between ticks in linear pieces (loop passes and the last jump split it: the
  timeline before a jump is kept until its frame) and reports beats, bars, markers and section changes, each once,
  with its frame. Events are queued per owner and emitted into the client world's EventBus by `AudioSystem`
  (`AudioBeat`, `AudioBar`, `AudioMarker`, `AudioSectionChanged`); `audioTime` is engine seconds when mixed,
  `latency` the device buffer (period x periods).
- **Layers** are checked at bar lines on the control thread and fade through the voices' gain (ramped by the node),
  so a layer comes in within a tick (5 ms) of the bar line. Doing it at the exact frame would need per-track gain
  commands with frames; not needed for musical layering.
- **Stingers** start another instance with its timeline 0 at the music's quantization point (`PlayParams::atFrame`).
  The music player is per client world and channel (`AudioSystem::playMusic`): the new piece fades in from the
  quantization point (`PlayParams::fadeIn`), the old one fades out from there (`AudioEngine::stopAt`).
- **Metronome and count-in** (the editor's preview): the control thread sends click commands with frames to the
  node, which synthesizes short decaying sines on top of its output; the count-in is a start delay of one bar with
  clicks before timeline 0.
- **Clip stretching** uses Signalsmith Stretch 1.4.0 (MIT) with Signalsmith Linear 0.6.4 (MIT), header-only, fetched
  by CMake. A stretched sound is made once, offline (`SignalsmithStretch::exact`), by the sound cache's decoding job
  and cached under its own key, so a stretched clip costs what any clip costs; the first play waits for it like for
  a decode. The pitch shifter effect keeps its own delay-line method (cheap enough for many voices).
- **Generated constants**: the `AudioEvents` generator also reads the `.audioevent` files (Library/Engine.props now
  passes them) and writes `<Name>Music` with the labels of labeled parameters, the sections and the markers.
- **Not done**: a bridge segment played between two sections (a transition with a "via" section) and the editor's
  curve of tempo changes; both are in the open issues. Sound markers in the sound's `.meta` and transient slicing
  move to stage 6 with the sampler, where slices become zones.
- Screenshot: `docs/design/audio-workstation/stage5-music.png`.

### Stage 6: instruments and notes

- **Format**: a track's `instrument` (an element: plugin, params, state; its id `inst`), `patterns` on the event
  (`{"id", "name", "length" (beats), "notes": [[key, start, length, velocity], ...]}`) and `pattern` on a clip. A
  note clip repeats its pattern over its length; without a length it is one round.
- **Where an instrument runs**: it is the first element of its track's chain (`AudioTrack::elements()`), so it gets
  the chain's parameter ramps, modulation (`t1.inst.cutoff`), readouts, bypass and missing-plugin handling for free.
  An element of kind Instrument receives the block's notes (`ProcessContext::notes`, offsets in the block) and writes
  its output instead of processing its input.
- **Scheduling**: notes are scheduled with the same timeline walk as the music clock: each tick sends the notes of
  the next lookahead (100 ms) to the node as commands with frames (note-on, and the note-off from its length, cut at
  the clip's end); the node hands each block's notes to the track's instrument in time order. A jump sends every
  note off at its frame (cut, crossfade). Notes are placed by the tempo map; an event without a tempo places them at
  120 bpm. An event of only notes plays while its timeline has notes to come (or loops), and while its instruments
  still sound (`ringing()`).
- **Package `me.audio.music`** registers `me.synth` and `me.sampler` and the sampler's editor panel (through
  me.audio's panel registry). The piano roll, step sequencer, MIDI import / export and pattern data are in
  `me.audio`, because the format and the Designer are there; a project without the package keeps instrument tracks
  in its files and shows the instruments as missing.
- **Synthesizer**: PolyBLEP saw and pulse, a triangle integrated from the band-limited square, sine; a TPT
  state-variable filter per voice whose cutoff follows its envelope, key tracking and the LFO per sample; unison up to
  7. Stealing fades the stolen voice over 5 ms in one of 8 spare slots while the new note starts in another (test: no
  discontinuity of slope above the sines' own).
- **Sampler**: zones decoded at the engine's rate through `loadPluginSound` (now public in `Plugin.h`); loop points
  in seconds (so a sample's own rate does not matter), crossfaded; round robin per group; drum kits with choke groups.
  SFZ import is our own parser of the common opcodes; SoundFont 2 import uses TinySoundFont (MIT, header-only, pinned
  to a commit: it has no releases) in the editor library only, and writes the preset's samples as WAV files of the
  project, so games never load a SoundFont.
- **MIDI**: `me/audio/Midi.h` reads type 0 and 1 files (tempo, meter, track names, running status, note-on with
  velocity 0 as note-off) and writes a pattern as a type 0 file. MIDI keyboard input and recording would need a new
  system library: left in the open issues.
- **Files are found in Audio/**: imports (MIDI, SFZ, SoundFont) list the files of the project's `Audio/` folder
  instead of opening a native file dialog, so they work in the background editor and for assistants too.
- **Presets**: `Audio/Instruments/*.audioinstrument` (an instrument element) and `Audio/Presets/*.audiofx` (a chain),
  saved and loaded from the Effects tab.
- Screenshots: `docs/design/audio-workstation/stage6-notes.png`.

### Stage 7: export, freezing, baking, costs

- **One way to render tracks** (`me/audio/Bake.h`): `stemEvent()` is the event that renders some tracks as one stereo
  sound (the other tracks, the event's chain, volume, fades, 3D, loops, transitions and the tracks' sends taken
  away; the event's pitch kept), rendered 2D with an empty mixer. Freezing, baking and stems use it. The analysis
  of what can be baked (`trackLiveReason`, `tracksToBake`) is in the runtime library, so tests and tools share it.
- **Exactness**: a frozen track sounds like the live one to the sample (the test compares at 0.0 difference). Two
  details were needed: a render of tracks whose chains have latency keeps it at its start, and the frozen or baked
  track carries it (`AudioTrack::latency`) so that the engine lines the tracks up as it did live; and a clip's sound
  comes out one frame after the clip starts (the interpolation runs one source frame behind, kept from the engine
  before stage 1), so a render that is played as a clip again drops its first frame (`kPlaybackDelayFrames`).
- **Freezing** writes `Library/AudioFreeze/<event>-<track>-<hash>-<latency>.wav` (32-bit float). The hash
  (`stemHash`) covers the stem's description, the parameter values it was rendered at and the sizes and times of
  its sound files, but not the track's name, mute, sends or layer, which stay live. The Designer looks for the file
  of the current hash when it plays (at most every quarter second while drawing); no file means the track plays live
  and its lane says *frozen, changed*. Renders are files rather than assets: an event's `files` (not saved) maps a
  made-up sound id to a file, looked up before the project's assets.
- **Baking** (`AudioBake.h`, a static library of the editor with the encoder, also linked by the tests): after the
  build copies `Audio/`, every event with tracks to bake is rendered, its tail of silence cut, written as Ogg Vorbis
  with a `.meta` whose id is derived from the event's (the same in every build), and the event in the build is
  written with the baked track instead of the baked ones. Longer than 15 s: the event streams, unless a live clip
  needs decoded data (reverse, stretching). A 3D event whose render is the same in both channels is baked mono.
  The report measures the event's CPU share by rendering its first 10 seconds before and after.
- **Event pitch**: the render keeps the event's pitch, and the baked clip plays at minus that pitch, so the event's
  own pitch does not apply twice. Random or modulated event pitch keeps every track live.
- **Vorbis** (D7): libogg 1.3.6 and libvorbis 1.3.7 compiled from their sources into `me_vorbisenc` (their own CMake
  files are not used: `config_types.h` is written by our CMake), only when the editor is built. The encoder uses a
  fixed stream serial number, so the same samples give the same file. Measurements in the benchmark document:
  q0.5 is about 144 kbit/s for the test song, a tenth of 16-bit WAV, and decoding 32 seconds takes 52 ms (on
  miniaudio's job thread when streamed).
- **Costs**: `AudioEngine::costs()` turns on a clock read around each event's processing, each track's chain and each
  effect (a global flag the audio thread reads once per block); it goes off 3 seconds after the last call. The
  Audio Profiler window shows them (a column and a breakdown by track and effect, an instrument's voices from its
  readout 0); `AudioStats::lateBlocks` counts blocks that took longer than they last; the Profiler's Audio module
  records the mixing time and the late blocks. The prompt asked for this in "the Profiler": the general Profiler
  window cannot depend on me.audio, so the breakdown lives in the Audio Profiler and only the numbers go to the
  Profiler's modules.
- **Found while checking stage 7 in the editor**: an instrument track's volume, volume automation, mute and layer did
  not reach its instrument (they were applied to clip voices only). Fixed: the engine sends an instrument track's gain
  to the node (`setTrackGain`), and the chain applies it to the instrument's output before the track's effects
  (`music_tests` checks -6 dB, mute and a layer that is off).
- Export (Designer → *Export audio...*): a modal window; range, tracks (mix, selected, stems), format (WAV
  16/24/32-bit float, Ogg Vorbis), tail; to `Exports/<event>/` or `Audio/Sources`; a table of the files with peak,
  true peak and loudness.
- Screenshots: `docs/design/audio-workstation/stage7-export.png`.

### Stage 8: C# effects, tools, samples, UX review

- **Effects in C#: not done, by measurement.** A thread with the audio's period (512 frames at 48 kHz) ran a biquad
  in managed code while another thread allocated garbage at a steady rate (workstation GC, concurrent). The time
  from a block's due moment to its end: 0.004 ms on average at any rate; the worst of 3000 blocks 0.6 ms at
  50..200 MB/s and 5.8 ms at 800 MB/s (1559 gen-0 and 9 gen-2 collections in 32 s). No block was late at these
  rates, but a gen-2 collection of a large game heap can pause every managed thread for longer than a block, and a
  late block is a gap in the sound. Bypassing a late C# effect needs a native watchdog and a way to skip a managed
  call that has already started (it cannot be interrupted): left as an open issue. C# controls audio (parameters,
  transitions, stingers, bus effects, meters) and C++ processes it.
- **MCP**: `audio_event` takes and returns the whole format (top-level keys replace the file's; sound paths are
  resolved in clips) and says what a build bakes and why the rest is live, and which plugins are missing;
  `audio_plugins`, `audio_render` (octave bands from band-pass filters on the mono sum, the level every quarter
  second, where the sound starts and ends), `audio_mixer` (merges keys into Mixer.json, sanitized), `audio_status`
  (mixing time, late blocks, costs).
- **C# API**: game: `Audio.GetBusLevel`, `Audio.SetBusEffectParameter` (an active snapshot on the same parameter
  wins); editor: `MultiEngine.Editor.AudioDesign` over the same tools (`meAudioEditorCall`, like the animation
  package's).
- **Samples**: *Adaptive Music* (sections, transitions, layer, modulation, a stinger, C# on the clock), *Sound Design*
  (engine, footsteps, shot; Distance on a low-pass), *Custom Effect* gains an instrument (`com.example.bell`, tested
  by `build.bat test` through the SDK). Their sounds are synthesized by a script, so they are ours. Importing a
  sample now copies its `Audio/` folder into the project's (it was copied under `Assets/Samples/`, where sounds do
  not belong).
- **Docs**: the effects reference (`Documentation~/en/effects.md`) is generated from the plugins' descriptions
  (`audio_tests --plugin-reference`); `plugins.md` (effects and instruments of your own); a CPU budget section;
  three tutorials (first song, reactive music, own effect); the engine guide.
- **UX review** (the acceptance scenarios in the background editor, with the samples and a new project). Fixed:
  - the music clock lost the bar, the marker and the section change a transition lands on (a jump's landing is a
    fraction of a frame off the section's start; the clock now allows a frame and tells a point once);
  - an instrument track's volume, mute, automation and layer did not reach its instrument (stage 7);
  - Auto baking baked plain one-shot events (sounds without effects): nothing to save, so they stay as they are;
  - the reasons a track stays live were English only: translated;
  - a marker at a section's start wrote its name over the section's;
  - the event list's folder headers showed Windows separators;
  - a note clip's Clip tab offered a sound editor (now it says the notes are in the Notes tab);
  - the export window opened behind the Designer (now a modal), the frozen state was not visible on the lane;
  - the Audio Profiler's costs were below the list of events, out of view;
  - the sample music was too loud for its bus (true peak over 0 dBTP): levels set from `audio_render`.
  Not changed: the bottom panel of the Designer is short on a 1080p screen with the default layout (the Effects
  rack scrolls); keyboard input could not be sent to the game in the background editor, so the scenario's C# was
  driven by a timer script in the QA project.
- Screenshots: `docs/design/audio-workstation/stage8-adaptive-music.png`.
