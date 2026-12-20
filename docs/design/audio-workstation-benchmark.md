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
