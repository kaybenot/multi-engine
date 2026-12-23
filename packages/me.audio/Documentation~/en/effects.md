# Audio effects

Every effect that comes with the Audio package, by category: what it does, and its parameters with their ids (what
modulation targets, snapshots, `Audio.SetBusEffectParameter` and the `audio_event` tool name), units, ranges and
defaults. Generated from the plugins' own descriptions (`audio_tests --plugin-reference`). Effects of project
packages describe themselves the same way: the `audio_plugins` tool lists every one registered.

## Distortion

### Distortion (`me.distortion`)

Overdrive and distortion with four curves and a tone control.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Drive | `drive` | 0 .. 40 dB | 12 dB |
| Shape | `shape` | 0 Soft, 1 Hard, 2 Tube, 3 Fold | Soft |
| Tone | `tone` | 500 .. 20000 Hz | 8000 Hz |
| Output | `output` | -24 .. 12 dB | -6 dB |
| Mix | `mix` | 0 .. 1 (0 .. 100 %) | 1 (100 %) |

Presets: Warm, Crunch, Fuzz, Fold.

### Bitcrusher (`me.bitcrusher`)

Fewer bits and a lower sample rate: lo-fi.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Bits | `bits` | 1 .. 16 | 8 |
| Downsample | `downsample` | 1 .. 32 x | 4 x |
| Mix | `mix` | 0 .. 1 (0 .. 100 %) | 1 (100 %) |

Presets: 8-bit, Lo-fi, Old radio.

## Dynamics

### Gate (`me.gate`)

Turns the sound down below a threshold: a noise gate or an expander.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Threshold | `threshold` | -80 .. 0 dB | -40 dB |
| Ratio | `ratio` | 1 .. 20 :1 | 20 :1 |
| Range | `range` | -80 .. 0 dB | -80 dB |
| Attack | `attack` | 0.0001 .. 0.1 s | 0.001 s |
| Hold | `hold` | 0 .. 1 s | 0.05 s |
| Release | `release` | 0.005 .. 2 s | 0.1 s |

Presets: Noise gate, Soft expander, Tight drums.

### Multiband compressor (`me.multiband`)

Three bands, each compressed on its own.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Crossovers: Low / mid | `lowCross` | 40 .. 1000 Hz | 200 Hz |
| Crossovers: Mid / high | `highCross` | 1000 .. 12000 Hz | 3000 Hz |
| Low: Threshold | `low.threshold` | -60 .. 0 dB | -20 dB |
| Low: Ratio | `low.ratio` | 1 .. 20 :1 | 3 :1 |
| Low: Gain | `low.gain` | -24 .. 24 dB | 0 dB |
| Mid: Threshold | `mid.threshold` | -60 .. 0 dB | -20 dB |
| Mid: Ratio | `mid.ratio` | 1 .. 20 :1 | 3 :1 |
| Mid: Gain | `mid.gain` | -24 .. 24 dB | 0 dB |
| High: Threshold | `high.threshold` | -60 .. 0 dB | -20 dB |
| High: Ratio | `high.ratio` | 1 .. 20 :1 | 3 :1 |
| High: Gain | `high.gain` | -24 .. 24 dB | 0 dB |
| Timing: Attack | `attack` | 0.0005 .. 0.2 s | 0.01 s |
| Timing: Release | `release` | 0.01 .. 2 s | 0.15 s |

Presets: Gentle glue, Less boom, Broadcast.

### Look-ahead limiter (`me.lookaheadLimiter`)

A limiter that sees 5 ms ahead: nothing passes the ceiling (5 ms of latency). (late (the other tracks wait for it))

| Parameter | Id | Range | Default |
|---|---|---|---|
| Ceiling | `threshold` | -24 .. 0 dB | -1 dB |
| Release | `release` | 0.005 .. 2 s | 0.1 s |

### Compressor (`me.compressor`)

Turns loud parts down above the threshold; keyed by another track or bus it ducks (music under dialogue). (can be keyed by another track or bus)

