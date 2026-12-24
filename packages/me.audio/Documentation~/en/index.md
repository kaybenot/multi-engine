# Audio

Game sound, designed in the editor and kept as a sound project inside the game project. Everything about sound lives in the project's own **`Audio/`** folder, next to `Assets/` and `Scripts/`. Game code does not play files, it plays **audio events** (`.audioevent`). An event is a small timeline: tracks of clips, parameters game code sets, automation, conditions and a loop region, and around it volume, pitch, randomization, 3D distance and voice limits.

| Where | What happens |
|---|---|
| editor | the `Audio/` folder, the **Audio Designer** window (events as timelines), the **Sound Graph** window (sounds made from nodes), the event inspector with previews (in 3D too), the **Audio Mixer** window (buses and snapshots), Project Settings → Audio, emitter range circles in the scene view |
| server | plays nothing. It sets the [AudioEmitter](api:AudioEmitter) and [AudioParameters](api:AudioParameters) components, which replicate like any component, and sends one-shots to the players in range ([Audio.PlayOneShot](api:Audio.PlayOneShot)) |
| client | plays the emitters' events, those of [Audio.PlayOneShot](api:Audio.PlayOneShot) / [Audio.Start](api:Audio.Start) and those the server sends, hears through the [AudioListener](api:AudioListener) (or the camera) |
| audio thread | miniaudio decodes and mixes sample-accurately, and 3D sounds go through the spatializer: Steam Audio (package `me.audio.steamaudio`) or the built-in panner |

## The Audio/ folder

The editor creates it the first time a project with this package opens:

```
Audio/
  audio.project.json   sample rate, block size, voice limit, global parameters, spatializer settings (Project Settings → Audio)
  Mixer.json           buses (Master + Music, SFX, Ambience, UI) and snapshots (Audio Mixer window)
  Sources/             sound files: wav, ogg, flac, mp3, and generated ones: soundgraph (any subfolders)
  Events/              audio events *.audioevent (subfolders = groups in C#)
```

Sounds outside `Audio/` (e.g. in `Assets/`) are in the wrong place: Tools → Check Project Layout says so, and sound files dragged into the editor go to `Audio/Sources` by themselves. Files have a `.meta` with an asset id like everything else, so renaming or moving keeps references working. A game build copies `Audio/` to the client only.

## Audio Designer

Window → **Audio Designer** (or double-click an event). A toolbar across the top, the **browser** on the left, the **arrangement** in the middle, the **inspector** of what is selected on the right. Everything deeper opens in a **window of its own**, as many at once as you like:

