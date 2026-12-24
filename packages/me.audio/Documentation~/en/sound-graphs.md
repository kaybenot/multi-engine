# Sound graphs

A **sound graph** (`.soundgraph`) is a sound made from nodes instead of recorded: oscillators, noise, plucked strings and
struck bodies, shaped by envelopes, filters and formulas. The file is used **wherever a sound file is**: as the sound of a
clip, in a playlist, as an impulse response. It can also be an **instrument** that plays notes. A game build renders it into
an ordinary sound, so it costs the game nothing more than a `.wav`.

## Make one

- In the [Audio Designer](package:me.audio): double-click empty space → **Generated sound** → one of the 34 ready-made
  ones (a laser, footsteps, rain, a kick, an explosion...). It becomes a file in `Audio/Sources`, a clip on the timeline,
  and its window opens.
- In the Project window: *Create → Sound Graph*. Double-click a `.soundgraph` to open it.

## The window

- **Canvas**: the sound runs from left to right into *Output*. Right-click or **Space** over it adds a node; drag from a pin
  to a pin to wire, and drop a wire on empty space to choose what comes next. Everything can move everything: a **knob is an
  input too**. Wire an *Envelope* into a filter's cutoff, an *LFO* into an oscillator's pitch, one oscillator into another's
  phase (FM).
- **Panel** (right): all settings of the selected node. With nothing selected, those of the sound: its **length** (or *Until
  it is silent*), stereo, a **seamless loop** (its end is blended into its start: wind, engines), normalizing, quality, and
  its **macros**.
- **Take**: noise and random nodes are drawn from a number. The same number gives the same sound; *New take* gives
  another one of the same kind. Several takes in a clip's playlist make footsteps that never repeat.
- **Below**: the shape of the sound (click or **Space** plays it) and what it measures: length, loudness, brightness, pitch.
  *Play every change* plays it after each edit. The sound is made again in the background while you turn knobs.
- **Keyboard**: plays the graph as an instrument.
- **Start from** replaces the graph with a ready-made one: the quickest way to see how a kind of sound is built.

A node with something wrong (a formula that cannot be read, a recording that is missing) is marked and says what.

## A sound from nothing

A laser: something bright whose pitch falls quickly.

1. *Sweep*: from 1800 to 120 in 0.28 s. Wire it into the **Frequency** of an *Oscillator* (*Saw*).
2. *Envelope*: attack 0.001, decay 0.35. Wire it and the oscillator into *Multiply*: the sound now fades.
3. *Drive* after it for some dirt, then *Output*. Length 0.4 s.

Most sounds are that: **a source, an envelope that says when, and a filter that says how bright**. Add *Click* or a short
burst of noise for the moment of impact, and a second, slower layer for the body.

## Formulas

The *Formula* node computes every sample from an expression, with up to four inputs `a` .. `d`:

```
osc(f * t) * decay(t, 0.3)          a tone that dies away in 0.3 s
osc(f * t + 2 * osc(f * 3.5 * t))   FM: a bell
a + 0.95 * y                        a one-pole filter of the input (y: what the formula gave before)
t % 0.25 < 0.02 ? noise() : 0       a tick of noise four times a second
```

`t` is the time in seconds, `f` the frequency of the key. The panel of the node lists everything a formula knows.

## As an instrument

Choose the graph as the instrument of a track (the notes window lists the project's graphs, or *Sound graph* and pick the
file). Every note is a voice of its own: the graph's frequencies are written for its **key** (A4 unless set otherwise), and
other keys move everything that follows the key. *Envelopes* hold while the key is down, *Velocity* says how hard it was
struck, and the first eight **macros** are knobs of the instrument, for modulations. Here the graph runs in the game as it is
played: a voice costs what its nodes cost.

## In the game

Nothing to do: events play graphs like other sounds. A build writes `<name>.soundgraph.wav` in place of the graph (and
compresses it as other sounds); graphs that instruments play are kept.

## AI assistants and editor code

An assistant cannot listen, so its tools measure: `audio_sound_graph` makes or changes a graph and answers with length,
loudness, attack, decay, brightness, pitch, how noisy it is and how all that goes over time; `audio_sound_nodes` lists the
nodes and ready-made graphs; `audio_analyze` gives the same numbers for any sound file, to aim at. In C# editor code:
`AudioDesign.WriteSoundGraph(path, graph, preset, values)`, `ReadSoundGraph`, `Analyze`.

```json
{
  "length": 0.4,
  "nodes": [
    { "id": "fall", "type": "sweep", "params": { "from": 1800, "to": 120, "time": 0.28 } },
    { "id": "tone", "type": "osc", "params": { "shape": "Saw" }, "in": { "freq": "fall" } },
    { "id": "shape", "type": "env", "params": { "attack": 0.001, "decay": 0.35 } },
    { "id": "level", "type": "multiply", "in": { "a": "tone", "b": "shape" } },
    { "id": "out", "type": "output", "in": { "in": "level" } }
  ]
}
```

## Nodes


### Sources

