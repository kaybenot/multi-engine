# Audio workstation: measurements

Measurements of the [audio workstation](audio-workstation.md) work. Tool: `audio_bench` (`packages/me.audio/tests/
AudioBench.cpp`), Release, MSVC 14.51, AMD Ryzen 7 5800X, no device: 48 kHz, blocks of 512 samples (10.67 ms of
sound), 100 blocks of warm-up, then 600 timed blocks. "Mix" is the audio thread's time for one block
(`readFrames`); "tick" is `update()`, which without a device runs the control thread's tick (timelines,
parameters, voice selection). Each table is the second of two runs; the runs agree within a few percent.

## Targets

From the task, checked after every stage:

| Target | Scene | Limit |
|---|---|---|
| An event without effects costs no more than before | `oneshots-64`, `oneshots-256` (and the 3D / stereo variants) | baseline + 3% |
| 32 instances, each with EQ + compressor + delay | `chains-32` (per-instance chains from stage 2) | well under 15% of real time of one core |
| A "song": 12 tracks, 3 synthesizers x 8 voices, 4 samplers, 20 effects | `song` (from stage 6) | under 20% |
| A virtual instance processes no effects and synthesizes no notes | `virtual-1000` and later scenes with chains | mix time of the real voices only |

## Stage 0: baseline (commit `1e77e7f`, before any change)

| Scene | What | Voices (virtual) | Mix avg ms | 99% ms | Worst ms | % of real time | Tick avg ms | Tick worst ms |
|---|---|---|---|---|---|---|---|---|
| oneshots-64 | 64 sounds, 2D, mono | 64 (0) | 0.297 | 0.417 | 0.671 | 2.8% | 0.006 | 0.113 |
| oneshots-256 | 256 sounds, 2D, mono | 256 (0) | 1.127 | 1.322 | 1.433 | 10.6% | 0.024 | 0.055 |
| oneshots-64-3d | 64 sounds, 3D (built-in panner), mono | 64 (0) | 0.551 | 0.691 | 0.756 | 5.2% | 0.008 | 0.018 |
| oneshots-256-3d | 256 sounds, 3D (built-in panner), mono | 256 (0) | 2.172 | 2.498 | 2.821 | 20.4% | 0.037 | 0.074 |
| oneshots-256-stereo | 256 sounds, 2D, stereo | 256 (0) | 1.242 | 1.459 | 1.698 | 11.6% | 0.024 | 0.115 |
| chains-32 | 32 sounds, each with EQ (3 bands) + compressor + delay | 32 (0) | 0.652 | 0.809 | 0.921 | 6.1% | 0.004 | 0.024 |
| chain-shared | 32 sounds into one bus with EQ (3 bands) + compressor + delay | 32 (0) | 0.294 | 0.348 | 0.387 | 2.8% | 0.004 | 0.009 |
| virtual-1000 | 1000 3D sounds, 64 voices (936 virtual) | 64 (936) | 0.553 | 0.651 | 0.754 | 5.2% | 0.085 | 0.160 |
| automation-100 | 100 sounds, volume + pitch automation on a moving parameter | 100 (0) | 0.544 | 0.848 | 0.920 | 5.1% | 0.013 | 0.054 |

What it says:

- **A plain voice costs about 4.4 µs per block** (`ma_sound` + the instance's group): 256 of them take 10.6% of
  a core. Stereo adds 10%.
- **The panner's node per 3D instance costs about as much again** (64 voices: 0.30 → 0.55 ms; 256: 1.13 →
  2.17 ms). One extra graph node per instance is not free: a chain per track as graph nodes (one group and one
  node per track per instance) would multiply that. This is the measurement behind decision D1 (one `EventNode`
  per instance that renders tracks and chains inside).
- **chains-32 today**: each instance plays into a bus of its own with the chain (the only place a chain can be
  before stage 2): 6.1%. Per-instance chains in stage 2 must stay well under 15% (target) and should come close to
  this number minus the 32 bus faders.
