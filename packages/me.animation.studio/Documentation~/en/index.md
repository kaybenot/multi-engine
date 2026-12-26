# Animation Studio

The workspace for animating characters inside the editor. Pick a model, grab a bone in the viewport and drag it: the limb follows with inverse kinematics and stays within the joint limits of the model's rig. Poses are keyed into a `.clip`, the same curve-based clip format the rest of [Animation](package:me.animation) plays.

The run-time parts (skeletons, rigs, joint limits, the IK solvers, posing operations) live in `me.animation`; this package is the editor on top of them.

## Usage example

1. Right-click a model in the Project panel → **Pose in Animation Studio** (or Window → **Animation Studio**, then choose the model in the toolbar).
2. No rig yet? In the **Rig** panel on the right choose a template (*Humanoid*, *Quadruped*, *Chains* or *Empty*) and **Create**. The studio writes `<Model> Rig.rig` next to the model and assigns it.
3. Choose a clip in the toolbar, or **New clip**.
4. Press **W** (Move) and drag a hand: the arm bends at the elbow, never backwards. Hold **Ctrl** to let the spine and hips help reach, **Shift** to ignore the limits for one drag. Double-click a bone to pin it in place (a pinned foot stays planted while you move the hips).
5. With **Auto key** on, each drag keys the bones it moved at the current frame. Otherwise press **K** to key the selected bones (the toolbar shows how many bones are posed but not keyed).
6. Scrub the timeline, move to another frame, pose again. **Space** plays the clip; **Ctrl+S** saves the clip and the rig.

## The window

| Area | What it holds |
|---|---|
| Toolbar | model and clip, tools (Select **Q**, Move **W**, Rotate **E**, Capsules **R**), Symmetry, Limits, Auto key, Key, Blocking, Onion skin, Trail |
| Left | **Bones** tab: the picker (a figure of the humanoid: click a body part to select its bone) and the outliner (bone tree with search and selection sets); **Poses** tab: the pose library |
| Viewport | the posed model; bones coloured by side (left, right, centre), rig controls, pins, orange rings on joints at their limit, an arc or a cone showing the selected joint's limit |
| Right | the inspector: rotation and position of the selected bone, Pin, Rest pose, its joint limit, its hit capsules; the model's blend shapes; the Rig panel |
| Bottom | the timeline: transport, length, loop, Curves / Keys, Ease, the breakdown slider, a row with all keys and a row per selected bone (or the curve editor) |

Mouse in the viewport: left click selects a bone and left drag poses it; right drag or **Alt** + left drag orbits, middle drag moves the camera up and down, the wheel zooms.

Shortcuts: **Q** / **W** / **E** / **R** tools, **X** symmetry, **K** key, **P** pin, **F** the whole clip in the timeline, **Delete** removes keys at the current frame (the selected keys in the curve editor, the selected capsule with the Capsules tool), **Space** play, **,** / **.** previous and next frame.

## Rigs and joint limits

A rig (`.rig`) says how a skeleton may move: per-joint limits (hinge, ball with a swing cone and a twist range, locked axes, stiffness), IK chains, controls and selection sets. The model's `.meta` names its rig, and importing or saving bakes the rig into the model's `.skel`, so run-time IK (`AnimationIk`) keeps to the same limits. The format and the templates are described in [Animation](package:me.animation).

In the studio, select a joint and edit its limit in the inspector: the viewport gizmo and the solver update while you drag the values. **Save** writes the rig and re-bakes every model that uses it. **Rebuild from template** replaces the rig's joints and chains with a fresh template (hit capsules stay).

## Hit capsules

What shots and blades hit of a character, bone by bone, is a capsule on each bone ([hit capsules](package:me.animation)). Every bone that moves vertices has one without setup; the rig can change them. Pick the **Capsules** tool (**R**) to see them over the model: automatic ones are green, the rig's own pink.

1. Click a capsule. It turns white and gets four handles: its two ends, its middle (moves it) and its side (the radius).
2. Drag a handle. An automatic capsule becomes the rig's own with the first change. **Symmetry** does the same on the other side.
3. **Ctrl+S** saves the rig and writes the capsules into every model that uses it.

The **Hit capsules** section of the inspector has the same as numbers, in meters in the bone's frame. *Shape* is **Automatic**, **Custom** or **None** (a bone nothing hits: hair, a cape). **Add capsule** gives a bone a second one, for shapes one does not fit. **Merge the bones below** puts one capsule around the bone and everything below it, for a hand with its fingers. **Copy to the other side** mirrors them. **Automatic hit capsules** in the Rig panel, switched off, leaves only the capsules set in the rig.

