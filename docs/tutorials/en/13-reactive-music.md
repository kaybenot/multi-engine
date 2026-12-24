# 12. Music that reacts to the game

The music of the [first song](first-song.md) plays the same whatever happens. Here it follows the game: it plays an
*Explore* section while the player looks around and goes over to *Combat* on the next bar line when an enemy is
near, a stinger lands on a bar when the player scores, and game code gets every bar of the music as an event, to make
something pulse in time. The **Adaptive Music** sample of the Audio package is this part finished.

| Term | What it is |
|---|---|
| **section** | a named stretch of the timeline that loops while the music stays in it |
| **transition** | how the music goes from one section to another: when (the next beat, bar, the section's end, a marker) and how (cut, crossfade, let the old one ring) |
| **stinger** | a short event played on the music's next beat or bar |
| **music clock** | `AudioBeat`, `AudioBar`, `AudioMarker`, `AudioSectionChanged`: events on the client's EventBus |

## Two sections

1. Open your song (or *New event* → *Music with a tempo*, 112 bpm) in the Audio Designer.
2. Make the first four bars the calm part and bars 5..8 the busy part: on the drums and the bass a clip per part,
   each with its own pattern (right-click a clip → *Make unique* gives it a copy of the pattern to change).
3. The marker lane above the ruler: right-click at bar 1 → *Add a section here*, name it `Explore` and drag its end to
   bar 5. Again at bar 5: `Combat` to bar 9. Both loop by default: the music stays in a section until something moves it.

## Transitions

**Transitions** (toolbar): *+ Transition* from `Explore` to `Combat`, **Next bar**, *Crossfade* over 0.3 s. Another
one from `Combat` to `Explore`, **Section end**, *Crossfade* 1.5 s: the fight's four bars finish
before the calm comes back.

A transition can also run by itself when a parameter is in a range (*When*: a parameter). Here game code decides.

## A stinger

*New event* → *Music with a tempo*: `Stinger`, the same tempo. A crash and a chord, two beats long. In game code it is played on
the music's next bar, so it always lands in time.

## The game code

```csharp
using MultiEngine;

namespace FirstGame;

/// <summary>Combat music while an enemy is near (a game rule decides that: here the key C stands for it).</summary>
public sealed class CombatMusic : ClientSystem
{
    const string Music = "Audio/Events/Song.audioevent";
    const string Stinger = "Audio/Events/Stinger.audioevent";

    bool _combat;

    public override void OnStart() => AudioMusic.Play(Assets.Find(Music));

    public override void OnTick(float dt)
    {
        if (!Input.HasFocus) return;
        if (Input.WasPressed(Key.C)) SetCombat(!_combat);
        if (Input.WasPressed(Key.S))  // the player scored: a stinger on the next bar
            Audio.PlayStinger(Assets.Find(Stinger), AudioMusic.Current(), Quantize.Bar);
    }

    void SetCombat(bool combat)
    {
        _combat = combat;
        // the event's transitions say when and how: to Combat on the next bar, back at the end of the section
        AudioMusic.Current().TransitionTo(combat ? "Combat" : "Explore");
    }

    // every bar of the music, mixed at e.AudioTime and heard e.Latency later
    [Handler]
    void OnBar(in AudioBar e)
    {
        if (e.Instance != AudioMusic.Current().Id) return;  // a stinger with a tempo has bars of its own
        if (e.Bar % 4 == 0) Log.Info($"bar {e.Bar + 1}: a new phrase");
    }

    [Handler]
    void OnSection(in AudioSectionChanged e) => Log.Info($"the music is in {e.Name} now");
}
```

`TransitionTo("Combat")` uses the event's transition to that section; `TransitionTo("Combat", Quantize.Beat)` gives
another timing. Section names are also constants of the generated `AudioEvents` class (`AudioEvents.SongMusic.Sections.Combat`).

## Layers instead of sections

Not everything needs a jump: a layer (*Layer* in a track's inspector) brings in a part while a parameter is in range,
on a bar line. `Intensity` from the game (the number of enemies, the player's health) can stack drums, then a lead,
then a choir, while one parameter curve opens the filters. Mix both: sections for the big changes, layers for the
steps between them.

## Try it

Press **F5**, click into the Game view: C switches between the sections on the bar, S plays the stinger, the console
shows every fourth bar.

## What next

- [Your own effect and instrument](custom-effect.md) in C++.
- [Audio](package:me.audio): music in game code, the music player and its channels, transitions in detail.