- **Virtual instances** cost the control thread about 0.08 µs each per tick and nothing on the audio thread
  (`virtual-1000` mixes like `oneshots-64-3d`).
- **The control tick** stays under 0.1 ms on average in every scene; its worst case is noise of the machine.

## Stage 1: the event renderer (`EventNode`)

One node per real instance renders its clips (decoded data read directly, offset, reverse, fade curves) instead of
a `ma_sound` per voice and a group per instance.

| Scene | What | Voices (virtual) | Mix avg ms | 99% ms | Worst ms | % of real time | Tick avg ms | Tick worst ms |
|---|---|---|---|---|---|---|---|---|
| oneshots-64 | 64 sounds, 2D, mono | 64 (0) | 0.210 | 0.409 | 3.113 | 2.0% | 0.006 | 0.050 |
| oneshots-256 | 256 sounds, 2D, mono | 256 (0) | 0.757 | 1.403 | 1.408 | 7.1% | 0.025 | 0.057 |
| oneshots-64-3d | 64 sounds, 3D (built-in panner), mono | 64 (0) | 0.271 | 0.433 | 0.459 | 2.5% | 0.007 | 0.016 |
| oneshots-256-3d | 256 sounds, 3D (built-in panner), mono | 256 (0) | 1.106 | 1.858 | 1.868 | 10.4% | 0.035 | 0.150 |
| oneshots-256-stereo | 256 sounds, 2D, stereo | 256 (0) | 0.802 | 1.083 | 1.163 | 7.5% | 0.026 | 0.146 |
| chains-32 | 32 sounds, each with EQ (3 bands) + compressor + delay | 32 (0) | 0.540 | 0.785 | 3.691 | 5.1% | 0.005 | 0.028 |
| chain-shared | 32 sounds into one bus with EQ (3 bands) + compressor + delay | 32 (0) | 0.162 | 0.311 | 0.516 | 1.5% | 0.004 | 0.115 |
| virtual-1000 | 1000 3D sounds, 64 voices (936 virtual) | 64 (936) | 0.284 | 0.464 | 0.541 | 2.7% | 0.092 | 0.238 |
| automation-100 | 100 sounds, volume + pitch automation on a moving parameter | 100 (0) | 0.293 | 0.414 | 0.502 | 2.7% | 0.013 | 0.090 |

Against the baseline (average mix time):

| Scene | Stage 0 | Stage 1 | Change |
|---|---|---|---|
| oneshots-64 | 0.297 ms | 0.210 ms | -29% |
| oneshots-256 | 1.127 ms | 0.757 ms | -33% |
| oneshots-64-3d | 0.551 ms | 0.271 ms | -51% |
| oneshots-256-3d | 2.172 ms | 1.106 ms | -49% |
| oneshots-256-stereo | 1.242 ms | 0.802 ms | -35% |
| virtual-1000 | 0.553 ms | 0.284 ms | -49% |
| automation-100 | 0.544 ms | 0.293 ms | -46% |

The scenes with bus chains change little (the chains are the same code; the voices feeding them got cheaper).
The single worst blocks of 3 ms in two scenes are the machine (they do not repeat between runs; the 99th percentile
stays near the average).

## Stage 2: effect chains, the spatializer as an element

Chains on tracks, events and buses (`EffectChain`), the nine effects of the mixer as plugins, the spatializer as the
last element of a 3D event's chain. New scenes: `chains-32` is now 32 instances with the chain in their own event
(the target), `chains-32-buses` the stage-0 way (a bus per instance), `virtual-1000-chains` 1000 instances with that
chain and 64 voices.

