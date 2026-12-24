# Audio: Music

Instruments for [Audio](package:me.audio): a **synthesizer** and a **sampler**. An instrument track of an audio event
plays its note clips with one of them (Audio Designer: double-click empty space → *Notes*); a double-click on the clip
opens its notes with a keyboard to play (a piano roll and a step sequencer, see the Audio package's page). Like everything else in an event, an
instrument's knobs can be modulated, its track has an effect chain and sends, and it works the same in the editor's
preview and in the game.

## Synthesizer

A subtractive synthesizer, light enough for many voices:

| Group | Knobs |
|---|---|
| Oscillators | two oscillators (saw, square, triangle, sine; band-limited), the second tuned in semitones and cents, their mix, pulse width, a sub oscillator an octave down, noise |
| Unison | up to 7 copies of each voice, spread in pitch and across the stereo field |
| Filter | low-pass, high-pass or band-pass, cutoff, resonance, how far its envelope opens it (octaves), key tracking |
| Amplitude, Filter envelope | attack, decay, sustain, release |
| LFO | sine, triangle, square or random steps, rate, to pitch, cutoff and level |
| Voices | glide, mono (one voice, legato: a new note glides without restarting the envelopes), the voice limit, velocity, gain |

Presets: *Bass*, *Pad*, *Lead*, *Pluck*, *Keys*, *Sine*. When more notes play than the voice limit allows, the oldest
(a releasing one first) gives way, fading out over 5 ms, so it never clicks.

## Sampler

Sounds of the project (Audio/Sources) mapped over keys and velocities. Each **zone** has a sound, a key range, the
key it plays at its own pitch (root), a velocity range, tune and gain, a loop (start and end in seconds; the loop is
crossfaded by *Loop crossfade*) and a round-robin group (zones of one group with the same ranges take turns, so a
repeated note does not sound like a machine gun). Knobs: an envelope (attack, hold, decay, sustain, release), a
filter, velocity, tune, glide, the voice limit, gain.

- **Drum kit**: each key plays its sound at its own pitch, to its end; a **choke group** stops the other sounds of the
  group (an open hi-hat stopped by the closed one). The step sequencer shows the kit's sounds as its rows.
- **Map a folder**: every sound of a folder of Audio/Sources becomes a zone: in a drum kit one key each from C2 (36)
  up; otherwise by the note in each file's name (`Piano_C4.wav`), each zone reaching half way to its neighbours.
- **Import** an instrument from another format: put the file into the project's `Audio/` folder and pick it in
  *Import*. **SFZ** (a sensible subset: `<control>`, `<global>`, `<master>`, `<group>`, `<region>` with `sample`,
  `key`, `lokey` / `hikey`, `pitch_keycenter`, `lovel` / `hivel`, `tune`, `transpose`, `volume`, `loop_mode`,
  `loop_start` / `loop_end`, `seq_length`, `group` / `off_by`) copies its samples to `Audio/Sources/<name>/`.
  **SoundFont 2** (.sf2): choose a preset; its samples are written to `Audio/Sources/<name>/<preset>/` as WAV files,
  a zone per region. After that the instrument is sounds of the project like any other: no SoundFont is needed at run
  time.

## Presets

The device of an instrument track has *Save instrument* and *Load instrument*: instruments of your own as files of the
project (`Audio/Instruments/*.audioinstrument`), for other events. Effect chains are kept the same way (*Save chain*,
`Audio/Presets/*.audiofx`).

## Cost

A song of 16 bars with drums (the sampler), bass, a pad of 5 unison voices and a lead (the synthesizer), effects on the
tracks and a compressor and limiter on the event takes about a tenth of one core while it plays; an instrument costs
nothing while none of its notes sounds.
