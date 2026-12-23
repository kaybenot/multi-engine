# 11. Your first song: from an empty event to music in the game

In this part you make 16 bars of music in the Audio Designer: drums on the sampler programmed in the step sequencer,
a bass line on the synthesizer drawn in the piano roll, a pad of chords, effects on the tracks, a parameter
`Intensity` that brings in a layer and opens a filter, and an export to WAV with its loudness. Then the game plays
it. Nothing here is written by hand in a file.

| Term | What it is |
|---|---|
| **audio event** (`.audioevent`) | what game code plays: a timeline of tracks with clips, effects and parameters |
| **instrument track** | a track whose clips are notes, played by an instrument (the synthesizer, the sampler, a package's) |
| **pattern** | the notes of a note clip, in beats; clips that play the same pattern change together |
| **layer** | a track that plays only while a parameter is in a range, switched on bar lines |

## Before you start

1. **Window → Packages**: `me.audio` is on in every project; enable **`me.audio.music`** (the synthesizer and the
   sampler).
2. Put three short drum sounds into `Audio/Sources` (drag them into the Project window): a kick, a snare and a
   closed hi-hat. Any `.wav` works; the **Adaptive Music** sample of the Audio package brings a set made for it.

## An event with a tempo

1. **Window → Audio → Audio Designer**, *New event* → **Music with a tempo**. Call it `Song`. It starts at 120 bpm
   with a looping section of four bars; delete the section (right-click it in the marker lane) and its two tracks:
   this part builds its own.
2. Click the tempo on the toolbar and set **112 bpm**, 4/4. The ruler counts in bars and beats and clips snap to the
   beat grid.

## Drums: the sampler and the step sequencer

1. Double-click the empty space under the ruler → **Notes with another instrument** → **Sampler**. A track with a **note
   clip** of one bar appears, and its window opens. Tick **Drum kit** in the instrument's panel on the right.
2. *Map a folder*: pick `Audio/Sources` (or the folder with your three sounds). Each sound becomes a zone on its own
   key from C2 up; in a drum kit every key plays its sound to its end.
3. In the arrangement drag the clip to bar 1 and its right edge to bar 17 (16 bars): the pattern repeats over the clip.
4. In the notes window switch to **Steps**. A row per key (your three sounds), a cell per grid step. Click the kick
   on 1 and 3, the snare on 2 and 4, the hat on every eighth. Press **Space**: the playhead runs from where it is.

## Bass: the synthesizer and the piano roll

1. Double-click under the drums at bar 1 → **Notes (a synthesizer)**, and choose the preset **Bass** in the instrument's
   panel. Try it on the keyboard at the bottom of the window: `Z` is a C, `X` a D, and so on.
2. Drag the clip's end to bar 17 and draw four notes a bar in the piano roll (or press **Record** and play them): click to add a note, drag to set its length, Ctrl + click to select several, Delete removes. The bars under
   the notes are their velocities: drag one up or down.
3. Set the grid to **1/8** and add a few short notes between the beats: the bass starts to move.

## A pad, effects and a layer

1. A third track of notes, **Synthesizer** with the preset **Pad**: one clip over the 16 bars, chords of four notes
   held for a bar each.
2. **FX** in the pad track's header opens its graph of effects: *Add effect* → Space → **Room reverb**. On the drums add an **EQ** (a little
   more at 70 Hz) and a **Compressor** (preset *Drums*).
3. A fourth track: the **Lead**, a synthesizer with the preset **Lead** and a short melody; add a **Delay** with
   *Sync* on 1/8.
4. **Parameters** (the bar above the arrangement): *+ Parameter* → `Intensity`, 0..1.
5. Select the lead track; in the inspector, **Layer**: `Intensity` in 0.6..1. The lead now plays only while
   Intensity is above 0.6, coming in and going out on a bar line.
6. **Modulation** (toolbar): *+ Modulation* on the pad's *Synthesizer → Cutoff*, source **Parameter** `Intensity`; drag
   the curve's right end up by two octaves. Move the Intensity slider while it plays: the pad opens, the lead comes in.

Two parts that use the CPU while you work on the rest can be **frozen**: the **F** in a track's header plays it from
a render until you change it.

## Export with loudness

*Export* (toolbar) → **Export audio...**: *The whole event*, *The mix*, **WAV 24-bit**, *Export*. The table shows the
file's peak, true peak and loudness (LUFS). Above -1 dBTP it is shown in warning colour: turn the event down a little
(its volume in *Event*), or put a **Look-ahead limiter** at the end of its chain. *Every track apart (stems)* writes one
file per track.

## Play it in the game

A **C# Client System** starts it through the music player (one piece per channel, crossfades between pieces):

```csharp
using MultiEngine;

namespace FirstGame;

public sealed class SongPlayer : ClientSystem
{
    public override void OnStart() => AudioMusic.Play(Assets.Find("Audio/Events/Song.audioevent"), crossfade: 2f);

    public override void OnTick(float dt)
    {
        if (!Input.HasFocus) return;
        if (Input.WasPressed(Key.I))  // more intensity: the lead comes in at the next bar line, the pad opens
            AudioMusic.Current().SetParameter("Intensity", 1f);
        if (Input.WasPressed(Key.O))
            AudioMusic.Current().SetParameter("Intensity", 0f);
    }
}
```

Projects that compile scripts with the audio events get a generated class too: `AudioEvents.Song` names the event,
and a misspelt name is a compile error.

## When the game is built

The game's build renders what never changes into one Ogg Vorbis sound: here the drums and the bass (nothing in them
follows the game). The pad, whose filter follows Intensity, and the lead, a layer, stay live. The build's log says so,
with the CPU share before and after. The event's *Bake in builds* (Auto, Always, Never) decides.

## What next

- [Music that reacts to the game](reactive-music.md): sections, transitions on bar lines, stingers and the music's
  clock in C#.
- The Audio package's page: [Audio](package:me.audio), and the instruments: [Audio: Music](package:me.audio.music).
