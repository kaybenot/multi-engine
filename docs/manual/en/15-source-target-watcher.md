# What the source, the target and a watcher see

In a fast fight over the network every player sees the world a little differently: themselves now, others with a small delay. The engine does not pretend otherwise. Instead it says exactly who saw what and when, and the game decides whose view counts. This page shows it on one blow.

## One blow on the timeline

A dummy (AI, run on the server) swings at player **B** (ping 150 ms). Players **E** and **O** have a 40 ms ping: E stands next to them (Engaged), O watches from afar (Observing). `C` is the moment of contact on the server's timeline: the blade reaches its target. The numbers are milliseconds after `C`.

```text
              C
              │  0        50       100      150      200      250
              ├──┴────────┴────────┴────────┴────────┴────────┴──▶ server time
server        ● the blow at C: the interaction waits for B's inputs ...
                                       ... here (C+165) ●  resolves and sends the result
target B      ·····················● C+90: B sees the contact - it judges (TargetView),
              (D = 90)               its client knows the result at once
watcher E     ············● C+50: the contact on E's screen - an elastic stop ...
(Engaged,                                  ... the result arrives (C+185) ●  135 ms later
 D = 50)
watcher O     ·························································● C+250: the contact on O's screen
(Observing,                                ● the result was here at C+185
 D = 250)
```

- **The target** sees the source with its group's delay (`D`): the contact shows to it `D` after `C`. With the `TargetView` policy it judges: what it did up to the moment it saw the contact counts (`ctx.JudgeTime`). Its client knows the result at once, because it runs the same rule on the same data.
- **The server** waits for the target's inputs up to that moment, but no longer than the type's compensation limit (e.g. 200 ms). A player who holds packets back (a lag switch) gets a resolution without the inputs that were missing.
- **A watcher close by** (Engaged) shows the group with a small delay, so the result usually comes a moment after the contact: an elastic stop ([Presentation.HitStop](api:Presentation.HitStop)) fills that moment and nobody sees a result change.
- **A watcher far away** (Observing) shows the group with a bigger delay: the result is usually there before the contact shows.

## Who judges

| Policy | Who judges | When |
|---|---|---|
| `TargetView` | the target (a player): did it guard, dodge, deflect in time | defensive reactions; the default for blows and projectiles at a player |
| `SourceView` | the source (a player): where the target was when it aimed | aiming, a bow shot at an opponent |
| `ServerTime` | the server, on its own time | sides without a player (AI against AI, the environment) |

The engine switches to `ServerTime` by itself when there is no player on the judge's side. When two players fight, each has its group and its `D`; a third player who interrupts the attacker counts as the target saw it: an interruption before the contact on the target's screen cancels the blow (`ctx.SourceInterrupted` and `ctx.SourceInterruptedAfterView`).

## Your own entities

A player sees their own character **now**: movement, actions and their own components are predicted (Predicted), and the server confirms them. That is why your block works in the same frame you press it, while the server still starts it from the moment of the press (`Actions.Start(..., at: e.Time)`).

## Where to see it

- **Window → Network → Interaction Debugger**: every resolution with the moment of contact, the moment the judge saw it, whether it had all its inputs, the reason and what its client predicted; recording and replaying sessions.
- **Gizmos → Show high-fidelity groups / Show recent interactions**: groups with their view tier and delay `D`, the parties of recent interactions where they were at the moment of contact.
- The tutorial [Fast interactions over the network](fast-interactions.md) and the **Interaction Sandbox** sample of package [Interactions](package:me.interactions).
