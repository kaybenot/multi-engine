# Effects and instruments of your own

The Audio package's effects and the synthesizer and sampler of [Audio: Music](package:me.audio.music) are plugins,
and a project package registers its own the same way: a C++ class and a description. From then on they are in the
Audio Designer's and the Audio Mixer's lists with a panel made from their parameters, can be automated, modulated and
set by snapshots, are saved with events and the mixer, and are in the built game (the package's library goes with
it). The tutorial [Your own effect](custom-effect.md) walks through one; the *Custom Effect* sample is a complete
package with an effect and an instrument.

## The pieces

Everything is in `me/audio/Plugin.h` (part of the engine's SDK):

| | |
|---|---|
| `PluginInfo` | id (`com.studio.name`, stable: files name it), name, category, version, kind (`Effect`, `Instrument`, `Modulator`), flags, parameters, a one-line description, presets |
| `ParamInfo` | id, name, unit, range, default, scale (`Linear`, `Log`, `Decibel`), type (`Float`, `Toggle`, `Choice`, `Integer`), choices, whether it can be modulated, how long a change takes (smoothing), a group heading |
| `AudioEffect` | the instance: `prepare()` (allocate), `reset()`, `process()`, `tailFrames()`, `latencyFrames()`, `saveState()` / `loadState()` (settings that are not parameters, as JSON), `readout()` (numbers its panel shows), `ringing()` |
| `ProcessContext` | planar input and output buffers, frames, channels, sample rate, the parameters as ramps over the block (`param(i, frame)`), the sidechain input, the **transport** (tempo, beat, bar, seconds), an instrument's **notes** (frame in the block, key, velocity; 0 = off), the 3D view of spatial effects |
| `registerPlugin()` / `unregisterPlugin()` | in the package's constructor and destructor |
| `loadPluginSound()` | a sound of the project decoded at the engine's rate (a sampler's zones, an impulse response); control thread |

Flags: `kPluginHasTail` (it keeps sounding after its input stops), `kPluginHasLatency` (its output is late: the
engine delays the other tracks of the event to match), `kPluginSidechain` (a second input: another track or bus keys
it), `kPluginSpatial` (it turns a source into stereo from the 3D scene: a spatializer), `kPluginMonoOnly`,
`kPluginStereoOnly`, `kPluginHidden`.

## The audio thread

`process()` runs on the audio thread for every block of every instance that is mixed. It must not allocate, lock, open
files or log; allocate in `prepare()`, which the control thread calls before any sound. Parameters arrive as
straight ramps from their value at the block's start to their value at its end, so a knob turned during a block does
not click; a bypass crossfades. Output that is NaN or infinite takes the instance out of its chain (its input goes
on) and is reported once. Denormals are flushed to zero on the audio thread.

## Instruments

An instrument is an `AudioEffect` whose `PluginInfo::kind` is `Instrument`. It has no input: `process()` reads
`ProcessContext::notes` (in time order, each with the frame inside the block it happens at) and writes its output. The
engine schedules notes ahead from the event's timeline, to the sample, sends every note off at a transition's jump,
and keeps the instance alive while it reports a tail. Its readout 0 is, by convention, the voices playing (the Audio
Profiler shows it).

## A panel of its own

Without one an effect gets the generic panel: knobs and switches from its parameters, grouped by `group`, with its
presets and its live `readout()` values. Packages built with the engine can register a panel (ImGui) for their plugin
id with me.audio's editor (`EffectsUi.h`), as the EQ, the compressor and the sampler of `me.audio.music` do. That
registry is not in the SDK yet, so a project package's plugin has the generic panel.

## Effects in C#

Effects run in C++. Writing them in C# was measured (stage 8 of the workstation, `docs/design/audio-workstation.md`):
a managed block on a thread of the audio's period, while game threads allocate, finished within 0.6 ms of its time at
200 MB/s of garbage but up to 5.8 ms late at 800 MB/s, from the garbage collector's pauses of every managed thread.
That is too close to a block's 10.7 ms to promise no gaps, so C# controls audio (parameters, snapshots, bus effects,
transitions) and C++ processes it.