| Parameter | Id | Range | Default |
|---|---|---|---|
| Threshold | `threshold` | -60 .. 0 dB | -18 dB |
| Ratio | `ratio` | 1 .. 20 :1 | 4 :1 |
| Attack | `attack` | 0.0001 .. 0.5 s | 0.01 s |
| Release | `release` | 0.005 .. 3 s | 0.2 s |
| Make-up | `makeup` | 0 .. 24 dB | 0 dB |
| Knee | `knee` | 0 .. 24 dB | 0 dB |

Presets: Gentle, Vocal, Drums, Ducking (set Driven by).

### Limiter (`me.limiter`)

Keeps every sample under the ceiling.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Ceiling | `threshold` | -24 .. 0 dB | -1 dB |
| Release | `release` | 0.005 .. 2 s | 0.1 s |

Presets: Safety, Loud, Soft.

## Filter

### EQ (`me.eq`)

Eight bands: bells, shelves, low and high cuts (12 or 24 dB per octave), notches.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Band 1: On | `band1.on` | off / on | off |
| Band 1: Type | `band1.type` | 0 Bell, 1 Low shelf, 2 High shelf, 3 Low cut 12 dB, 4 Low cut 24 dB, 5 High cut 12 dB, 6 High cut 24 dB, 7 Notch | Low cut 12 dB |
| Band 1: Frequency | `band1.frequency` | 20 .. 20000 Hz | 40 Hz |
| Band 1: Gain | `band1.gain` | -24 .. 24 dB | 0 dB |
| Band 1: Q | `band1.q` | 0.1 .. 18 | 0.707 |
| Band 2: On | `band2.on` | off / on | off |
| Band 2: Type | `band2.type` | 0 Bell, 1 Low shelf, 2 High shelf, 3 Low cut 12 dB, 4 Low cut 24 dB, 5 High cut 12 dB, 6 High cut 24 dB, 7 Notch | Low shelf |
| Band 2: Frequency | `band2.frequency` | 20 .. 20000 Hz | 120 Hz |
| Band 2: Gain | `band2.gain` | -24 .. 24 dB | 0 dB |
| Band 2: Q | `band2.q` | 0.1 .. 18 | 0.707 |
| Band 3: On | `band3.on` | off / on | off |
| Band 3: Type | `band3.type` | 0 Bell, 1 Low shelf, 2 High shelf, 3 Low cut 12 dB, 4 Low cut 24 dB, 5 High cut 12 dB, 6 High cut 24 dB, 7 Notch | Bell |
| Band 3: Frequency | `band3.frequency` | 20 .. 20000 Hz | 350 Hz |
| Band 3: Gain | `band3.gain` | -24 .. 24 dB | 0 dB |
| Band 3: Q | `band3.q` | 0.1 .. 18 | 0.707 |
| Band 4: On | `band4.on` | off / on | off |
| Band 4: Type | `band4.type` | 0 Bell, 1 Low shelf, 2 High shelf, 3 Low cut 12 dB, 4 Low cut 24 dB, 5 High cut 12 dB, 6 High cut 24 dB, 7 Notch | Bell |
| Band 4: Frequency | `band4.frequency` | 20 .. 20000 Hz | 900 Hz |
| Band 4: Gain | `band4.gain` | -24 .. 24 dB | 0 dB |
| Band 4: Q | `band4.q` | 0.1 .. 18 | 0.707 |
| Band 5: On | `band5.on` | off / on | off |
| Band 5: Type | `band5.type` | 0 Bell, 1 Low shelf, 2 High shelf, 3 Low cut 12 dB, 4 Low cut 24 dB, 5 High cut 12 dB, 6 High cut 24 dB, 7 Notch | Bell |
| Band 5: Frequency | `band5.frequency` | 20 .. 20000 Hz | 2200 Hz |
| Band 5: Gain | `band5.gain` | -24 .. 24 dB | 0 dB |
| Band 5: Q | `band5.q` | 0.1 .. 18 | 0.707 |
| Band 6: On | `band6.on` | off / on | off |
| Band 6: Type | `band6.type` | 0 Bell, 1 Low shelf, 2 High shelf, 3 Low cut 12 dB, 4 Low cut 24 dB, 5 High cut 12 dB, 6 High cut 24 dB, 7 Notch | Bell |
| Band 6: Frequency | `band6.frequency` | 20 .. 20000 Hz | 5000 Hz |
| Band 6: Gain | `band6.gain` | -24 .. 24 dB | 0 dB |
| Band 6: Q | `band6.q` | 0.1 .. 18 | 0.707 |
| Band 7: On | `band7.on` | off / on | off |
| Band 7: Type | `band7.type` | 0 Bell, 1 Low shelf, 2 High shelf, 3 Low cut 12 dB, 4 Low cut 24 dB, 5 High cut 12 dB, 6 High cut 24 dB, 7 Notch | High shelf |
| Band 7: Frequency | `band7.frequency` | 20 .. 20000 Hz | 10000 Hz |
| Band 7: Gain | `band7.gain` | -24 .. 24 dB | 0 dB |
| Band 7: Q | `band7.q` | 0.1 .. 18 | 0.707 |
| Band 8: On | `band8.on` | off / on | off |
| Band 8: Type | `band8.type` | 0 Bell, 1 Low shelf, 2 High shelf, 3 Low cut 12 dB, 4 Low cut 24 dB, 5 High cut 12 dB, 6 High cut 24 dB, 7 Notch | High cut 12 dB |
| Band 8: Frequency | `band8.frequency` | 20 .. 20000 Hz | 16000 Hz |
| Band 8: Gain | `band8.gain` | -24 .. 24 dB | 0 dB |
| Band 8: Q | `band8.q` | 0.1 .. 18 | 0.707 |

