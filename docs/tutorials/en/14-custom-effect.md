# 13. Your own effect

The Audio package has 27 effects and two instruments, and a game can add its own: a project package with a little
C++ registers them with the engine, and from then on they are in the Audio Designer's lists like the built-in ones,
with a panel made from their parameters, automation, modulation, presets, saved with events and the mixer, and in the
built game. In this part you make a **bitcrushed tremolo**: the volume pulses with the tempo and the sound gets
grainier the deeper it pulses.

The **Custom Effect** sample of the Audio package is a finished package with an effect and an instrument; this part
follows the same steps.

## A package with native code

A project's package is a folder under `Packages/` (see [Packages](packages.md)): make
`Packages/com.mygame.pulse/` with this `package.json` and a `Native/` folder with `CMakeLists.txt` and `src/`.

```json
{
  "id": "com.mygame.pulse",
  "displayName": "Pulse",
  "version": "1.0.0",
  "engine": "0.4.0",
  "category": "Audio",
  "description": "A tremolo on the beat that gets grainy between the beats.",
  "dependencies": { "me.audio": "^0.5.0" },
  "contexts": ["client", "editor"],
  "native": ["runtime"]
}
```

It needs me.audio (whose headers it includes), and it runs where sound plays: clients and the editor.

## The effect

`Native/src/PulsePackage.cpp`:

```cpp
#include <cmath>
#include <memory>

#include "me/audio/Plugin.h"
#include "me/packages/Package.h"

namespace {

using namespace me::audio;

class PulseEffect final : public AudioEffect {
public:
    // Control thread: allocate here, never in process().
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override { rate_ = static_cast<float>(sampleRate); }
    void reset() override { phase_ = 0.0f; }

    // Audio thread: no allocation, no lock, no logging. Parameters arrive as ramps over the block.
    void process(const ProcessContext& c) override {
        // the pulse follows the music: a beat (or 2 Hz without a tempo)
        const double hz = c.transport && c.transport->tempo > 0.0 ? c.transport->tempo / 60.0 : 2.0;
        for (uint32_t i = 0; i < c.frames; ++i) {
            const float depth = c.param(0, i);
            const float lfo = 0.5f + 0.5f * std::cos(6.2831853f * phase_);   // 1 on the beat, 0 between
            const float gain = 1.0f - depth * (1.0f - lfo);
            const float steps = 4.0f + (1.0f - depth * (1.0f - lfo)) * 60.0f;  // fewer levels when quiet
            for (uint32_t ch = 0; ch < c.channels; ++ch) {
                const float x = c.in[ch][i] * gain;
                c.out[ch][i] = std::round(x * steps) / steps;
            }
            phase_ += static_cast<float>(hz) / rate_;
            if (phase_ >= 1.0f) phase_ -= 1.0f;
        }
    }

private:
    float rate_ = 48000.0f, phase_ = 0.0f;
};

const ParamInfo kParams[] = {
    {"depth", "Depth", "%", 0.0f, 1.0f, 0.6f},
};

const PluginInfo kInfo{"com.mygame.pulse", "Pulse", "Modulation", 1, PluginKind::Effect, 0, kParams, 1,
                       "The volume pulses on the beat and the sound gets grainy in between."};

class PulsePackage final : public me::Package {
public:
    PulsePackage() { registerPlugin({&kInfo, [] { return std::unique_ptr<AudioEffect>(new PulseEffect); }}); }
    ~PulsePackage() override { unregisterPlugin("com.mygame.pulse"); }
};

}  // namespace

namespace me {
std::unique_ptr<Package> createPulsePackage() { return std::make_unique<PulsePackage>(); }
}  // namespace me
```

`Native/CMakeLists.txt` names the source and the factory:

```cmake
cmake_minimum_required(VERSION 3.20)
project(PulsePackage CXX)
find_package(MultiEngine REQUIRED)
me_add_package(TARGET pulse SOURCES src/PulsePackage.cpp RUNTIME_FACTORY createPulsePackage)
```

What the description gives the editor:

- **`id`**: stable, written in events and the mixer (`com.<you>.<name>`). Renaming it breaks those references.
- **`ParamInfo`**: id, name, unit, range, default, and optionally a scale (`Log` for frequencies and times, `Decibel`),
  a type (`Toggle`, `Choice` with names, `Integer`), a group heading and whether it can be modulated. The panel, the
  automation lanes, the modulation targets and the AI assistants' `audio_plugins` tool are made from it.
- **Flags**: `kPluginHasTail` (it sounds after its input stops: report `tailFrames()`), `kPluginHasLatency` (report
  `latencyFrames()`: the engine lines the other tracks up), `kPluginSidechain` (a second input), `kPluginStereoOnly`.

## Build and use it

1. Package Manager → your package → **Build**. The editor compiles it against the engine's SDK and loads it.
2. Audio Designer → a track's *Effects* tab → *+ Effect* → **Modulation → Pulse**. It plays at once; the *Depth* knob
   is on its panel.
3. The *Modulation* tab → *+ Modulation* on *Pulse → Depth*: an LFO on it, or a curve against a parameter. Or put it
   on a bus in the Audio Mixer, where a snapshot can set it.

An event that uses the effect opens without the package too: the element shows as missing, the sound goes past it,
and its settings stay in the file for when the package is back.

## Rules of the audio thread

`process()` runs on the audio thread, in blocks of 512 frames or fewer, about every 10 ms. It must finish well within
that, every time:

- **No allocation, no lock, no file, no logging** in `process()`: allocate in `prepare()`. Debug builds of the engine
  count allocations on the audio thread in its tests.
- **Ramps**: read parameters with `c.param(index, frame)` (or the block's `start` / `end`), so a knob turned during a
  block does not click.
- **NaN or infinity** in your output takes the effect out of the chain (its input goes on) and logs it once.
- The Audio Profiler (Window → Audio → Audio Profiler, *Cost by track and effect*) shows what your effect costs per block.

## An instrument

An instrument is an `AudioEffect` of kind `PluginKind::Instrument`: `process()` gets the block's notes
(`c.notes`, each with the frame inside the block it happens at, its key and velocity; velocity 0 is a note-off) and
writes its output, without an input. It shows up in the instrument list of instrument tracks, plays the piano roll's
notes and gets the same panel, automation and modulation as an effect. The sample's `BellInstrument.cpp` is a
complete one in 120 lines: voices, note-on and note-off, a tail, and a readout of its voices for the Audio Profiler.

## What next

- [Audio](package:me.audio): the plugin API's details, the effects that come with the engine, the CPU budget.