The Scene view draws them too, on the selected character, also while the game runs (toolbar → **Gizmos**).

## Posing

- **Move** drags the bone's end: the studio solves the chain the rig defines for that bone (for a hand, shoulder to hand), or the bone and its two parents if there is none. The root bone moves the whole body.
- **Full body** (**Ctrl**): when the limb can't reach, the spine and hips turn towards the target too, each by its joint's stiffness.
- **Rotate** turns the bone about the view direction.
- **Symmetry** mirrors the change to the other side: humanoid bones by the rig's humanoid profile, other bones by their names (`Hand_L` / `Hand_R`, `hand.l` / `hand.r`, ...).
- **Pins** keep bones where they are while you pose others.
- **Limits** off lets you pose past the rig's limits (for example for a cartoony stretch).

Keys are stored as rotation curves (Euler or quaternion, following the track) at the current frame. A bone keyed for the first time also gets a key at frame 0 that holds its previous pose, so a clip never jumps.

### Faces: blend shapes

Models with [blend shapes](package:me.rendering) have a **Blend shapes** panel on the right: a slider for each shape, with a search box. Moving one keys it at the current frame; selecting it shows its keys in the timeline and its curve in the curve editor, and **Delete** removes its key at the cursor. The viewport, the onion skin and the Sequence view show the face with the pose.

## Onion skin and motion trails