Presets: Flat, Low cut 80 Hz, Presence, Telephone, Air, Less mud.

### Filter (`me.filter`)

A resonant low-pass, high-pass, band-pass or notch that sweeps smoothly (drive its cutoff by a parameter).

| Parameter | Id | Range | Default |
|---|---|---|---|
| Mode | `mode` | 0 Low-pass, 1 High-pass, 2 Band-pass, 3 Notch | Low-pass |
| Cutoff | `cutoff` | 20 .. 20000 Hz | 2000 Hz |
| Resonance | `resonance` | 0 .. 1 (0 .. 100 %) | 0.2 (20 %) |
| Slope | `slope` | 0 12 dB / octave, 1 24 dB / octave | 12 dB / octave |

Presets: Low-pass, closing, High-pass, Wah, Radio, Notch.

### Low-pass (`me.lowpass`)

Lets the lows through, takes the highs away above its frequency.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Frequency | `frequency` | 20 .. 20000 Hz | 1000 Hz |
| Resonance (Q) | `q` | 0.1 .. 18 | 0.707 |

Presets: Darker, Telephone top, Behind a wall.

### High-pass (`me.highpass`)

Lets the highs through, takes the lows away below its frequency.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Frequency | `frequency` | 20 .. 20000 Hz | 1000 Hz |
| Resonance (Q) | `q` | 0.1 .. 18 | 0.707 |

Presets: Rumble, Thin.

### EQ band (`me.peak`)

Raises or lowers a band of frequencies around its frequency.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Frequency | `frequency` | 20 .. 20000 Hz | 1000 Hz |
| Width (Q) | `q` | 0.1 .. 18 | 0.707 |
| Gain | `gain` | -24 .. 24 dB | 0 dB |

### Low shelf (`me.lowShelf`)

Raises or lowers everything below its frequency.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Frequency | `frequency` | 20 .. 20000 Hz | 1000 Hz |
| Width (Q) | `q` | 0.1 .. 18 | 0.707 |
| Gain | `gain` | -24 .. 24 dB | 0 dB |

### High shelf (`me.highShelf`)

Raises or lowers everything above its frequency.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Frequency | `frequency` | 20 .. 20000 Hz | 1000 Hz |
| Width (Q) | `q` | 0.1 .. 18 | 0.707 |
| Gain | `gain` | -24 .. 24 dB | 0 dB |

## Meter

### Spectrum analyzer (`me.analyzer`)