| Double-click | Opens |
|---|---|
| a clip of **notes** | the piano roll with the instrument's knobs and a **keyboard** to play and record on ([Notes](#instruments-and-notes)) |
| a clip of a **sound** | the sound (trim, fades) and the **graph of effects it alone goes through** ([Graphs of effects](#graphs-of-effects)) |
| a **nested event** | that event |
| **empty space** in a lane, or under the tracks | a list of what to put there: a sound of the project (type to search, ▶ hears it), **notes**, a **generated sound** ([Sound graphs](sound-graphs.md)), another event |

*FX* in a track's header is the graph of the whole track, *Event effects* in the toolbar the graph of the whole event. The ⓘ button of the toolbar lists every key and mouse gesture.

- **Browser**: *Events* lists `Audio/Events` with a search field. The ▶ button of an event plays it with one click, a warning triangle marks a problem (a missing sound file, a bus that is not in the mixer), and right-click → *Find uses* lists the scenes and prefabs that use it. Drag events from here onto an emitter's field. *Sounds* lists `Audio/Sources`: ▶ hears a sound, dragging it onto a track makes a clip. *New event* starts from a template: **One-shot sound** (3D, SFX bus, a little random volume and pitch), **Loop / ambience** (a looping clip, Ambience bus, fades), **Music** (2D, streamed, Music bus) or an empty event.
- **Toolbar**: *Play* / *Stop* (Space) plays what is on screen **from the playhead** (click or drag in the ruler to move it; while it plays, the sound follows); *Release* lets the event leave its loop region and end (like `AudioInstance.Release`); the playhead's time; the **select** (V) and **knife** (K) tools; *Snap* and the grid step; *Fit* (F); the **loop region**; *3D* opens a view from above where you drag the source around the listener; *Export* writes the event, a part of it or its tracks to files (see [Export, freezing and baking](#export-freezing-and-baking)), or renders the event or the selected clip to a new sound in `Audio/Sources`.
- **Parameters** (above the arrangement): sliders of the event's parameters drive the preview live. The gear: name, range, default and *seek speed* (e.g. engine RPM rises smoothly even when game code sets it in jumps). Next to them sliders of the global parameters.
- **Arrangement**: tracks of **clips**; a clip shows the waveform of its sound from where it begins in it (backwards when reversed; a looping clip repeats it, with a mark where each round begins). Drag a clip to move it (to another track too). Drag its **left edge to trim** it: the start and the offset into the sound move together, so the content stays where it is. Drag its **right edge** for its length; past the end of its sound the clip **loops**. **Alt + drag** slips the content inside the clip. The bar at its top middle is its **gain** (drag up / down, double-click: 0 dB); the handles at its top corners are its **fades**, drawn in the shape of their curve. The **knife** cuts a clip where you click; **S** cuts the selected clips (or every clip) at the playhead; **Ctrl+J** joins two clips that follow each other. Right-click: cut, join, **reverse**, loop, fade curves (*linear*, *equal power*, *exponential*, *S-curve*), **normalize** (peak to -1 dBFS, or loudness to -16 LUFS, as the clip's gain: the file stays as it is), play the clip alone, render it to a new file. Clips that overlap on a track **crossfade** over the overlap (an X shows where). Drag over empty space to select with a box, Ctrl / Shift + click to add to the selection. Ctrl+C / Ctrl+V / Ctrl+D: copy, paste at the playhead, duplicate; Delete removes. Clips snap to the grid, to each other's edges and to the playhead (Shift: freely). Double-click empty space, or drop a sound file, to add a clip; clips of sounds and of notes can share a track. The orange bar on the ruler is the loop region: drag its ends or its middle. Ctrl + wheel zooms at the cursor, the middle mouse button pans.
- **Track header**: *FX* opens the graph of the track's effects, the speaker (on a track with an instrument) its knobs and a keyboard; *M* mutes (saved with the event), *S* is solo (for listening only), *A* opens the track's **automation** in a lane under it (curves of volume in dB or pitch in semitones against a parameter: double-click adds a key, drag moves it, right-click has everything else, as in [every curve of the editor](editor.md#curves); a vertical line shows the parameter's value now), the **volume** slider (drag, Shift: finer, wheel, double-click: 0 dB, Ctrl+click: type) and a **meter** of the preview.
- **Inspector**: the selected clip (sounds with a playlist: *Random* with weights and no repeat in a row, *Shuffle*, *Sequential*; start, length, offset, loop, reverse, volume and pitch with randomization, fades and their curves, **probability** and a **condition**: it plays only if a parameter is in a range when the playhead reaches it), its track (name, volume, mute, crossfades and their curve) and the event's macros: volume and pitch with randomization, *Stream* (music, long ambiences), *Preload*, the bus, 3D (min / max distance, **reach**, rolloff, *Spatial blend*, **HRTF**, air absorption, occlusion), voices (**priority**, max instances, what happens when full, cooldown), fade in and the fade-out when stopped.

Changes stay in the window until saved (**Ctrl+S**); undo and redo work, the window's title shows a star while there are unsaved changes, and the editor asks before they are lost. The Inspector's view of an event shows a preview, a summary and the macros and edits **the same document** as the Designer: an event is written from one place.

### How it plays

Clips start sample-accurately when the playhead reaches them, and their fades, offsets and crossfades are exact to the sample too. With a loop region the playhead jumps from its end back to its start until the event is released or stopped. A clip reaching past the region's end is cut there (a short fade) and plays again in the next pass. Once released, the current pass plays to its end and the playhead moves on, so a "tail" can follow the region (e.g. an engine winding down). An event without a loop region or looping instruments ends by itself when everything has played.

A car engine, for example: an *Idle* track with a looping sound and volume automation that falls with the `Rpm` parameter, a *High* track whose volume rises, both with pitch automation; game code sets `Rpm`, and the seek speed smooths the changes.

### Nested events

A clip can play **another event** instead of sounds: drag an event from the browser onto a track, or pick it in the clip's inspector (*Nested event*; *Open* edits it in the Designer). The nested event starts when the playhead reaches the clip, as an instance of its own with everything it is (its tracks, parameters, effects, voices), and:

- it plays where the outer event plays and follows it, on the outer event's bus unless it has a bus of its own;
- it gets the outer event's **parameters** of the same name, and its volume and pitch (the event's, the track's and the clip's gain);
- it ends with the clip's length (a clip without a length lets it play to its end), and with the outer event: a stop, a fade-out or a release reaches it too.

A footstep event, for example, can nest a "cloth rustle" event used by other events too, or a vehicle event its engine, tyres and wind events, each with their own parameters. Nesting goes as deep as you like; an event that would nest itself (also through others) is refused with a warning. Preloading an event preloads what it nests. Baking leaves tracks with nested clips live.

## Parameters

- **Local** ones belong to the event. Game code sets them on a playing instance: `instance.SetParameter("Rpm", 3500)`, or when starting it: `Audio.Start(ev, car, 1f, 1f, ("Rpm", 800f))`. For emitters the server sets them with the [AudioParameters](api:AudioParameters) component (`Audio.SetParameter(entity, "Rpm", 3500)`), which replicates. Up to 8 per entity.
- **Global** ones live in `audio.project.json` (Project Settings → Audio → *Global parameters*), and every event can use them for automation and conditions, e.g. `TimeOfDay`, `Danger`. `Audio.SetGlobalParameter("Danger", 1)` on the client sets them.
- **Kinds** (the gear button of a parameter): *Continuous* (any value in its range), *Whole numbers* (steps, counts: a value set in between is rounded) and *Labels* (a state with names, `Explore`, `Combat`, `Boss`: the value is the label's index, and the preview offers the names).
- **Built-in** ones are set by the engine on every 3D instance, for curves of modulations: `Distance` (meters from the listener), `Direction` (degrees around the listener, 0 ahead, + to the right), `Elevation` (degrees above or below), `Speed` (meters per second the sound moves) and `Occlusion` (0..1, with a spatializer that simulates it, such as Steam Audio).

## Modulation

The *Modulation* window (toolbar) lists what moves in the event; in the graphs of effects the same modulations are nodes wired to the knobs they move. A modulation moves one property - a track's or the event's **volume** or **pitch**, or any knob of an **effect** of the event (a filter's cutoff, a reverb's mix, an EQ band's gain) - by one source:

| Source | What it does |
|---|---|
| Curve against a parameter | the value follows a parameter along a curve (local, global or built-in: the filter closes with `Distance`) |
| Curve in time | the value follows the event's timeline (it loops with the loop region); *After: Repeat* makes the drawn curve a movement of its own, like an LFO of any shape |
| LFO | it swings back and forth: sine, triangle, square, saws, random steps; a rate in Hz, depth, phase, a random start per play |
| Envelope | attack, hold, decay, sustain from the event's start, release when the event is released or stopped; at the top the property has its own value, at 0 it is the depth lower |
| Random | a value drawn once when the event starts, within the depth |
| Follower | it follows how loud another track of the event, or a bus, is (a pad that ducks under the drums) |

Several modulations of one property add up, in its own unit: **dB** for volumes and decibel knobs, **semitones** for pitch, **octaves** for frequencies (+1 = twice the frequency), and parts of the knob's range for the rest (0.5 = half of it). The result stays within the knob's range. A modulation whose track or effect was removed shows in red: it does nothing and stays in the file until it is removed. Modulations run in the audio thread per block, smoothly, and cost well under a microsecond each per block; a virtual instance runs none.

Curves of a track's volume and pitch against a parameter can still be drawn on the track's automation lane (the *A* button); both add up.

Every curve here is edited like [the editor's other curves](editor.md#curves): each key says how the curve goes on to the next one (straight, smooth, held), and *Copy* and *Paste* carry a curve to an effect, a component or another sound.

## Effects

Effects sit in **chains**, and there are four places for a chain: a **clip** (that sound alone, or those notes), a **track** of an event (its sound after its volume), the **event** (the sum of its tracks) and a **bus** of the mixer. Every chain is the same kind of thing and holds the same effects.

- In the **Audio Designer** a chain is a **graph** in a window of its own, see below. While the preview plays, every change is heard at once.
- In the **Audio Mixer**: a strip's effects are buttons; click one for its knobs, right-click to move, bypass or remove it.
- **Presets**: the menu of a device (the *...* button, or right-click in the mixer) has *Presets* for most effects: *Telephone* or *Low cut 80 Hz* for the EQ, *Behind a wall* for the filter, *Slapback* for the delay, *Cave* for the room reverb, and so on. A preset sets every parameter of the effect (the ones it does not name to their defaults).
- **Panels of their own**: the *EQ* draws its curve over the live spectrum (drag a numbered handle to set a band's frequency and gain, the buttons 1-8 pick the band whose controls are shown), the *Compressor* its transfer curve and gain reduction, the *Filter* its response, the *Spectrum analyzer* its bands and the *Loudness meter* its numbers. Live values appear while the preview (or, in the mixer, the game) plays.
- **Driven by** on a track's compressor can name another track of the same event: the music track ducks under the voice track of one event.
- **The fader and the spatializer** are elements of an event's chain too. Without them in the list, the event's volume and fades come first and, for a 3D event, the spatializer (the built-in panner, or Steam Audio with `me.audio.steamaudio`) comes last, set up from the event's 3D settings. Add *Panner* or *Steam Audio* (Spatial) to the event's chain to put effects after the spatializer (they then work on the stereo picture) or to set its options there.
- **Tails**: an event with a reverb or a delay keeps sounding after its last sound ended, until the tail has died away.
- **Effects of your own**: a project package with C++ code registers them (`me/audio/Plugin.h`, see [Effects and instruments of your own](plugins.md)); they appear in the same lists, with a panel made from their parameters, and work on tracks, events and buses. The sample *Custom Effect* (Package Manager → Audio → Samples) is a complete package with an effect and an instrument. An event or mixer that uses an effect whose package is off still opens: the effect is shown as missing, passes the sound through, and its settings stay in the file.
- An effect that puts out NaN or infinity is taken out of its chain (the sound goes past it) and named in the console.

### Graphs of effects

Double-click a sound for the graph it alone goes through, *FX* on a track for the track's, *Event effects* for the event's. The sound runs from left to right:

- the node on the left is **where the sound comes from** (the clip, the track, all tracks) with its volume and pitch, the one on the right **where it goes** (the track, the event, the bus);
- **right-click** the canvas, press **Space** over it or use *Add effect*: a list with a search field. An effect lands in the wire of the selected node, or at the end. **Drag from a pin** to a pin to wire; dropped on empty space, a wire opens the list. Alt + click cuts a wire, Delete removes a node, Ctrl+C / Ctrl+V copy nodes, also between windows;
- the most used knobs are **on the node**; click a node for **all of its settings** on the right (its panel with curves and presets, bypass, *Driven by*);
- a wire may **split**: one path dry, one through a reverb, mixed again where both arrive. Select the node they arrive at for the level of each;
- **LFOs, envelopes, curves of a game parameter, curves in time, random values and followers** are nodes too (*Add movement*): wire one to the pin of the knob it should move. They are the event's [modulations](#modulation), the same as in the *Modulation* window;
- the graph of the **event** also holds what only makes sense for the whole: **Spatialize** (its place in the world: distances, HRTF, how it gets quieter; removing the node makes the event 2D), the bus, voices and cooldown on the node on the right.

A chain without splits is stored as a plain list as before, and events of older versions sound the same as they did.

The built-in effects, by category (every one with its parameters, ids, ranges and presets: [Audio effects](effects.md)):

| Category | Effects |
|---|---|
| Filter | *EQ* (eight bands: bell, shelves, low and high cuts of 12 or 24 dB per octave, notch), *Filter* (resonant low-pass, high-pass, band-pass or notch that sweeps smoothly), *Low-pass*, *High-pass*, *EQ band*, *Low shelf*, *High shelf* |
| Dynamics | *Compressor* (threshold, ratio, knee, attack, release, make-up, *Driven by*), *Limiter*, *Look-ahead limiter* (nothing passes its ceiling; 5 ms late), *Gate* (noise gate or expander), *Multiband compressor* (three bands) |
| Space | *Reverb*, *Room reverb* (dense: size, decay, pre-delay, damping, modulation), *Convolution reverb* (the reverb of a recorded space: pick a WAV of Audio/Sources as its impulse response), *Delay* (synced to the tempo, ping-pong, low and high cut on the echoes) |
| Modulation | *Chorus*, *Flanger*, *Phaser*, *Tremolo / auto-pan* |
| Distortion | *Distortion* (soft, hard, tube, fold, with a tone control), *Bitcrusher* |
| Pitch | *Pitch shifter* (semitones and cents without changing the length; 25 ms late) |
| Utility | *Gain* (and phase), *Stereo* (pan, width, swap, mono) |
| Meter | *Spectrum analyzer*, *Loudness meter* (momentary, short-term, integrated LUFS, range, true peak); they change nothing |
| Spatial | *Panner*, *Steam Audio* (with `me.audio.steamaudio`), *Spatializer* |

**Effects that are late** (the look-ahead limiter, the pitch shifter, the convolution reverb by 128 frames) delay only their own track: the other tracks of the event are delayed by as much, so they stay together. Most effects cost well under 1% of the audio thread per instance; the convolution reverb costs more the longer its impulse response is.

## Music: tempo, sections, transitions

An event with a **tempo** (the toolbar's tempo button: beats per minute and meter, e.g. 120 bpm in 4/4 or 6/8)
counts in bars and beats: the ruler shows bars, clips snap to bars, beats or their divisions (with triplets), and
the toolbar shows the playhead as bar.beat. *Metronome* clicks on the beats while the preview plays, *Count-in*
plays one bar of clicks first. A marker can change the tempo or the meter from where it is (right-click it). An
event without a tempo counts in seconds, as before.

**Markers and sections** live in the lane under the ruler (right-click it to add one, drag to move, right-click to
rename or remove). A section is a named range (*Explore*, *Combat*) that loops until something leaves it; an event
with sections plays them instead of its loop region.

**Transitions** (the *Transitions* button of the toolbar) move the music between sections and markers:

| | |
|---|---|
| From | a section, or anywhere |
| To | a section or a marker |
| When | a parameter in a range or at a label (`State` = `Combat`), or only when game code asks |
| Lands on | at once, the next beat, the next bar, the end of the section, the next marker |
| How | a cut (10 ms fade), a crossfade of the given length, or *let it ring* (what plays ends by itself) |

A transition lands on its exact sample whatever the game's frame rate. The buttons above the table try each target
on the preview (a transition with a condition may take the music back while the parameter says otherwise).

**Layers**: a track can play only while a condition holds (the track's *Layer* in the inspector: `Intensity` from
0.5 up). It is checked at bar lines and fades in or out over its fade time. Together with modulation (volumes and
effects that follow a parameter) this gives vertical layering.

**Stretching clips**: *Stretch* plays a clip longer or shorter at the same pitch (25 to 400 %). *Recorded at* is the
tempo of a recording (a drum loop at 100 bpm): in an event with a tempo the clip is stretched to fit it, and follows
when the tempo changes. The stretched sound is made once, when it is first needed, and then costs what any clip
costs. Streamed events are not stretched.

**Templates**: *New event* offers *Music with a tempo* (120 bpm, a looping section, tracks for drums and bass) and
*Adaptive music* (sections *Explore* and *Combat*, a labeled `State` that moves between them on the bar, a layer
that comes in with `Intensity`).

### Instruments and notes

**Double-click empty space** in a lane and choose **Notes**: a bar of notes played by the synthesizer (or by another
instrument: the sampler of [Audio: Music](package:me.audio.music), a [sound graph](sound-graphs.md), one of your own) and
its window. *Add track > Notes* does the same on a new track. No MIDI file is needed. A track has one instrument for all its notes; clips of sounds can be on the same track.

A clip of notes plays a **pattern** (notes in beats), repeated over the clip's length. A pattern is shared: clips that
play the same one change together (*x2* on the clip says so), and *Make unique* gives a clip a copy of its own.

The **notes window** (double-click the clip):

- **Keyboard** (at the bottom): click its keys, or play on the computer's: `Z S X D C V G B H N J M` is an octave,
  `Q 2 W 3 E R 5 T 6 Y 7 U` the one above. The octave and the velocity are above the keys.
- **Record**: the clip plays round and round with a metronome, and what you play becomes notes; *Quantize* moves them to
  the grid. Each round adds to the ones before. Click again to stop.
- **Piano roll**: click to add a note (drag on to set its length), drag a note to move it, drag its right end to make
  it longer, right-click or Delete removes it; Ctrl + click selects several. The velocities are bars under the notes:
  drag one up or down. Ctrl + wheel zooms, the wheel scrolls the keys. Notes snap to the grid (beats, halves,
  quarters, eighths, triplets); Shift: freely.
- **Steps**: a row per key (a drum kit's sounds), a cell per grid step; click a cell to switch it on or off.
- **The instrument**: the list in the toolbar changes it, *Knobs* shows its presets, panel and knobs next to the notes.
  *Effects* opens the graph of this clip alone.
- **MIDI file**, for music you already have: put a `.mid` into `Audio/` and import it into the pattern, or as new tracks
  (one per MIDI track, a synthesizer each and the sampler as a drum kit for General MIDI drums, with the file's tempo when
  the event has none); *Export this pattern as MIDI* writes a `.mid` into `Audio/`.

Notes play to the sample like clips; a note cut by a transition gets its note-off there.

### Music in game code

```csharp
var music = Audio.PlayOneShot(AudioEvents.Music.Battle);           // 2D, a sound you keep (client)
music.SetParameter(AudioEvents.Music.BattleMusic.State.Name, AudioEvents.Music.BattleMusic.State.Combat); // a labeled parameter
music.TransitionTo(AudioEvents.Music.BattleMusic.Sections.Combat);       // by the event's transition, or on the next bar
music.TransitionTo("Drop", Quantize.Beat);                                // another quantization
Audio.PlayStinger(AudioEvents.Music.Fanfare, music, Quantize.Bar);        // on the music's next bar
AudioMusicPosition? where = music.Music;                                  // tempo, bar, beat, section

AudioMusic.Play(AudioEvents.Music.Town);                                  // the music player: one piece per channel
AudioMusic.Play(AudioEvents.Music.Battle, crossfade: 0.5f, on: Quantize.Bar);
```

The generated `AudioEvents` class has, for every event with labeled parameters, sections or markers, a class
`<Name>Music` with their names as constants, so a renamed label is a compile error.

The music clock comes as events on the client's EventBus every frame: `AudioBeat`, `AudioBar`, `AudioMarker` and
`AudioSectionChanged`, each with the sound, the bar and beat, the name (markers, sections), the audio time it is
mixed at and the device's output latency. A rhythm game compares `e.AudioTime + e.Latency` with `Audio.Time`.

```csharp
[Handler]
void OnBar(in AudioBar e)
{
    if (e.Bar % 4 == 0) FlashTheLights();
}
```

## Export, freezing and baking

**Export** (Audio Designer → *Export* → *Export audio...*): the whole event, its loop region, a section or a range
(from .. to; clips are cut at its end and tails ring out into the *Tail* seconds), as the mix, the selected track
or every track apart (**stems**: one file per track, each through the event's own effects), in WAV (16-bit, 24-bit,
32-bit float) or Ogg Vorbis. Files go to the project's `Exports/<event>/` folder (not part of the game) or, with
*Into Audio/Sources*, become sounds of the project. Each file is listed with its length, peak, true peak and
loudness (integrated LUFS; the tooltip has the loudest 3 seconds and the loudness range). Rendering is offline and
faster than real time, and the same event always gives the same samples.

**Freezing** a track (the *F* button in its header, or *Freeze* in the inspector) renders it into
`Library/AudioFreeze` and plays the render instead of its clips, instrument and effects, so a heavy track costs
nothing while you work on the rest. Its volume (before its effects) is in the render; its mute, sends and layer
condition stay live. The render is tied to everything it depends on: edit the track (or a sound it plays, or a
parameter it follows) and it plays live again until you freeze it again (*frozen, changed* on its lane). A game
ignores freezing.

**Baking** happens when a game is built: tracks that sound the same every time are rendered into one Ogg Vorbis
sound of the build (`Audio/Sources/Baked/`), and the event in the build plays it instead, streamed when it is
longer than 15 seconds. The event's effects, volume, fades and 3D stay live around it, and so does every track that
reacts to the game. Each event chooses (*Bake in builds* in its settings):

- **Auto** (default): the tracks without a reason to stay live. A track stays live when it follows a parameter (a
  layer, automation, a modulation by a parameter), has random parts (random volume or pitch, several sounds, chance),
  loops until the event stops, sends to a bus, keys or is keyed by a sidechain, is followed by a follower, or is
  modulated by an envelope (it follows the event's release). The event settings say how many tracks are baked;
  their tooltip says why the others are not.
- **Always**: every track that sounds, at the parameters' default values; layers stay live.
- **Never**: nothing.

The build's log lists each baked event: what was baked, its length and size, the tracks that stay live and why, and
the share of a core the event takes while it plays before and after (measured on the building machine). Project
Settings → Audio: *Bake events in game builds* (on by default) and the Vorbis quality (0.5, about 160 kbit/s).

A render of tracks whose effects have latency (a look-ahead limiter, a pitch shifter) keeps that latency, and the
frozen or baked track says so (`latency` in the file), so it lines up with the live tracks to the sample. Sounds that
only baked tracks played still go into the build (game code may play them directly).

## Mixer and snapshots

Window → **Audio Mixer**: `Mixer.json` as a console. Every bus has a channel strip: its name, the bus it plays into, its **effects** (a chain, see *Effects*), **sends** to other buses, *M* (mute) and *S* (solo, for listening only), a **meter** (an RMS bar, a peak line, a clip lamp, the compressor's gain reduction) and a **fader** in dB. Master comes last and has a **limiter** on by default, so many loud sounds at once do not clip.

- **Bus tree**: a bus can play into another bus (e.g. *Footsteps* into *SFX*); the parent's fader acts on everything under it.
- **Ducking**: a compressor on *Music* with *Driven by* = *Dialogue* turns the music down while someone speaks.
- **A shared reverb**: a bus with a *Reverb* effect (Mix = 1) and sends to it from other buses. A bus named `Reverb` also gets the room reverb of Steam Audio.
- **Snapshots**: pick a snapshot in the toolbar and the same faders show what it adds to each bus (0 dB = it leaves the bus alone); below the name you set its low-pass, and below that are the bus's effects: a value you change there is the snapshot's (the filter of *SFX* closes to 500 Hz under water), blended in from the bus's own value with the snapshot's intensity. In `Mixer.json` these are `"params": {"fx1.cutoff": 500}`. Effects are added and removed on the mix, not in a snapshot. *Audition* blends it in at the chosen intensity so you hear what you edit. Examples: *Underwater* (everything quieter and muffled), *Pause* (only music and UI remain). Game code: `Audio.StartSnapshot("Underwater")`, `Audio.StopSnapshot("Underwater")`.

What is on screen is heard at once, before it is saved too; **Ctrl+S** writes `Mixer.json`, and undo works. Game code: `Audio.SetBusVolume`, `Audio.SetBusMute`, `Audio.SetBusPaused`.

## Voices, memory and pause

- **Voices.** A project has a budget of mixed voices (Project Settings → Audio → *Max voices*). When more sounds want to play, the engine mixes the ones heard loudest (volume × distance attenuation), weighted by the event's **priority** (0–100; dialogue and music high, footsteps low). The others become **virtual**: their time goes on, nothing is mixed, and when there is room or you come closer they return at the right place. A one-shot nobody would hear (beyond its *reach*, or quieter than everything that plays) does not start at all.
- **Memory.** Files are decoded in the background and kept in a cache with a budget (*Decoded sounds (MB)*). An event with *Preload* is decoded when the engine starts; the others at their first play, without stopping the game (the sound starts a moment later, from where it would be, or not at all with *Skip when late*). From code: `Audio.Preload(AudioEvents.Boss.Roar)`, `Audio.Unload`, `Audio.IsLoaded`.
- **Sound banks.** A game build works out, for every map (Project Settings → Maps), the audio events its scenes, cells and placed prefabs use, with the events they nest and every sound they play, and writes them to `Audio/Banks.json`. A client loads the bank of the map the server puts it in (its sounds are decoded in the background as the map loads) and lets go of the last map's. With more than one map, the sounds only one map plays go into a content package of that map, `Audio.<Map>.mepak` (with *Pack content* on), and the shared ones stay in `Audio.mepak`. Every package is mounted when the game starts, so any event plays anywhere (also one a script starts that no scene names): a bank is what is decoded ahead of time. From code, before travelling: `Audio.LoadBank("Forest")`, `Audio.UnloadBank`, `Audio.IsBankLoaded`. The editor has no banks.
- **Pause and seek.** `instance.Pause()` / `Resume()`, `instance.Seek(seconds)`, `Audio.SetBusPaused("SFX", true)`. While the server is paused the world's sounds stand still and go on from the same place.
- **Devices.** `Audio.Devices`, `Audio.SetDevice(name)`, `Audio.Device`. Without a device (or after it is unplugged) the engine keeps running silently and plays again by itself when a device appears.

## Audio Profiler

Window → **Audio Profiler**: the audio thread's time per block (the red line is the block's length) and the blocks that took longer than they last, mixed and virtual voices, the memory of decoded sounds, bus levels over time, **what each event costs by track and effect** (milliseconds per block and the share of the block's time; an instrument track also shows its voices playing) and a table of the playing events (state, how many dB it is heard at, distance, priority, voices, bus, timeline position, cost). Costs are measured only while the window is open. The Profiler's *Audio* module records the mixing time and the late blocks with the rest of the frame. *Show in the scene* draws every playing 3D sound with its reach in the Scene and Game views.

## Game code

A generator writes the **`AudioEvents`** class with a constant for every event of `Audio/Events` (subfolders are nested classes), so references need not live in components:

```csharp
// Scripts/Client/FootstepSystem.cs: the client plays sounds by itself (nothing goes over the network)
Audio.PlayOneShot(AudioEvents.Player.Footstep, World.Get<Transform>(player).Position);
Audio.PlayOneShot(AudioEvents.UI.Click);                       // no position: 2D
var engine = Audio.Start(AudioEvents.Car.Engine, carEntity);    // follows the entity
engine.SetParameter("Rpm", rpm);                                // every frame: automation and conditions
engine.Release();                                               // leaves the loop region and winds down
engine.Stop();                                                  // or at once, with the event's fade-out

// Scripts/Server/WeaponSystem.cs: the server sends a one-shot to the players within 60 m
Audio.PlayOneShot(AudioEvents.Weapons.Explosion, position);

// Scripts/Server/DoorSystem.cs: an emitter on the entity, every client in range plays it
Audio.Play(door, AudioEvents.Doors.Open);
Audio.SetParameter(generator, "Load", 0.8f);                    // AudioParameters, replicated
Audio.Stop(door);

// client: options menu, game state
Audio.SetBusVolume("Music", 0.5f);
Audio.SetGlobalParameter("Danger", 1f);
Audio.StartSnapshot("Pause");
Audio.SetBusEffectParameter("SFX", "fx1", "frequency", 800f);  // a bus effect's knob (the element's and parameter's ids)
AudioBusLevel music = Audio.GetBusLevel("Music");               // its meters: peak, RMS, gain reduction
```

An event's own effects are not set from game code directly: give the event a parameter and modulate the effect with
it (the *Modulation* window), so the designer decides what the number does.

Events as component fields still work (`[AssetType(AssetKind.AudioEvent)] public AssetRef Footstep;`) and can be dragged in the inspector.

Emitters in the scene: Entity → Audio → **Audio Emitter**. *Play on start* plays the event when a client gets the entity: ambiences, campfires, machines. *Finish on destroy* lets its sounds play to their end when the entity goes away (a looping event is released); by default they fade out. The listener is the entity with an **AudioListener** (highest priority); without one you hear from the camera that renders.

The files are JSON, so they read well in git diffs. **AI assistants** (the editor's MCP server) have `audio_event`
(every part of an event: tracks, clips, chains, instruments, modulations, tempo, sections, transitions, patterns; it
also answers what a build bakes of it), `audio_sound_graph` (makes a sound from nodes, without any sound file, and measures it), `audio_sound_nodes` (the nodes,
formulas and ready-made graphs), `audio_analyze` (what any sound is like in numbers, to bring one close to another),
`audio_plugins` (the effects and instruments there are, with their
parameters), `audio_render` (an offline render with its length, peak, true peak, loudness, octave bands and level over
time, so an assistant can "listen" without speakers), `audio_mixer` (buses, chains, snapshots, levels) and
`audio_status` (the engine, what plays and what it costs).

**Editor code** in C# does the same through `MultiEngine.Editor.AudioDesign`: `Read` / `Write` an event, `AddAudioTrack`,
`AddInstrumentTrack`, `SetPattern`, `AddEffect`, `Render` (the same numbers), `Plugins`, `Mixer`, `WriteSoundGraph`,
`Analyze`. For a generator of
variations, an import pipeline or an `[EditorTool]`.

## CPU budget

The audio thread mixes a block of 512 frames (10.7 ms at 48 kHz) at a time and must finish well within it. Measured
on a desktop CPU (`docs/design/audio-workstation-benchmark.md` in the engine's repository has the numbers and how they
were taken):

| What | Share of one core |
|---|---|
| a 3D event of one sound, without effects | about 0.04% |
| 32 events, each with an EQ, a compressor and a delay | about 5% |
| a song of four instrument tracks (drums on the sampler, bass, a pad of 5 unison voices, a lead) with effects | about 8% |
| the same song baked in a build (only the parameter-driven parts live) | about 1% |
| a virtual event (too far or too quiet to be mixed) | nothing on the audio thread (a little bookkeeping on the control thread) |

Rules of thumb: the room reverb and the convolution reverb cost the most per instance, so put one on a bus and send to
it rather than one per event; a pad with many unison voices costs more than everything else of a song; virtual events
cost nothing, so the voice limit and the cull distance are the first knobs. The **Audio Profiler** shows what each
event, track and effect costs while it plays; the game's build bakes music that does not react to the game.

## Samples

Package Manager → Audio → Samples:

- **Adaptive Music**: two sections (Explore, Combat) with a transition on the bar, layers and a filter that follow
  `Intensity`, a stinger, and C# that drives them and logs the music's bars. Needs `me.audio.music`.
- **Sound Design**: an engine (pitch, volume, brightness, drive by Rpm and Load), footsteps with random takes, a shot
  with a reverb tail; a low-pass on each that closes with the built-in `Distance`.
- **Custom Effect**: a project package with an effect and an instrument in C++.

Their sounds and events go into the project's `Audio/` folder (under `Samples/`), their scripts into
`Assets/Samples/Audio/<sample>`.

## Acoustics

Walls, floors and obstacles are entities with the [AcousticGeometry](api:AcousticGeometry) component (Entity → Audio → *Acoustic Geometry*) with a material (concrete, wood, glass, carpet...). Its shape is a box, the **mesh of a model** (`Shape = Mesh`: its collision mesh, or its render mesh when it has none: buildings, rocks, built-in shapes) or the entity's **terrain** (`Shape = Terrain`). Entity → Audio → *Acoustic Geometry from Models* gives the selected models (none selected: every model of the scene) a mesh shape with a material guessed from the names of the model, its material and the entity ("Concrete_Wall" → Concrete, "oak_floor" → Wood, "window" → Glass). With Steam Audio sounds behind a wall get quieter and lose their highs (occlusion, transmission through the material), and rooms get a reverb worked out from the geometry around the listener. An event can turn this off (*Occlusion*, *Reverb* in its 3D section).

**Own reflections** (an event's 3D section, 0 = off): the reverb above is that of the listener's room, shared by every sound. A sound with reflections of its own gets the echoes of the place *it* is in instead: a shot in a canyon, steps in the hall next door, a radio in a tunnel. They cost CPU for every such sound, so give them to the few that need it; the project settings say how many have them at once (the loudest win, the others play in the room's reverb). For a sound that never moves (a waterfall, a radio) turn on *Bake reflections* on its Audio Emitter: its echoes are baked with the acoustic probes around it, and none are traced while the game runs.

**Baked probes** ([AcousticProbes](api:AcousticProbes), Entity → Audio → *Acoustic Probes*): a box over the level, filled with probes over its floors or, better for levels with a navigation mesh, along that mesh (*Probes*: only where characters can walk, and through every door); *Bake* in the inspector works out the reverb at every probe and the paths sound takes between them, into a file in `Audio/Acoustics/`. Where the listener is inside a baked volume, the reverb comes from the probes (no ray tracing while the game runs), and sounds behind walls are heard **around corners and through doors** (pathing). A volume larger than *tile size* is baked in tiles, and only those around the listener are in memory, so one volume can cover a whole streaming map. Single probes can be placed by hand ([AcousticProbe](api:AcousticProbe), Entity → Audio → *Acoustic Probe*) in a volume, next to the others or instead of them. Details: [Steam Audio](../../../me.audio.steamaudio/Documentation~/en/index.md).

## Play mode and several clients

In play mode only the client shown in the Game view (the *Client N* switch) is heard. Editor previews are always heard. Leaving play mode silences the clients' sounds.

## In a browser

Web builds (Build Settings → Web) play the same events, mixer and effects. What is different:

- **The page is silent until the player presses a key, clicks or taps**: browsers require it. The game's sounds go on in the meantime, unheard, so music is not at its beginning when the player first hears it. A gamepad button does not count. A game that wants its music from the first note shows a "Click to start" screen and starts the music after it.
- **A hidden tab stops** the game and its sound; both go on when the tab is shown again.
- **Delay.** The game mixes a little more than one of its frames ahead, so sounds come later in a game with a low frame rate. A frame longer than *Web builds: sound mixed ahead (ms, at most)* (Project Settings → Audio, 250) breaks the sound off for a moment, for example while a map loads.
- **Mark music as streamed.** There are no threads in the page: a sound that is not streamed is decoded a few milliseconds per frame before it is first heard, which takes long for a whole song. *Preload* helps for shorter sounds.
- **3D sound** uses the built-in panner: Steam Audio (HRTF, occlusion, acoustics) does not run in a browser. The output is the browser's default device.

## Limits of this version

- Tempo changes are steps at markers (no gradual
  accelerando), and a bridge played between two sections is not there yet.
- Meters are on buses and, in the Audio Designer's preview, on an event's tracks.
- Streamed events fade linearly whatever curve a clip asks for, and cannot play clips backwards.
- Baking renders the timeline straight through: a baked event that loops plays its render from the loop's start again, so a reverb tail that crossed the loop's end live is cut there.
- A game build writes `.wav` and `.flac` sounds as ADPCM (about a quarter of the size; Project Settings → Audio → *Compress sounds in game builds*). Streamed and looping events and those marked *Lossless in builds* keep their files. Sounds an event plays only from a script (no scene names it) are in no map's bank: they are decoded at their first play, or preload them.
- Baked probes are static: bake again after the level changed. Pathing needs the acoustic geometry loaded too (a path only adds what walls take away).