| Scene | What | Voices (virtual) | Mix avg ms | 99% ms | Worst ms | % of real time | Tick avg ms | Tick worst ms |
|---|---|---|---|---|---|---|---|---|
| oneshots-64 | 64 sounds, 2D, mono | 64 (0) | 0.194 | 0.367 | 0.501 | 1.8% | 0.006 | 0.058 |
| oneshots-256 | 256 sounds, 2D, mono | 256 (0) | 0.724 | 1.355 | 1.450 | 6.8% | 0.026 | 0.056 |
| oneshots-64-3d | 64 sounds, 3D (built-in panner), mono | 64 (0) | 0.313 | 0.464 | 0.552 | 2.9% | 0.009 | 0.058 |
| oneshots-256-3d | 256 sounds, 3D (built-in panner), mono | 256 (0) | 1.228 | 1.683 | 1.960 | 11.5% | 0.044 | 0.148 |
| oneshots-256-stereo | 256 sounds, 2D, stereo | 256 (0) | 0.770 | 1.309 | 1.548 | 7.2% | 0.026 | 0.097 |
| chains-32 | 32 3D sounds, each with EQ (3 bands) + compressor + delay in its event's chain | 32 (0) | 0.475 | 0.582 | 0.605 | 4.4% | 0.011 | 0.044 |
| chains-32-buses | 32 3D sounds, each into a bus of its own with EQ (3 bands) + compressor + delay | 32 (0) | 0.660 | 0.835 | 1.042 | 6.2% | 0.005 | 0.035 |
| virtual-1000-chains | 1000 3D sounds with that chain, 64 voices (936 virtual) | 64 (936) | 0.949 | 1.198 | 1.308 | 8.9% | 0.105 | 0.195 |
| chain-shared | 32 sounds into one bus with EQ (3 bands) + compressor + delay | 32 (0) | 0.178 | 0.229 | 0.309 | 1.7% | 0.004 | 0.039 |
| virtual-1000 | 1000 3D sounds, 64 voices (936 virtual) | 64 (936) | 0.315 | 0.474 | 0.627 | 3.0% | 0.088 | 0.224 |
| automation-100 | 100 sounds, volume + pitch automation on a moving parameter | 100 (0) | 0.281 | 0.327 | 0.404 | 2.6% | 0.013 | 0.025 |

- **Events without effects** cost what they cost in stage 1 (2D) or a little more (3D: 1.23 ms for 256 instead of
  1.11 ms, the fader and spatializer are elements of a chain now; a chain of only those two runs on a direct path
  without planar copies). Against the baseline both stay well under it: 256 sounds 2D 6.8% (baseline 10.6%), 3D
  11.5% (baseline 20.4%). Target met.
- **32 instances with EQ + compressor + delay**: 4.4% of a core (target: well under 15%), cheaper than the same
  chains on 32 buses (6.2%).
- **Virtual instances process no effects**: 1000 instances with that chain and 64 voices cost what 64 real chains
  cost (0.95 ms, about twice `chains-32`); the 936 virtual ones add only the control tick's 0.1 ms.
- Steam Audio, 64 sounds in a room (`steamaudio_bench`): 0.54 ms (stage 0, after the audio-engine work: 0.82 ms).

## Stage 3: the effect set

The scenes again with the stage 3 code (the compressor's knee, the delay's sync, ping-pong and filters, track
sidechains, latency alignment of tracks). The first run was 20% slower in the chain scenes: the compressor and the
delay checked their new options per sample. Both now take the path of 0.4 when the new options are off (hard knee;
no filter and no ping-pong), and the scenes are back where stage 2 left them. The 2D one-shots vary between runs by
about 0.1 ms (0.74 to 0.82 ms here) with the same code.

