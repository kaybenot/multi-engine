# Animation Studio

The workspace for animating characters inside the editor. Pick a model, grab a bone in the viewport and drag it: the limb follows with inverse kinematics and stays within the joint limits of the model's rig. Poses are keyed into a `.clip`, the same curve-based clip format the rest of [Animation](package:me.animation) plays.

The run-time parts (skeletons, rigs, joint limits, the IK solvers, posing operations) live in `me.animation`; this package is the editor on top of them.

## Usage example

1. Right-click a model in the Project panel → **Pose in Animation Studio** (or Window → **Animation Studio**, then choose the model in the toolbar).
2. No rig yet? In the **Rig** panel on the right choose a template (*Humanoid*, *Chains* or *Empty*) and **Create**. The studio writes `<Model> Rig.rig` next to the model and assigns it.
3. Choose a clip in the toolbar, or **New clip**.
4. Press **W** (Move) and drag a hand: the arm bends at the elbow, never backwards. Hold **Ctrl** to let the spine and hips help reach, **Shift** to ignore the limits for one drag. Double-click a bone to pin it in place (a pinned foot stays planted while you move the hips).
5. With **Auto key** on, each drag keys the bones it moved at the current frame. Otherwise press **K** to key the selected bones (the toolbar shows how many bones are posed but not keyed).
6. Scrub the timeline, move to another frame, pose again. **Space** plays the clip; **Ctrl+S** saves the clip and the rig.

## The window

| Area | What it holds |
|---|---|
| Toolbar | model and clip, tools (Select **Q**, Move **W**, Rotate **E**), Symmetry, Limits, Auto key, Key |
| Left | **Bones** tab: the picker (a figure of the humanoid: click a body part to select its bone) and the outliner (bone tree with search and selection sets); **Poses** tab: the pose library |
| Viewport | the posed model; bones coloured by side (left, right, centre), rig controls, pins, orange rings on joints at their limit, an arc or a cone showing the selected joint's limit |
| Right | the inspector: rotation and position of the selected bone, Pin, Rest pose, its joint limit; the Rig panel |
| Bottom | the timeline: transport, length, loop, Curves / Keys, Ease, the breakdown slider, a row with all keys and a row per selected bone (or the curve editor) |

Mouse in the viewport: left click selects a bone and left drag poses it; right drag or **Alt** + left drag orbits, middle drag moves the camera up and down, the wheel zooms.

Shortcuts: **Q** / **W** / **E** tools, **X** symmetry, **K** key, **P** pin, **Delete** removes keys at the current frame, **Space** play, **,** / **.** previous and next frame.

## Rigs and joint limits

A rig (`.rig`) says how a skeleton may move: per-joint limits (hinge, ball with a swing cone and a twist range, locked axes, stiffness), IK chains, controls and selection sets. The model's `.meta` names its rig, and importing or saving bakes the rig into the model's `.skel`, so run-time IK (`AnimationIk`) keeps to the same limits. The format and the templates are described in [Animation](package:me.animation).

In the studio, select a joint and edit its limit in the inspector: the viewport gizmo and the solver update while you drag the values. **Save** writes the rig and re-bakes every model that uses it. **Rebuild from template** replaces the rig's joints and chains with a fresh template.

## Posing

- **Move** drags the bone's end: the studio solves the chain the rig defines for that bone (for a hand, shoulder to hand), or the bone and its two parents if there is none. The root bone moves the whole body.
- **Full body** (**Ctrl**): when the limb can't reach, the spine and hips turn towards the target too, each by its joint's stiffness.
- **Rotate** turns the bone about the view direction.
- **Symmetry** mirrors the change to the other side: humanoid bones by the rig's humanoid profile, other bones by their names (`Hand_L` / `Hand_R`, `hand.l` / `hand.r`, ...).
- **Pins** keep bones where they are while you pose others.
- **Limits** off lets you pose past the rig's limits (for example for a cartoony stretch).

Keys are stored as rotation curves (Euler or quaternion, following the track) at the current frame. A bone keyed for the first time also gets a key at frame 0 that holds its previous pose, so a clip never jumps.

## Timing and curves

