# 14. Animate a character in the Studio: a two-punch combo

A character throws a jab and then a cross, rests a second, and starts again. You pose both punches in **Animation Studio** by dragging the character's hands (the arms bend with IK and stay within the joint limits of its rig), chain them so the cross takes over smoothly from the jab, check the whole combo in the Sequence view, and play it from game code. No 3D program is needed.

| Term | What it is |
|---|---|
| **rig** (`.rig`) | how a skeleton is posed: joint limits (an elbow is a hinge, a shoulder a ball joint), IK chains, controls |
| **key** | a bone's rotation at a moment of a `.clip`; the clip follows curves between keys |
| **follows** | "this clip continues that one": the Studio previews the hand-over and the sequence |
| **entry variant** | a short correction from the clip before's pose that fades out: the hand-over a game plays when one clip starts right after the other |
| **exit pose** | a marker where the next clip can take over |
| **root motion** | how far a clip moves the character; games usually play it in place and move the character in code |

## A character with a rig

You need a skinned model (a character with a skeleton): your own FBX or glTF, or the mannequin of a sample: **Package Manager → Animation Studio → Samples → Combo Chain → Import**. It brings `Mannequin.gltf` with its rig, and the finished version of this tutorial (with a third punch) to compare with.

1. Right-click the model in the Project panel → **Pose in Animation Studio**.
2. If it has no rig yet, the **Rig** panel on the right offers templates. Choose **Humanoid** and **Create**: the studio writes `<Model> Rig.rig` next to the model, with hinges for the elbows and knees and ball joints for the shoulders and hips, and assigns it to the model.
3. Click the left elbow (`LeftForeArm`) in the viewport. The inspector shows its limit: a hinge from 0 to about 150 degrees, drawn as an arc in the viewport. Drag the max angle if your character needs more; the limit is in the model's skeleton at once (the game's run-time IK keeps to it too).

## The jab

1. In the toolbar, **New clip**, name it `Jab`. Set its length (next to the time on the timeline) to `0.5` s and untick **Loop**.
2. **The guard.** At frame 0 press **W** (Move) and drag the left hand up in front of the chin, then the right one. The arms bend at the elbows, never backwards. With **Auto key** on, every drag keys the bones it moved.
3. Save the guard to reuse it: the **Poses** tab on the left → **New** library, **Capture** with nothing selected, name it `Guard`.
4. **The punch.** Click the ruler at `0.15` s and drag the left hand straight forward, almost to full reach. Hold **Ctrl** while dragging to let the chest turn into the punch. A joint at its limit gets an orange ring: that is as far as it goes.
5. **Back to guard.** At `0.5` s, click `Guard` in the Poses tab: the whole pose is applied and keyed.
6. Press **Space**. The punch snaps out and drifts back. Select the keys at `0.15` (click the key column on the timeline) and choose **Ease → Ease out**: the fist decelerates into the target. Try **Onion skin** in the toolbar to see the poses around the cursor as ghosts.
7. Where should the cross be able to start? Around `0.3` s, when the left hand is halfway back. Put the cursor there and click **Exit pose** on the timeline toolbar: an orange flag appears on the ruler.
8. The game needs to know that moment too. Right-click the event bar at `0.3` s → **Add event here**, name `ComboNext`, **Gameplay (server)** ticked. **Ctrl+S**.

## The cross, following the jab

1. **New clip** `Cross`, `0.6` s, no loop. Apply `Guard` at `0` and at `0.6`.
2. At `0.2` s drag the right hand forward. Turn the chest into it: select `Spine2` and drag its rotation in the inspector (or press **E** and turn it in the viewport).
3. Exit pose and a `ComboNext` event at about `0.38` s, as in the jab.
4. In the inspector, **Follows → + Follows clip...** → `Jab.clip`. The cross now continues the jab, handing over at the jab's exit pose (untick **From its exit pose** to set another time).
5. Click the **Play** triangle next to it: the end of the jab plays, then the cross. Without anything else the hand-over is the engine's default inertialized transition, which already looks good. For an exact one, click **Make entry**: the studio stores a correction from the jab's pose at its exit pose that fades out over 0.25 s. The cross keeps its own guard at frame 0 (it still starts cleanly on its own), but after a jab it starts from where the jab was.
6. **Ctrl+S**.