| Scene | What | Voices (virtual) | Mix avg ms | 99% ms | Worst ms | % of real time | Tick avg ms | Tick worst ms |
|---|---|---|---|---|---|---|---|---|
| oneshots-64 | 64 sounds, 2D, mono | 64 (0) | 0.236 | 0.385 | 0.410 | 2.2% | 0.007 | 0.046 |
| oneshots-256 | 256 sounds, 2D, mono | 256 (0) | 0.823 | 1.496 | 1.836 | 7.7% | 0.030 | 0.185 |
| oneshots-64-3d | 64 sounds, 3D (built-in panner), mono | 64 (0) | 0.367 | 0.548 | 0.628 | 3.4% | 0.011 | 0.161 |
| oneshots-256-3d | 256 sounds, 3D (built-in panner), mono | 256 (0) | 1.233 | 1.558 | 1.675 | 11.6% | 0.042 | 0.086 |
| oneshots-256-stereo | 256 sounds, 2D, stereo | 256 (0) | 0.832 | 1.181 | 1.724 | 7.8% | 0.027 | 0.113 |
| chains-32 | 32 3D sounds, each with EQ (3 bands) + compressor + delay in its event's chain | 32 (0) | 0.482 | 0.779 | 1.129 | 4.5% | 0.025 | 0.201 |
| chains-32-buses | 32 3D sounds, each into a bus of its own with EQ (3 bands) + compressor + delay | 32 (0) | 0.650 | 0.797 | 0.839 | 6.1% | 0.006 | 0.033 |
| virtual-1000-chains | 1000 3D sounds with that chain, 64 voices (936 virtual) | 64 (936) | 0.949 | 1.234 | 1.308 | 8.9% | 0.131 | 0.253 |
| chain-shared | 32 sounds into one bus with EQ (3 bands) + compressor + delay | 32 (0) | 0.185 | 0.245 | 0.287 | 1.7% | 0.004 | 0.011 |
| virtual-1000 | 1000 3D sounds, 64 voices (936 virtual) | 64 (936) | 0.322 | 0.482 | 0.509 | 3.0% | 0.087 | 0.166 |
| automation-100 | 100 sounds, volume + pitch automation on a moving parameter | 100 (0) | 0.295 | 0.442 | 0.507 | 2.8% | 0.013 | 0.024 |