- **Key rows**: click a key to select its column (**Shift** adds), drag to move the selected columns in time (snapped to frames). On a bone's row the drag moves that bone's keys; on *All keys* it moves every track. Right-click a key for ease presets and **Delete keys**.
- **Ease presets** (**Ease** above the timeline, or the key menu) shape the motion around the selected keys (or the keys at the cursor) of the selected bones: *Smooth*, *Linear*, *Ease in*, *Ease out*, *Ease in and out*, *Stepped*, *Overshoot* (arrives past the pose and comes back), *Settle* (overshoots and wobbles to rest; adds two keys), *Match previous / next key*. A preset only sets tangents and interpolation, so the clip plays the same way everywhere.
- **Blocking** (toolbar) shows every key held until the next one, the usual way to block out poses first. The clip itself does not change; **To spline** turns the keys of the selected bones (none selected: all) into smooth splines.
- **Breakdown**: set the *tween* slider (0 % = the previous pose, 100 % = the next, beyond: overshoot) and **Insert** to key an in-between pose at the cursor on the selected bones.
- **Curves** switches the timeline to the curves of the selected bone (rotation X / Y / Z in degrees and position). Drag a key up and down (**Ctrl**: whole numbers) and drag its tangent handles; **Alt** on a handle breaks the tangent so the two sides differ.
- **Rotation interpolation** (inspector, per bone): *Euler curves* (three editable curves; **Euler filter** removes 360° jumps) or *Quaternion (slerp)*: the shortest turn between keys with no gimbal flips, smooth through the neighbours (squad), at the cost of editable curves.

## The clip panel

The inspector's **Clip** section shows where a clip converted from an import came from and whether you edited it (an edited clip survives new imports of the model). When the model was imported again with a changed take, choose **Replace** (the clip is made again from the new take; undo brings your version back) or **Keep mine**. **Revert to the import** makes an edited clip again from the take.

The **region** says which part of the body the clip drives on a layer without a mask: *Automatic* (the bones that have keys, each with the bones below it; keys on the root mean the whole body), *Whole body*, a humanoid preset (`upperBody`, `leftArm`, ...) or the selected bones. Picking anything but *Automatic* locks it.

## Chaining clips: follows and entry variants

Some clips continue another one: the second step of a combo, standing up after sitting. The inspector's **Follows** section lists the clips this one continues (**+ Follows clip...**), each handing over at its end or at a time you set. For each of them:

- **Play** (the triangle) plays the last 0.6 s of that clip, then this clip once, with the transition a game would show: the entry variant if there is one, otherwise the default inertialized transition (see [transitions](package:me.animation)). The timeline shows *Lead-in* while the other clip plays.
- **Match start** keys this clip's first frame to the other clip's pose where it hands over: exact continuity, the right choice when the clip only ever follows that one clip.
- **Make entry** keeps this clip's own start and stores an *entry variant* instead: a correction from the other clip's pose that fades out over the time shown next to it (0.25 s by default; drag to change it). A clip can have an entry for each clip it follows, and the run time picks the one for the clip that just played; after any other clip it falls back to the inertialized transition. Make the entry again (**Update entry**) after changing the clip's first frame or the other clip.

Follows are editor data (`"follows"` in the `.clip`); entries are compiled into the clip (`"entries"` in the `.clip`, `.anim` version 5) and work for `AnimationPlayer` and for the base layer of an Animator.

## Pose library

The **Poses** tab on the left works with `.poselib` files: choose or create a library, pose the model and **Capture** the selected bones (none selected: the whole pose) under a name. Click a pose to apply it with the chosen weight (keyed like any other pose change); right-click for **Apply mirrored**. **Mirror pose** swaps the left and right side of the whole pose.

## AI assistants

The MCP tool `animation_rig` reads and changes rigs: `show` (joints, chains, limits of a model's rig), `create` (a rig from a template for a model), `setLimit` (one joint's limit) and `assign` (a rig to a model).

## Animation Studio and the Animation window

Double-clicking a clip of a character (bone tracks only) opens it in the studio. The **Animation** window of `me.animation` stays the editor for clips that animate scene objects and component fields, and for correction layers over imported clips; **Open in Animation Studio** on any `.clip` also works.
