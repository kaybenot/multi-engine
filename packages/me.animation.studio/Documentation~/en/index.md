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
| Left | the picker (a figure of the humanoid: click a body part to select its bone) and the outliner (bone tree with search and selection sets) |
| Viewport | the posed model; bones coloured by side (left, right, centre), rig controls, pins, orange rings on joints at their limit, an arc or a cone showing the selected joint's limit |
| Right | the inspector: rotation and position of the selected bone, Pin, Rest pose, its joint limit; the Rig panel |
| Bottom | the timeline: transport, length, loop, a row with all keys and a row per selected bone |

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

## AI assistants

The MCP tool `animation_rig` reads and changes rigs: `show` (joints, chains, limits of a model's rig), `create` (a rig from a template for a model), `setLimit` (one joint's limit) and `assign` (a rig to a model).

## Current limits

The older Animation, Pose Library and Preview windows of `me.animation` still exist and work on the same files; they move into the studio in a later stage, together with curve editing, ease presets, ghosting and the default conversion of imported animations.