Shows the spectrum of what passes; changes nothing.

| Parameter | Id | Range | Default |
|---|---|---|---|

### Loudness meter (`me.loudness`)

Momentary, short-term and integrated loudness (LUFS), loudness range and true peak; changes nothing.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Reset | `reset` | off / on | off |

## Modulation

### Chorus (`me.chorus`)

Thickens the sound with a slowly moving copy.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Rate | `rate` | 0.02 .. 5 Hz | 0.4 Hz |
| Depth | `depth` | 0 .. 0.012 s | 0.003 s |
| Delay | `delay` | 0.002 .. 0.03 s | 0.012 s |
| Feedback | `feedback` | 0 .. 0.9 (0 .. 90 %) | 0 (0 %) |
| Mix | `mix` | 0 .. 1 (0 .. 100 %) | 0.5 (50 %) |

Presets: Subtle, Wide, Thick.

### Flanger (`me.flanger`)

A sweeping comb: the jet sound.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Rate | `rate` | 0.02 .. 5 Hz | 0.2 Hz |
| Depth | `depth` | 0 .. 0.005 s | 0.002 s |
| Delay | `delay` | 0.0001 .. 0.01 s | 0.001 s |
| Feedback | `feedback` | -0.95 .. 0.95 (-95 .. 95 %) | 0.6 (60 %) |
| Mix | `mix` | 0 .. 1 (0 .. 100 %) | 0.5 (50 %) |

Presets: Jet, Slow sweep, Metallic.

### Phaser (`me.phaser`)

Moving notches from a chain of all-passes.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Rate | `rate` | 0.02 .. 5 Hz | 0.3 Hz |
| Depth | `depth` | 0 .. 1 (0 .. 100 %) | 0.7 (70 %) |
| Center | `center` | 200 .. 5000 Hz | 1000 Hz |
| Stages | `stages` | 0 4, 1 6, 2 8, 3 12 | 6 |
| Feedback | `feedback` | 0 .. 0.9 (0 .. 90 %) | 0.4 (40 %) |
| Mix | `mix` | 0 .. 1 (0 .. 100 %) | 0.5 (50 %) |

Presets: Classic, Deep, Slow.

### Tremolo / auto-pan (`me.tremolo`)

The level (or the side) moves with an oscillator, synced to the tempo when the event has one.

| Parameter | Id | Range | Default |
|---|---|---|---|
| Rate | `rate` | 0.1 .. 20 Hz | 5 Hz |
| Sync | `sync` | 0 Off, 1 1/1, 2 1/2, 3 1/4, 4 1/4 dotted, 5 1/4 triplet, 6 1/8, 7 1/8 dotted, 8 1/8 triplet, 9 1/16, 10 1/32 | Off |
| Depth | `depth` | 0 .. 1 (0 .. 100 %) | 0.5 (50 %) |
| Shape | `shape` | 0 Sine, 1 Triangle, 2 Square | Sine |
| Auto-pan | `autopan` | off / on | off |

Presets: Slow, Fast, Auto-pan.

## Pitch

### Pitch shifter (`me.pitchShift`)

Changes the pitch without changing the length. (late (the other tracks wait for it))

| Parameter | Id | Range | Default |
|---|---|---|---|
| Pitch | `semitones` | -24 .. 24 st | 0 st |
| Fine | `cents` | -100 .. 100 ct | 0 ct |
| Mix | `mix` | 0 .. 1 (0 .. 100 %) | 1 (100 %) |

Presets: Octave up, Octave down, Fifth up, Detune.

## Space

### Room reverb (`me.roomReverb`)

A dense, smooth reverb: size, decay, pre-delay, damping, modulation. (rings on after its input stops, stereo)