Every effect on its own, one block of 512 frames at 48 kHz (`audio_bench --effects`): its default settings, the EQ
with all eight bands on, the convolution reverb without an impulse response (with one, its cost grows with the
response's length: one complex multiply-add per partition of 128 frames and frequency bin).

| Effect | Mono us / block | Stereo us / block | % of real time (stereo) |
|---|---|---|---|
| me.gain | 0.5 | 1.0 | 0.01% |
| me.stereo | - | 1.0 | 0.01% |
| me.eq | 10.3 | 20.5 | 0.19% |
| me.filter | 2.7 | 4.7 | 0.04% |
| me.gate | 2.2 | 2.5 | 0.02% |
| me.multiband | 24.6 | 49.3 | 0.46% |
| me.lookaheadLimiter | 30.6 | 31.3 | 0.29% |
| me.roomReverb | - | 33.3 | 0.31% |
| me.convolution | - | 2.1 | 0.02% |
| me.chorus | 6.9 | 13.2 | 0.12% |
| me.flanger | 6.9 | 13.4 | 0.13% |
| me.phaser | 24.4 | 45.5 | 0.43% |
| me.tremolo | 4.1 | 4.5 | 0.04% |
| me.distortion | 9.6 | 13.8 | 0.13% |
| me.bitcrusher | 1.0 | 1.7 | 0.02% |
| me.pitchShift | 8.1 | 12.6 | 0.12% |
| me.analyzer | 0.5 | 1.0 | 0.01% |
| me.loudness | 2.8 | 4.9 | 0.05% |
| me.lowpass | 1.3 | 2.6 | 0.02% |
| me.highpass | 1.3 | 2.6 | 0.02% |
| me.peak | 1.3 | 2.6 | 0.02% |
| me.lowShelf | 1.4 | 2.6 | 0.02% |
| me.highShelf | 1.6 | 3.1 | 0.03% |
| me.compressor | 5.9 | 6.2 | 0.06% |
| me.limiter | 1.2 | 1.8 | 0.02% |
| me.reverb | - | 14.0 | 0.13% |
| me.delay | 0.5 | 1.1 | 0.01% |
| me.panner | 3.5 | 3.7 | 0.04% |

- **All of them together** on one stereo track would take about 3% of a core; most cost well under 0.1% each.
- **The dearest** are the multiband compressor (three bands of two Linkwitz-Riley crossovers), the phaser (up to 12
  all-passes per channel) and the room reverb (8 delay lines with a Householder matrix): 0.3 to 0.5% each.
- **Meters cost nothing while no one looks**: the spectrum analyzer computes its FFT only while the editor reads
  it.

## Stage 4: modulation

A new scene, `mods-32`: the 32 instances of `chains-32`, each with five modulations (an LFO on the EQ's gain, an
envelope on the volume, a curve in time on the track's volume, a curve against `Distance` on the pitch, a follower
on the delay's mix).

| Scene | What | Voices (virtual) | Mix avg ms | 99% ms | Worst ms | % of real time | Tick avg ms | Tick worst ms |
|---|---|---|---|---|---|---|---|---|
| oneshots-64 | 64 sounds, 2D, mono | 64 (0) | 0.232 | 0.398 | 0.452 | 2.2% | 0.007 | 0.081 |
| oneshots-256 | 256 sounds, 2D, mono | 256 (0) | 0.841 | 1.402 | 1.555 | 7.9% | 0.030 | 0.187 |
| oneshots-64-3d | 64 sounds, 3D (built-in panner), mono | 64 (0) | 0.347 | 0.510 | 0.622 | 3.3% | 0.014 | 0.047 |
| oneshots-256-3d | 256 sounds, 3D (built-in panner), mono | 256 (0) | 1.355 | 1.750 | 1.947 | 12.7% | 0.072 | 0.221 |
| oneshots-256-stereo | 256 sounds, 2D, stereo | 256 (0) | 0.888 | 1.563 | 1.791 | 8.3% | 0.030 | 0.079 |
| chains-32 | 32 3D sounds, each with EQ (3 bands) + compressor + delay in its event's chain | 32 (0) | 0.500 | 0.669 | 1.067 | 4.7% | 0.027 | 0.080 |
| chains-32-buses | 32 3D sounds, each into a bus of its own with EQ (3 bands) + compressor + delay | 32 (0) | 0.665 | 0.815 | 0.856 | 6.2% | 0.008 | 0.023 |
| mods-32 | chains-32 with 5 modulations per instance (LFO, envelope, time curve, Distance curve, follower) | 32 (0) | 0.535 | 0.845 | 0.986 | 5.0% | 0.029 | 0.126 |
| virtual-1000-chains | 1000 3D sounds with that chain, 64 voices (936 virtual) | 64 (936) | 1.006 | 1.441 | 5.027 | 9.4% | 0.161 | 0.948 |
| chain-shared | 32 sounds into one bus with EQ (3 bands) + compressor + delay | 32 (0) | 0.196 | 0.287 | 0.330 | 1.8% | 0.007 | 0.015 |
| virtual-1000 | 1000 3D sounds, 64 voices (936 virtual) | 64 (936) | 0.343 | 0.434 | 0.533 | 3.2% | 0.094 | 0.205 |
| automation-100 | 100 sounds, volume + pitch automation on a moving parameter | 100 (0) | 0.323 | 0.474 | 0.698 | 3.0% | 0.015 | 0.085 |

- **Five modulations per instance cost 0.035 ms for 32 instances** (0.535 against 0.500 ms): about 0.2 microseconds
  per modulation per block, the curves against parameters included (their evaluation on the control thread is
  inside the tick's 0.028 ms).
- **Events without modulations** run the code of stage 3: the node checks for a program once per block.

## Stage 6: a song

`music_bench` (package me.audio.music): 16 bars at 120 bpm with drums (the sampler as a drum kit: kick, snare and
16th-note hats), bass (the synthesizer, mono, filter envelope), a pad (the synthesizer, 5 unison voices, four-note
chords, room reverb), a lead (the synthesizer with a delay; a layer brought in by Intensity), EQ and compressor on the
drums, a compressor and the look-ahead limiter on the event, and the pad's cutoff modulated by Intensity.

| Scene | What | Mix avg ms | 99% ms | Worst ms | % of real time |
|---|---|---|---|---|---|
| song | 16 bars: drums (sampler), bass, pad (5 unison), lead (synth), EQ / compressor / reverb / delay, compressor + limiter, Intensity modulation | 0.978 | 1.570 | 2.097 | 9.2% |

The target was under 20% of a core: met with room. Most of it is the pad: 4 notes x 5 unison voices x 2 oscillators,
each voice with its own filter computed per sample.

## Stage 7: baking and the Vorbis codec

`music_bench` again (the song of stage 6), then the same song as a build plays it: the tracks that sound the same
every time rendered into one Ogg Vorbis sound (q0.5) and streamed. With Intensity modulating the pad's cutoff and
bringing in the lead, Auto bakes drums and bass; Always also bakes the pad (at the parameter's default) and keeps the
lead, a layer, live. The numbers of the live song are a little lower than in stage 6 (0.88 against 0.98 ms): the same
code but for the instrument tracks' gain, measured on another run; take the difference as noise.

| Scene | What | Mix avg ms | 99% ms | Worst ms | % of real time |
|---|---|---|---|---|---|
| song | 16 bars: drums (sampler), bass, pad (5 unison), lead (synth), EQ / compressor / reverb / delay, compressor + limiter, Intensity modulation | 0.880 | 1.266 | 1.825 | 8.2% |
| song-baked | the song baked (Auto: 2 of 4 tracks into a streamed Ogg Vorbis, pad and lead live) | 0.797 | 1.191 | 1.515 | 7.5% |
| song-baked-always | the song baked (Always: 3 of 4 tracks, the lead layer live) | 0.117 | 0.197 | 0.330 | 1.1% |

The pad is most of the song's cost, so baking it is what pays; a pad that follows a parameter stays live under Auto.
Decoding the stream runs on miniaudio's job thread, not in these numbers: about 52 ms per 32 s of audio (below).

The whole mix (32 s, Intensity 1) encoded at Vorbis qualities, against 16-bit WAV. The error column is the
waveform difference, which a perceptual codec does not try to keep small (it is no measure of how it sounds); it is
there to show that the files decode to the same music in the same place.

| Format | Size (kB) | kbit/s | Error (dB under the signal) | Decoding 32 s (ms) |
|---|---|---|---|---|
| WAV 16-bit | 6000 | 1536 | - | 4.6 |
| Ogg Vorbis q0.0 | 245 | 63 | 15.6 | 39.2 |
| Ogg Vorbis q0.3 | 403 | 103 | 19.3 | 46.6 |
| Ogg Vorbis q0.5 | 561 | 144 | 21.4 | 52.0 |
| Ogg Vorbis q0.8 | 954 | 244 | 28.3 | 59.3 |

Decision (D7): baked sounds are Vorbis at q0.5 by default (a tenth of WAV, about a third of what ADPCM would take, without
ADPCM's hiss on quiet passages); the quality is a project setting. Decoding costs about 0.16% of a core per stream.
Costs measurement itself (`AudioEngine::costs()`, a clock read per event, track and effect) is off unless the Audio
Profiler is open.

## Stage 8: a C# effect under the garbage collector

What a managed effect would live with: a thread processes a 512-frame block (a biquad over stereo, no allocation)
every 10.67 ms while a game thread allocates arrays of 16 B .. 4 kB at a fixed rate and keeps 1% of them (a list of
up to 50000). .NET 8, workstation concurrent GC, 3000 blocks (32 s). Measured: how long after a block was due it was
finished (GC pauses stop every managed thread, this one too).

| Garbage | Avg ms | 99% ms | 99.9% ms | Worst ms | Late blocks | GCs (gen 0 / gen 2) |
|---|---|---|---|---|---|---|
| none | 0.003 | 0.005 | 0.011 | 0.546 | 0 | 0 / 0 |
| 50 MB/s | 0.004 | 0.005 | 0.163 | 1.026 | 0 | 98 / 3 |
| 200 MB/s | 0.004 | 0.008 | 0.154 | 0.567 | 0 | 391 / 5 |
| 800 MB/s | 0.008 | 0.086 | 0.419 | 5.775 | 0 | 1559 / 9 |

No block was late, but at 800 MB/s one waited 5.8 ms, half a block, and the heap here is small: a game's gen-2
collections over a larger heap pause longer. Decision in the design note (stage 8): effects stay C++.