- **Onion skin** (toolbar) draws see-through ghosts of the model at the keys before the cursor (blue) and after it (green), fainter the further they are. Right-click the button to set how many on each side, and whether they sit at keys or every few frames. Ghosts hide while the clip plays.
- When the clip [follows](#chaining-clips-follows-and-entry-variants) another one, an orange ghost shows that clip's pose where it hands over, near the start of the clip and during the lead-in.
- **Trail** (toolbar) draws the selected bone's path over the whole clip, with its keys as dots and a ring at the cursor. Click a dot to go to that key; with Move or Rotate the click also grabs the bone, so dragging reshapes the arc right there.

## Controls: foot roll, look-at, IK channels

The inspector's **Controls** section appears for joints that a rig control drives:

- **Foot roll** (a foot, its toes or the end of its leg, on rigs whose foot control names heel and ball bones, as the humanoid template does): drag the slider right to lift the heel while the foot turns about the ball and the toes stay planted, left to lift the toes while it turns about the heel. The leg follows with IK; letting go keys the change like any pose edit.
- **Look-at** (a head on the humanoid and quadruped templates): with Move, dragging the head turns the neck and head towards a point in front of the face instead of moving it with IK (the neck takes 40 % of the turn, the head the rest, within their limits). **Ctrl**+drag moves it with IK as before.
- **Animate in IK** (the end of a rig chain: a hand, a foot, a paw): the clip keys where the chain's end is instead of its bones' rotations, so a planted hand or foot stays exactly in place while the body moves. Dragging the end keys its position at the cursor; the **FK / IK** slider keys a blend (0: the bones' own keys, 1: the keyed position), so a clip can switch between the two. Saving bakes the channel into rotation keys of the chain's bones, so the game plays an ordinary clip; the channel stays in the `.clip` (`"ik"`) for further editing. Baking again reuses the baked keys as the FK side of a partial blend, so keep blends between 0 and 1 to short hand-overs.

## Props

The **Props** section adds models the character holds or puts down: a sword, a cup, a box. A prop follows a bone (or stays in the character's space, *not held*) from a time on: choose the parent at the cursor and the switch keeps the prop exactly where it is, so passing a sword from the right hand to the left, or putting a cup on a table, never makes it jump. The two rows below set its offset from the parent (position and rotation) for the switch in effect; the list shows every switch (click one to go there). Props are editor data (`"props"` in the `.clip`) that make holding poses easy to author; in the game, attach the real object to the bone in game code (`Animation.TryGetBone`).

## Timing and curves

- **Key rows**: click a key to select its column (**Shift** adds), drag to move the selected columns in time (snapped to frames). On a bone's row the drag moves that bone's keys; on *All keys* it moves every track. Right-click a key for ease presets and **Delete keys**.
- **Ease presets** (**Ease** above the timeline, or the key menu) shape the motion around the selected keys (or the keys at the cursor) of the selected bones: *Smooth*, *Linear*, *Ease in*, *Ease out*, *Ease in and out*, *Stepped*, *Overshoot* (arrives past the pose and comes back), *Settle* (overshoots and wobbles to rest; adds two keys), *Match previous / next key*. A preset only sets tangents and interpolation, so the clip plays the same way everywhere.
- **Blocking** (toolbar) shows every key held until the next one, the usual way to block out poses first. The clip itself does not change; **To spline** turns the keys of the selected bones (none selected: all) into smooth splines.
- **Breakdown**: set the *tween* slider (0 % = the previous pose, 100 % = the next, beyond: overshoot) and **Insert** to key an in-between pose at the cursor on the selected bones.
- **Curves** switches the timeline to the curves of the selected bone (rotation X / Y / Z in degrees, position and scale), in the same editor as the Animation window. Click a key to select it (**Shift** adds) or drag a box around several, then drag them up and down and in time (snapped to frames; a key you only drag up or down keeps its time). **Ctrl** while dragging gives whole numbers. Selected keys show their tangent handles: a handle turns both sides, with **Alt** only its own. Right-click for ease presets, interpolation and tangents of the selected keys, **Normalize** (every curve stretched to the full height, to compare their shapes) and **Delete keys** (**Delete**).
- **Zoom**: **Ctrl** + wheel zooms the time of the key rows and curves, **Shift** + wheel or the middle button moves along it; the wheel over the curves zooms their values. **F** shows the whole clip and every value again.
- **Rotation interpolation** (inspector, per bone): *Euler curves* (three editable curves; **Euler filter** removes 360° jumps) or *Quaternion (slerp)*: the shortest turn between keys with no gimbal flips, smooth through the neighbours (squad), at the cost of editable curves.

## The clip panel

The inspector's **Clip** section shows where a clip converted from an import came from and whether you edited it (an edited clip survives new imports of the model). When the model was imported again with a changed take, choose **Replace** (the clip is made again from the new take; undo brings your version back) or **Keep mine**. **Revert to the import** makes an edited clip again from the take.

The **region** says which part of the body the clip drives on a layer without a mask: *Automatic* (the bones that have keys, each with the bones below it; keys on the root mean the whole body), *Whole body*, a humanoid preset (`upperBody`, `leftArm`, ...) or the selected bones. Picking anything but *Automatic* locks it.

## Chaining clips: follows and entry variants

Some clips continue another one: the second step of a combo, standing up after sitting. The inspector's **Follows** section lists the clips this one continues (**+ Follows clip...**), each handing over at a time you set, or by default at that clip's first exit pose (else its end). For each of them:

- **Play** (the triangle) plays the last 0.6 s of that clip, then this clip once, with the transition a game would show: the entry variant if there is one, otherwise the default inertialized transition (see [transitions](package:me.animation)). The timeline shows *Lead-in* while the other clip plays.
- **Match start** keys this clip's first frame to the other clip's pose where it hands over: exact continuity, the right choice when the clip only ever follows that one clip.
- **Make entry** keeps this clip's own start and stores an *entry variant* instead: a correction from the other clip's pose that fades out over the time shown next to it (0.25 s by default; drag to change it). A clip can have an entry for each clip it follows, and the run time picks the one for the clip that just played; after any other clip it falls back to the inertialized transition. Make the entry again (**Update entry**) after changing the clip's first frame or the other clip.

Follows are editor data (`"follows"` in the `.clip`); entries are compiled into the clip (`"entries"` in the `.clip`, `.anim` version 5) and work for `AnimationPlayer` and for the base layer of an Animator.

### Exit poses

**Exit pose** on the timeline toolbar marks the cursor (or removes the mark there) as a place where the next clip can take over: the end of a punch's recovery, the moment a foot is down. Exit poses are drawn as orange flags on the ruler. They are markers named `exitPose` in the `.clip`, compiled with it, so game code can use the same moment (put a gameplay event there too, as the Combo Chain sample does, to start the next clip). A follows link without its own time hands over at the first exit pose of the clip before it.

### The Sequence view

**Sequence** on the timeline toolbar switches the timeline from the open clip to the chain it is in: back through each clip's first follows link, then forward through the clips that follow it (A → B → C). The clips are laid end to end; each one plays until its hand-over (the orange line), and the part after it is shaded. **Space** plays the whole chain once with the transitions a game shows: each clip's entry variant for the clip before it, else the inertialized transition. Drag on the bars to scrub (without transitions), double-click a clip to open it, and **+ Then clip...** adds a clip after the last one (it gets a follows link to it). Posing is off in this view; switch back with **Clip**.

## Root motion

A walk or a lunge moves the character. Games built with the engine usually play such clips **in place** and move the character in game code at the clip's **root velocity** (`Animation.ClipVelocity`, blend tree thresholds), which is what the importer does with walks. The Clip section's **Root motion** part does the same for Studio clips:

- **Make in place** takes the travel out of the hips' keys (the straight line from the first frame to the last; sway and bobbing stay) and adds it to the root velocity.
- **Put motion back** does the opposite: the root velocity goes back into the hips' keys and becomes zero. The two undo each other exactly, so animate with the motion in the keys (easier to judge the feet) and make it in place at the end.
- **From feet** measures how fast a planted foot slides in an in-place clip and sets the root velocity that cancels it.
- The velocity can also be typed (m/s, in the model's space).
- **Show travel** draws the path on the floor of the viewport and moves the character along it while the clip plays, so sliding feet are easy to see.

## Pose library

The **Poses** tab on the left works with `.poselib` files: choose or create a library, pose the model and **Capture** the selected bones (none selected: the whole pose) under a name. Click a pose to apply it with the chosen weight (keyed like any other pose change); right-click for **Apply mirrored**. **Mirror pose** swaps the left and right side of the whole pose.

## AI assistants

The MCP tool `animation_rig` reads and changes rigs: `show` (joints, chains, limits of a model's rig), `create` (a rig from a template for a model: `humanoid`, `quadruped`, `chains`, `empty`), `setLimit` (one joint's limit), `assign` (a rig to a model), `hitCapsules` (what a hit is tested against, bone by bone) and `setHitCapsules` (a bone's own capsules, none, automatic, or one for the bones below it; mirrored if asked).

The MCP tool `animation_studio` does to a `.clip` what the window does, without it: `pose` (a bone to a point at a time, with IK within the rig's limits, keyed), `follow` (a follows link, optionally with an entry variant; `remove` drops it), `exitPose` (add or remove one), `sequence` (the chain a clip is in) and `rootMotion` (`measure`, `inPlace`, `restore`, `fromFeet`, `set`).

## Editor scripts (C#)

`MultiEngine.Editor.AnimationStudio` gives editor C# code (an `[EditorTool]`, a menu item, an import step) the same operations: `CreateRig`, `AssignRig`, `SetHingeLimit`, `SetBallLimit`, `ClearLimit`, `SetHitCapsule`, `RemoveHitCapsules`, `ResetHitCapsules`, `MergeHitCapsules`, `PoseBone`, `Follow`, `Unfollow`, `ToggleExitPose`, `ExitPoses`, `Sequence`, `MeasureRootMotion`, `MakeInPlace`, `RestoreRootMotion`, `RootVelocityFromFeet` and `SetRootVelocity`. Clips are created and keyed by hand with `AnimationClips` (package `me.animation`).

```csharp
// a punch: the right hand forward at 0.2 s, the arm bent by IK within the rig's limits
AnimationClips.Create("Assets/Animations/Punch.clip", length: 0.5f, loop: false);
var result = AnimationStudio.PoseBone("Assets/Animations/Punch.clip", "RightHand", new Vector3(-0.1f, 1.5f, 0.5f), 0.2f,
                                      model: "Assets/Characters/Hero.fbx");
if (result.Miss > 0.02f) Log.Warn($"the hand stopped {result.Miss:0.00} m short (a joint limit)");
AnimationStudio.ToggleExitPose("Assets/Animations/Punch.clip", 0.35f);
```

## Sample

**Combo Chain** (Package Manager → Animation Studio → Samples): a rigged mannequin and three punches (Jab, Cross, Hook) posed in the studio, chained with follows links, exit poses and entry variants. Open `Cross.clip` and switch the timeline to **Sequence** to play the combo; press Play to see the game throw it (a server system plays the next punch at each clip's `ComboNext` event). The tutorial [Animate a character in the Studio](animate-in-studio.md) builds the same kind of combo step by step.

## Animation Studio and the Animation window

Double-clicking a clip of a character (bone tracks only) opens it in the studio. The **Animation** window of `me.animation` stays the editor for clips that animate scene objects and component fields, and for correction layers over imported clips; **Open in Animation Studio** on any `.clip` also works.