| Node | `type` | What it does | Knobs |
|---|---|---|---|
| Oscillator | `osc` | A tone. Wire another oscillator into Phase for FM, an LFO into Pitch for vibrato. | `shape`, `freq`, `pitch`, `width`, `index`, `phase`, `track` |
| Unison oscillator | `unison` | Several detuned oscillators at once: wide, thick tones. | `shape`, `freq`, `pitch`, `voices`, `detune`, `spread`, `track` |
| Additive oscillator | `additive` | A tone built from sine partials: their falloff, only the odd ones, stretched like a bell's. | `freq`, `pitch`, `partials`, `tilt`, `odd`, `stretch`, `shimmer`, `track` |
| Noise | `noise` | Hiss, wind, breath: white, pink (even to the ear), brown (rumble), blue, violet. | `color`, `stereo` |
| Crackle | `crackle` | Random clicks: fire, rain, vinyl, sparks, gravel. | `density`, `size`, `vary` |
| String | `pluck` | A plucked string. Wire a sound into Exciter to bow or blow it. | `freq`, `decay`, `bright`, `pick`, `track` |
| Struck body | `modal` | What rings when a bar, bell, plate, drum, glass or piece of wood is hit. Wire noise or a click into Exciter to scrape or strike it. | `material`, `freq`, `decay`, `damping`, `bright`, `vary`, `modes`, `track` |
| Recording | `sample` | A sound file of the project. | `speed`, `offset`, `loop`, `reverse`, `track` |
| Grains | `grains` | A cloud of small pieces of a recording: textures, freezes, time stretched far. | `position`, `density`, `size`, `pitch`, `scatter`, `detune`, `spread`, `track` |
| Click | `impulse` | One sample at the start, or at every trigger: the strike for strings, bodies and filters. | `level` |
| Clock | `clock` | Triggers at a rate: repeats, rattles, bursts. Wire it into Trigger or Gate. | `rate`, `random`, `speedup`, `count` |

### Envelopes and modulation

| Node | `type` | What it does | Knobs |
|---|---|---|---|
| Envelope | `env` | 0 to 1 and back: attack, hold, decay, sustain while the key is down, release. Multiply a sound with it. | `attack`, `hold`, `decay`, `sustain`, `release`, `curve`, `delay` |
| Sweep | `sweep` | Goes from one value to another in a time: the falling pitch of a kick or a laser. | `from`, `to`, `time`, `delay`, `curve` |
| Curve | `curve` | Any shape over time, drawn with points (seconds, value). | `shape`, `speed`, `loop` |
| LFO | `lfo` | A slow wave between two values. | `shape`, `rate`, `min`, `max`, `phase`, `fade` |
| Random / hold | `hold` | A new random value at a rate, or the value wired in held at every trigger. | `rate`, `glide` |
| Level follower | `follow` | How loud a sound is, 0 to 1. | `attack`, `release` |
| Key | `key` | The frequency of the key that plays. | `scale` |
| Velocity | `velocity` | How hard the key was struck. | `min`, `max` |
| Gate | `gate` | 1 while the key is held. |  |
| Macro | `macro` | A value of the graph that the editor and an instrument track can turn. |  |

### Math

| Node | `type` | What it does | Knobs |
|---|---|---|---|
| Value | `value` | A number. | `value` |
| Add | `add` | The sum of what is wired in. |  |
| Multiply | `multiply` | The product: a sound times its envelope; two sounds: ring modulation. |  |
| Mix | `mix` | From A to B. | `mix` |
| Math | `math` | Subtract, divide, minimum, maximum, power, compare. | `op`, `value` |
| Map range | `map` | Takes one range to another: 0..1 to 200..2000 Hz. | `inMin`, `inMax`, `outMin`, `outMax`, `curve`, `clamp` |
| Smooth | `smooth` | Makes jumps glide. | `time` |
| Formula | `formula` | An expression run for every sample: osc(f * t) * decay(t, 0.3), or a + 0.9 * y for a filter. |  |
| Time | `time` | Seconds since the start. |  |

### Filters

| Node | `type` | What it does | Knobs |
|---|---|---|---|
| Filter | `filter` | Low-pass, high-pass, band-pass, notch, peak, all-pass, with resonance. | `mode`, `cutoff`, `q`, `slope`, `track` |
| Comb filter | `comb` | A short echo that rings at a pitch: metal, tubes, robots. | `freq`, `feedback`, `damp`, `track` |
| Vowel filter | `formant` | The resonances of a mouth: A, E, I, O, U and between. | `from`, `to`, `morph`, `size`, `q` |

### Shaping

| Node | `type` | What it does | Knobs |
|---|---|---|---|
| Gain | `gain` | Louder or quieter. | `gain` |
| Drive | `drive` | Clips or folds the sound: warmth to destruction. | `shape`, `drive`, `bias`, `level` |
| Bit crusher | `crush` | Fewer bits and a lower sample rate: old games. | `bits`, `rate` |
| Threshold | `compare` | 1 while the input is above a value, else 0: a trigger from a sound. | `above` |

### Space

| Node | `type` | What it does | Knobs |
|---|---|---|---|
| Delay | `delay` | The echoes of a sound (wire the sound past it to hear both). A loop of nodes may go through it. | `time`, `feedback`, `damp` |
| Pan | `pan` | Left to right (the graph needs two channels). | `pan` |
| Effect | `effect` | Any effect of the engine or of a package: reverb, chorus, EQ, compressor ... |  |

### Output

| Node | `type` | What it does | Knobs |
|---|---|---|---|
| Output | `output` | What the graph gives. | `gain` |
