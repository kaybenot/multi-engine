# 9. Your first animation: from a key to the game

A door appears on the level: it opens when a player comes near, and the lamp above it lights up. You make the animation in the editor with keys (no 3D program), and the game code only says "play". Both clients see the same motion at the same moment, and not one byte per frame of the motion goes over the network: every side computes it from the same clip.

| Term | What it is |
|---|---|
| **clip** (`.clip`) | a file of keys: how fields of components (and bones) change over time |
| **key** | a field's value at a moment; between keys the engine follows a curve |
| **track** | one animated field of one entity, e.g. the door's rotation or the lamp's intensity |
| **clip event** | a named moment of a clip ("Opened" at 1.5 s) that game code receives like an event |

## A door with a hinge

A door turns around its hinge, not its middle, so the hinge is an entity of its own and the leaf and the lamp are attached to it.

1. **Entity → Empty entity**, name `Door`. Put it where the hinge should be.
2. **Entity → 3D Object → Cube**, name `Leaf`, Scale `1, 2, 0.1`. Move it half its width to the side of the hinge (position X 0.5 more than `Door`'s).
3. In the Hierarchy, drag `Leaf` onto `Door`. The leaf is now attached (component `Attachment`) and turns with the hinge.
4. **Entity → Light → Point Light**, name `Lamp`, above the door, intensity `0`. Drag it onto `Door` too.

## The clip: keys

1. Select `Door` and open **Window → Animation → Animation**. Click **+** (*New Clip*) in the window's toolbar. It makes `Assets/Animations/Door.clip`, and `Door` gets an `AnimationPlayer` that plays it. Here the game code starts the clip, so remove the `AnimationPlayer` from `Door` in the Inspector (the window stays on the clip).
2. Turn **Record** on (the red dot). From now on every change of a field in the Inspector or with a gizmo becomes a key at the time cursor.
3. Cursor at `0`: set `Door`'s rotation around Y to `0` (a key at 0 s: closed).
4. Click the time ruler at `1.5` and set the rotation around Y to `90`. The track list shows `Transform.rotation` with two keys.
5. Select `Lamp` (the window stays on `Door`'s clip: the lamp is a part of its tree). Cursor at `1.0`: intensity `0`. Cursor at `1.5`: intensity `2500`. The lamp's track goes into the same clip, and the lamp gets an `AnimationTarget` component the clip finds it by (in a prefab and its copies too).
6. Turn **Record** off and drag the cursor along the ruler: the door and the lamp move in the Scene view. It is only a preview: the scene did not change, and saving the scene or the scene's Ctrl+Z see the door closed.
7. **Tab** switches to curves. Select the rotation keys and set **Tangents → auto** in the right panel, so the door starts and stops smoothly.

In the clip's settings (the right panel when nothing is selected) untick **Loop**: the door opens once and stays open.

## The "Opened" event

Cursor at `1.5`, right-click the event bar above the tracks → **Add event here**. In the right panel, name `Opened` with **Gameplay (server)** ticked: the server emits such an event, for the game's logic. Unticked, it would be cosmetic and arrive on clients (a creaking sound, say). **Ctrl+S** saves the clip.

## The door component

In `Scripts/Shared` create a **C# Component** `Door`:

```csharp
using MultiEngine;

namespace FirstGame;

/// <summary>A door that opens when a player comes near.</summary>
[Component]
public partial struct Door : IComponent
{
    [AssetType(AssetKind.Animation)] public AssetRef OpenClip;   // the clip from the Animation window
    public bool Opened;
}
```

Add it to `Door` and drag `Door.clip` from the Project panel onto its *Open Clip* field.

## The server system

In `Scripts/Server` create a **C# Server System** `DoorSystem`:

```csharp
using System.Numerics;
using MultiEngine;

namespace FirstGame;

public sealed class DoorSystem : ServerSystem
{
    const float OpenRange = 3f;

    public override void OnTick(float dt)
    {
        foreach (var door in World.Query<Door>())
        {
            ref var d = ref World.Get<Door>(door);
            if (d.Opened) continue;
            var at = World.Get<Transform>(door).Position;
            foreach (var hero in World.Query<Score>())
            {
                if (Vector3.Distance(World.Get<Transform>(hero).Position, at) > OpenRange) continue;
                d.Opened = true;
                Animation.Play(door, d.OpenClip);   // on every client from the same tick
                break;
            }
        }
    }

    // clip events with "Gameplay (server)" ticked come here
    [Handler]
    void OnAnimation(in AnimationEvent e)
    {
        if (e.Name == "Opened") Log.Info($"door {e.Entity} is open");
    }
}
```

`Animation.Play` with a `.clip` file plays it the way the window set it up (here once, no loop). The server writes into `AnimationPlayer` the tick the clip starts on, and every client starts it on that tick, so the door is in the same place for everyone, also for a player who joins while it moves.

## In the game

Play with two clients and walk up to the door. It opens for both, the lamp lights up, and the server's console says `door ... is open`. Select `Door` in play mode: the Animation window shows what plays on that entity (clip, time, weights), on a client and on the server.

What it costs the network: the door's rotation and the lamp's intensity are replicated fields, so every side computes them itself and they are not sent while they move. After the clip's end the server sends the final values once. If only the server should compute a field, right-click its track → **Computed on → Server (sent to clients)**: its changes then go out by ordinary replication. **Clients only (cosmetic)** is motion the server does not compute at all (a swinging sign, say).

## What next

- A character with bones: the same clip can have bone tracks. The Animation window shows the model's skeleton: click a joint, turn the gizmo while recording, and the **Pose** panel has IK, pins, mirroring and a pose library.
- An animation from a file (FBX, motion capture) to fix: the model's Inspector → **Edit (correction layer)** keeps the fixes apart, so importing the file again does not lose them.
- An animation of another character or a BVH file: the **Retarget** window (Window → Animation).
- An upper-body attack while walking: layers in the **Animator** window and `Animation.SetLayerWeight`.
- Ready samples: Package Manager → Animation → Samples → **Doors and Lights** (this, for three doors) and **Retargeted Mocap**.

[Animation.Play](api:Animation.Play), [AnimationEvent](api:AnimationEvent), [AnimationTarget](api:AnimationTarget), the [Animation](package:me.animation) package page.