## The whole combo

Click **Sequence** on the timeline toolbar. The timeline now shows the chain the clip is in: `Jab`, then `Cross`, each up to its hand-over (the orange line), the rest of the jab shaded. **Space** plays it once as the game will: the entry variant at the hand-over. Drag on the bars to scrub, double-click a bar to open that clip, and **+ Then clip...** adds a third one at the end. Back to editing with **Clip**.

## The game code

A component remembers the clips and where the combo is. In `Scripts/Shared` create a **C# Component** `Fighter`:

```csharp
using MultiEngine;

namespace FirstGame;

/// <summary>A character that throws a jab, then a cross, then rests.</summary>
[Component]
public partial struct Fighter : IComponent
{
    [AssetType(AssetKind.Animation)] public AssetRef Jab;
    [AssetType(AssetKind.Animation)] public AssetRef Cross;
    public int Step;      // 0: the jab plays, 1: the cross
    public float Rest;    // seconds until the next combo
}
```

Put the model in the scene (drag it from the Project panel), add `Fighter` and drag `Jab.clip` and `Cross.clip` onto its fields.

In `Scripts/Server` create a **C# Server System** `FighterSystem`:

```csharp
using MultiEngine;

namespace FirstGame;

public sealed class FighterSystem : ServerSystem
{
    public override void OnStart()
    {
        foreach (var e in World.Query<Fighter>())
            World.Get<Fighter>(e).Rest = 0.5f;   // the first combo half a second after the start
    }

    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Fighter>())
        {
            ref var f = ref World.Get<Fighter>(e);
            if (f.Rest <= 0f) continue;
            f.Rest -= dt;
            if (f.Rest > 0f) continue;
            f.Step = 0;
            Animation.Play(e, f.Jab, 0.2f, 1f, loop: false);
        }
    }

    // "ComboNext" comes at each punch's exit pose
    [Handler]
    void OnAnimation(in AnimationEvent e)
    {
        if (e.Name != "ComboNext" || !World.Has<Fighter>(e.Entity)) return;
        ref var f = ref World.Get<Fighter>(e.Entity);
        if (f.Step == 0)
        {
            f.Step = 1;
            Animation.Play(e.Entity, f.Cross, 0.2f, 1f, loop: false);   // the cross's entry variant for the jab applies
        }
        else
        {
            f.Rest = 1f;
        }
    }
}
```

Press Play. The character throws the jab, the cross takes over at the jab's exit pose with the entry you made, and after a second's rest it starts again. Every client plays the same clips from the same tick, and the entry is in the compiled clip, so they all see the same hand-over.

## Moving forward: root motion

A real cross steps in. Open `Cross.clip`, select `Hips` and, at `0.2` s, move them forward 20 cm (the Move tool on the hips, or their position in the inspector), back at `0.6` s. The clip now moves the character in its keys. Two choices:

- Keep it: the step is part of the pose and the character returns to its spot.
- Make it travel: if the punch should end 20 cm further, key the hips forward at the end too, then **Clip → Root motion → Make in place**. The travel leaves the hips' keys and becomes the clip's **root velocity**; game code moves the character by it (`Animation.ClipVelocity`), which keeps collisions and the server in charge. **Show travel** draws the path in the viewport and moves the character along it when you play the clip, so you can see whether the planted foot slides; **From feet** sets the velocity at which it does not. **Put motion back** undoes it exactly.

## What next

- A third punch: the Combo Chain sample has a hook after the cross, and a system that loops the whole combo.
- Feet that stay planted while the body moves: pin them (double-click the foot) before you drag the hips.
- Clips from motion capture or another character: imported takes become Studio clips automatically, ready to edit the same way.
- Scripts and AI assistants can do all of this: the `animation_studio` MCP tool and `MultiEngine.Editor.AnimationStudio` in editor C# (pose a bone, add a follows link with an entry, exit poses, root motion).

The [Animation Studio](package:me.animation.studio) and [Animation](package:me.animation) package pages, [Animation.Play](api:Animation.Play), [AnimationEvent](api:AnimationEvent).