| Parameter | Id | Range | Default |
|---|---|---|---|
| Decay | `decay` | 0.1 .. 20 s | 1.8 s |
| Size | `size` | 0.3 .. 2 (30 .. 200 %) | 1 (100 %) |
| Pre-delay | `predelay` | 0 .. 0.2 s | 0.02 s |
| Damping | `damping` | 0 .. 1 (0 .. 100 %) | 0.4 (40 %) |
| Modulation | `modulation` | 0 .. 1 (0 .. 100 %) | 0.3 (30 %) |
| Low cut | `lowcut` | 20 .. 1000 Hz | 80 Hz |
| High cut | `highcut` | 1000 .. 20000 Hz | 12000 Hz |
| Width | `width` | 0 .. 1 (0 .. 100 %) | 1 (100 %) |
| Mix | `mix` | 0 .. 1 (0 .. 100 %) | 0.25 (25 %) |

Presets: Small room, Hall, Cathedral, Plate, Cave.

### Convolution reverb (`me.convolution`)

The reverb of a recorded space: an impulse response from Audio/Sources. (rings on after its input stops, late (the other tracks wait for it), stereo)

| Parameter | Id | Range | Default |
|---|---|---|---|
| Mix | `mix` | 0 .. 1 (0 .. 100 %) | 1 (100 %) |
| Gain | `gain` | -24 .. 24 dB | 0 dB |

### Reverb (`me.reverb`)

A room's reverberation (use mix 100% on a bus other buses and tracks send to). (rings on after its input stops, stereo)

| Parameter | Id | Range | Default |
|---|---|---|---|
| Decay | `decay` | 0.1 .. 20 s | 1.5 s |
| Damping | `damping` | 0 .. 1 | 0.5 |
| Mix | `mix` | 0 .. 1 (0 .. 100 %) | 0.25 (25 %) |

Presets: Room, Hall, On a send bus.

### Delay (`me.delay`)

Echoes: synced to the tempo, ping-pong between the sides, darker and thinner as they repeat. (rings on after its input stops)

| Parameter | Id | Range | Default |
|---|---|---|---|
| Time | `time` | 0.001 .. 4 s | 0.3 s |
| Feedback | `feedback` | 0 .. 0.95 (0 .. 95 %) | 0.3 (30 %) |
| Mix | `mix` | 0 .. 1 (0 .. 100 %) | 0.25 (25 %) |
| Sync | `sync` | 0 Off, 1 1/1, 2 1/2, 3 1/4, 4 1/4 dotted, 5 1/4 triplet, 6 1/8, 7 1/8 dotted, 8 1/8 triplet, 9 1/16, 10 1/32 | Off |
| Ping-pong | `pingpong` | off / on | off |
| Low cut | `lowcut` | 20 .. 2000 Hz | 20 Hz |
| High cut | `highcut` | 1000 .. 20000 Hz | 20000 Hz |

Presets: Slapback, Echo, Ping-pong (1/8 dotted), Tape.

## Spatial

### Panner (`me.panner`)

3D by equal-power stereo panning and the event's distance attenuation. (spatial (3D to stereo))

| Parameter | Id | Range | Default |
|---|---|---|---|
| Spatial blend | `blend` | 0 .. 1 (0 .. 100 %) | 1 (100 %) |
| HRTF (headphones) | `hrtf` | off / on | on |
| Air absorption | `airAbsorption` | off / on | on |
| Occlusion | `occlusion` | off / on | on |
| Reverb from the geometry | `reverb` | off / on | on |
| Own reflections | `reflections` | 0 .. 4 (0 .. 400 %) | 0 (0 %) |

## Utility

### Gain (`me.gain`)

Turns the sound up or down (and can flip its phase).

| Parameter | Id | Range | Default |
|---|---|---|---|
| Gain | `gain` | -60 .. 24 dB | 0 dB |
| Invert phase | `invert` | off / on | off |

Presets: Unity, -6 dB, +6 dB, Phase flip.

### Stereo (`me.stereo`)

Stereo width, balance, swapping and summing the channels. (stereo)

| Parameter | Id | Range | Default |
|---|---|---|---|
| Pan | `pan` | -1 .. 1 | 0 |
| Width | `width` | 0 .. 2 (0 .. 200 %) | 1 (100 %) |
| Swap channels | `swap` | off / on | off |
| Mono | `mono` | off / on | off |

Presets: Wide, Narrow, Mono, Swap left and right.
